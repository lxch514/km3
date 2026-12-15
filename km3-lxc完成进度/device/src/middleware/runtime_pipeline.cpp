#include "km3/middleware/runtime_pipeline.hpp"
#include "km3/clock.hpp"
#ifdef KM3_HAS_PRODUCTION_AUX_RUNTIME
#include "km3/aux_hardware/runtime.hpp"
#endif
#ifdef KM3_HAS_PRODUCTION_LIFT_RUNTIME
#include "km3/lift/runtime.hpp"
#endif
#include "km3/middleware/estop_latch.hpp"
#include "km3/driver_host.hpp"
#include "km3/middleware/ipc.hpp"
#include <algorithm>
#include <chrono>
#include <charconv>
#include <cerrno>
#include <regex>
#include <sstream>
#include <iomanip>
#include <limits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <deque>
#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>

namespace km3::middleware {
namespace {
using namespace km3::driver;
using protocol::Command;
constexpr std::size_t kMaxNormal = RtBridge::kCapacity;
constexpr std::size_t kMaxStops = 256;
constexpr std::size_t kMaxDeferred = 8192;
constexpr std::size_t kMaxSafetyEvents = 256;
// 停车确认预算：票据到点还没终态就判"未知停止"，整机随之锁存。这个预算必须覆盖
// 驱动自己的停车时序，否则每次停车都必被判成未知——l7p 减速就要等最多 2s
// （kStopSpeedWaitUs），再加撤使能收尾；推进风扇的缓降按 500/s 走，满量程要 16.4s。
// 零油门是当场写下去的，放宽的只是结论时限：物理停车不等这个数。
constexpr std::uint64_t kStopConfirmBudgetUs = 24000000;
bool Terminal(Phase phase) {
    return phase == Phase::Confirmed || phase == Phase::Failed || phase == Phase::Unknown;
}
const char* Basis(CompletionBasis b) {
    return b == CompletionBasis::WriteAck          ? "write_ack"
           : b == CompletionBasis::FeedbackReached ? "feedback_reached"
                                                   : "unconfirmed";
}
protocol::CommandType CommandTypeFor(Operation op) {
    switch (op) {
    case Operation::SetThrusterPercent:
        return protocol::CMD_SET_THRUSTER;
    case Operation::Climb:
        return protocol::CMD_CLIMB;
    case Operation::SetLiftPositionMm:
    case Operation::SetLiftPositionDeg:
        return protocol::CMD_SET_LIFT;
    case Operation::SetLiftEnabled:
        return protocol::CMD_SET_LIFT_ENABLE;
    case Operation::SetRelayChannel:
        return protocol::CMD_SET_RELAY;
    case Operation::SetSuspensionPosition:
        return protocol::CMD_SET_POSITION;
    case Operation::StopSuspension:
    case Operation::StopLift:
    case Operation::StopClimb:
        return protocol::CMD_STOP;
    case Operation::SetSuctionEnabled:
    case Operation::SetSuctionOutput:
        return protocol::CMD_SET_SUCTION;
    case Operation::SetAirKnifeEnabled:
    case Operation::SetAirKnifeOutput:
        return protocol::CMD_SET_AIR_KNIFE;
    default:
        return protocol::CMD_UNKNOWN;
    }
}
bool ExactKeys(const Command& command, std::initializer_list<const char*> names) {
    if (command.params().size() != names.size()) return false;
    for (const auto* name : names) if (!command.params().count(name)) return false;
    return true;
}
std::string RangeNumber(double value) {
    std::ostringstream out;
    out << std::setprecision(std::numeric_limits<double>::max_digits10) << value;
    return out.str();
}
bool Number(const Command& command, const char* name, float& out) {
    const auto it = command.params().find(name);
    if (it == command.params().end() || it->second.empty())
        return false;
    static const std::regex decimal("-?(0|[1-9][0-9]*)(\\.[0-9]+)?([eE][+-]?[0-9]+)?");
    if (!std::regex_match(it->second,decimal)) return false;
    errno = 0;
    char* end = nullptr;
    const float value = std::strtof(it->second.c_str(), &end);
    if (errno == ERANGE || !end || *end || !std::isfinite(value))
        return false;
    out = value;
    return true;
}
std::string BootString(const BootId& boot) {
    static const char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(32);
    for (std::size_t i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            out.push_back('-');
        auto byte = boot.bytes[i];
        out.push_back(hex[byte >> 4]);
        out.push_back(hex[byte & 15]);
    }
    return out;
}
std::unique_ptr<HostTransportFactory> TransportFactory(
    const DeviceConfig& cfg, BootId boot, std::unique_ptr<HostTransportFactory> injected) {
    if (injected) return injected;
    std::unique_ptr<HostTransportFactory> fallback;
#ifdef KM3_HAS_PRODUCTION_LIFT_RUNTIME
    auto lift_runtime = lift::ProductionLiftRuntime::Create(cfg, boot);
    if (!lift_runtime.ok())
        throw RuntimePipelineStartError(RuntimePipelineStartStage::TransportFactory, lift_runtime.code());
    fallback = std::move(lift_runtime.value());
#endif
#ifdef KM3_HAS_PRODUCTION_AUX_RUNTIME
    // 辅助硬件运行期包在抬降运行期外面：能接的总线它自己接，其余原样交回 fallback。
    auto aux_runtime = aux::CreateRuntime(cfg, boot, std::move(fallback));
    if (!aux_runtime.ok())
        throw RuntimePipelineStartError(RuntimePipelineStartStage::TransportFactory, aux_runtime.code());
    return std::move(aux_runtime.value());
#else
    (void)cfg; (void)boot;
    return fallback;
#endif
}
struct Pending {
    std::string route, request_id, command_id, target;
    std::uint64_t deadline = 0, epoch = 0;
    control::CommandChannel channel = control::CommandChannel::Direct;
    DriverCommand command{};
    std::set<CommandTicket> tickets;
    std::deque<ipc::Reply> replies;
    bool acknowledged = false, finished = false, unknown = false, failed = false;
    bool recover_watchdog = false;
    bool clear = false;
    std::string clear_key;
    RtClearWork clear_work{};
    ErrorCode error = ErrorCode::Ok;
    CompletionBasis basis = CompletionBasis::Unconfirmed;
    char terminal_message[192]{};
    CommandTicket detail_ticket = 0;
    HostDetailOrigin detail_origin = HostDetailOrigin::None;
};
}  // namespace
struct RuntimePipeline::Impl {
    const DeviceConfig& config;
    RtBridge& bridge;
    BootId boot;
    RuntimePipelineHooks hooks;
    // Reverse destruction releases every adapter/endpoint before management finalization.
    std::unique_ptr<HostTransportFactory> transport_factory;
    DriverHost host;
    EstopLatch latch;
    RtIpcServer server;
    std::map<std::uint64_t, Pending> normal, stops;
    struct TrackedStop {
        InstanceId instance;
        std::uint64_t round;
    };
    std::map<CommandTicket, TrackedStop> stop_tracking;
    std::uint64_t stop_round = 0;
    std::map<InstanceId, ipc::StopOutcome> stop_outcomes;
    struct Deferred {
        std::string route;
        ipc::Reply reply;
    };
    std::deque<Deferred> deferred;
    std::deque<ipc::StopOutcome> safety_events;
    std::uint64_t stop_unknown_count = 0, safety_event_seq = 0, safety_event_overflow_count = 0;
    std::uint64_t reply_backpressure_count = 0;
    bool stop_unknown_latched = false, safety_overflow_latched = false, reply_overflow_latched = false;
    void Reliable(const std::string& route, ipc::Reply reply) {
        if (deferred.empty()) {
            if (server.SendReply(route, reply).ok())
                return;
            ++reply_backpressure_count;
        }
        if (deferred.size() >= kMaxDeferred) {
            ++reply_backpressure_count;
            if (!reply_overflow_latched) {
                reply_overflow_latched = true;
                StopAll(StopReason::Emergency, MonotonicUs());
                bridge.LatchEmergency();
                (void)latch.Latch("reply_overflow");
            }
            return; // Bounded response loss; receive/STOP stays live and no process exit.
        }
        deferred.push_back({route, std::move(reply)});
    }
    bool StopUnknown() const { return stop_unknown_latched || safety_overflow_latched; }
    // 这一路此刻能不能动手：掉线/未上电的模块没有可信反馈，也发不出油门。
    bool InstanceOnline(InstanceId instance) const {
        for (const auto& cap : host.Capabilities())
            if (cap.instance_id == instance) return cap.available;
        return false;
    }
    void StopOutcome(InstanceId instance, Phase phase, ErrorCode error, CompletionBasis basis,
                     bool current = true) {
        ipc::StopOutcome out;
        out.set_instance_id(instance);
        for (const auto& cap : host.Capabilities())
            if (cap.instance_id == instance)
                out.set_runtime_id(cap.runtime_id);
        out.set_execution_state(phase == Phase::Confirmed ? "confirmed"
                                : phase == Phase::Failed  ? "failed"
                                                          : "unknown");
        out.set_completion_basis(Basis(basis));
        out.set_error_code(ToString(error));
        out.set_event_seq(++safety_event_seq);
        if (phase == Phase::Unknown) {
            ++stop_unknown_count;
            // 停车未知只计入安全审计，不作为整机急停依据。
        }
        if (current)
            stop_outcomes[instance] = out;
        if (safety_events.size() < kMaxSafetyEvents)
            safety_events.push_back(out);
        else {
            ++safety_event_overflow_count;
            safety_overflow_latched = true;
        }
    }
    std::uint64_t next_token = 1, sequence = 0, last_state = 0, watchdog_epoch = 0;
    std::uint64_t submit_calls = 0, stop_calls = 0;
    bool shutting_down = false;
    Impl(const DeviceConfig& cfg, RtBridge& rt, BootId id, int high_water,
         DriverModelRegistry registry, RuntimePipelineHooks observer,
         std::unique_ptr<HostTransportFactory> factory)
        : config(cfg), bridge(rt), boot(id), hooks(observer),
          transport_factory(TransportFactory(cfg, id, std::move(factory))),
          latch(cfg.estop_latch_file.empty() ? cfg.storage.data_root + "/state/estop-latch.json"
                                              : cfg.estop_latch_file),
          server(cfg.ipc.command_endpoint, cfg.ipc.state_endpoint, high_water) {
        const auto status =
            host.Start(cfg, registry.entries ? registry : BuiltinDriverRegistry(), id, transport_factory.get());
        if (!status.ok())
            throw RuntimePipelineStartError(RuntimePipelineStartStage::DriverHost, status.code());
        // 开机不把锁存文件里的历史原因恢复成运行期急停：现场要求只有长按 L2 才进急停，
        // 重启后应当直接回到正常运行。文件里的原因继续保留给排查，运行期的锁存照旧有效
        // （signed_estop / 溢出 / 未知停止都在本次运行内锁死）。只有状态文件本身不可信
        // （打不开、写不下去）才按 fail-closed 停下来。
        (void)latch.Open();
        if (!latch.Healthy()) {
            StopAll(StopReason::Emergency, MonotonicUs());
            bridge.LatchEmergency();
        }
    }
    ipc::Reply Ack(const Pending& pending, bool accepted, ErrorCode error) {
        ipc::Reply reply;
        reply.set_request_id(pending.request_id);
        auto* message = reply.mutable_message();
        message->set_type(protocol::COMMAND_ACK);
        message->set_id(pending.request_id);
        message->set_ts_us(WallClockUs());
        auto* ack = message->mutable_command_ack();
        ack->set_command_id(pending.command_id);
        ack->set_accepted(accepted);
        ack->set_error_code(ToString(error));
        if (!accepted) ack->set_message(ToString(error));
        if(bridge.EmergencyLatched() || StopUnknown())*reply.mutable_state()=State();
        return reply;
    }
    void Finish(Pending& pending, ErrorCode error, bool unknown, CompletionBasis basis,
                const char* detail = nullptr) {
        if (pending.finished)
            return;
        pending.finished = true;
        ipc::Reply reply;
        reply.set_request_id(pending.request_id);
        auto* message = reply.mutable_message();
        message->set_type(protocol::COMMAND_RESULT);
        message->set_id(pending.request_id);
        message->set_ts_us(WallClockUs());
        auto* result = message->mutable_command_result();
        result->set_command_id(pending.command_id);
        result->set_success(error == ErrorCode::Ok && !unknown);
        result->set_error_code(ToString(error));
        result->set_message(detail && *detail ? detail : ToString(error));
        (*result->mutable_data())["execution_state"] = unknown                  ? "unknown"
                                                       : error == ErrorCode::Ok ? "confirmed"
                                                                                : "failed";
        (*result->mutable_data())["completion_basis"] =
            Basis(unknown || error != ErrorCode::Ok ? CompletionBasis::Unconfirmed : basis);
        (*result->mutable_data())["target_id"] = pending.target;
        pending.replies.push_back(std::move(reply));
    }
    void Reject(const std::string& route, const ipc::Request& request, const std::string& id,
                ErrorCode error, const char* detail = "") {
        Pending rejected;
        rejected.request_id = request.request_id();
        rejected.command_id = id;
        auto reply = Ack(rejected, false, error);
        reply.mutable_message()->mutable_command_ack()->set_message(detail && *detail ? detail : ToString(error));
        Reliable(route, std::move(reply));
    }
    const DriverCapability* Capability(const std::string& runtime_id) {
        for (const auto& cap : host.Capabilities())
            if (cap.runtime_id == runtime_id)
                return &cap;
        return nullptr;
    }
    bool Decode(const Command& command, DriverCommand& out, const DriverCapability*& cap,
                std::uint64_t now) {
        auto target = command.params().find("target_id");
        if (target == command.params().end())
            return false;
        cap = Capability(target->second);
        if (!cap || !cap->available || StopUnknown())
            return false;
        out.instance_id = cap->instance_id;
        out.deadline_mono_us = now + static_cast<std::uint64_t>(command.timeout_ms()) * 1000U;
        if (command.type() == protocol::CMD_SET_THRUSTER) {
            if (!ExactKeys(command,{"target_id","output_percent"})) return false;
            out.operation = Operation::SetThrusterPercent;
            out.payload.kind = PayloadKind::Percent;
            if (!Number(command, "output_percent", out.payload.value))
                return false;
        } else if (command.type() == protocol::CMD_CLIMB) {
            if (!ExactKeys(command,{"target_id","speed_mps","direction"})) return false;
            out.operation = Operation::Climb;
            out.payload.kind = PayloadKind::Climb;
            if (!Number(command, "speed_mps", out.payload.value))
                return false;
            const auto d = command.params().find("direction");
            if (d == command.params().end() || (d->second != "up" && d->second != "down"))
                return false;
            out.payload.direction = d->second == "down" ? Direction::Down : Direction::Up;
        } else if (command.type() == protocol::CMD_SET_LIFT) {
            // 速度可选：带了就按这一条的速度走，没带就沿用实例配置。
            const bool has_speed = command.params().count("speed") != 0;
            const bool keys_ok = has_speed
                ? ExactKeys(command,{"target_id","position","unit","speed"})
                : ExactKeys(command,{"target_id","position","unit"});
            if (!keys_ok || !Number(command, "position", out.payload.value)) return false;
            const auto& unit = command.params().at("unit");
            if (unit != "mm" && unit != "deg") return false;
            out.operation = unit == "mm" ? Operation::SetLiftPositionMm : Operation::SetLiftPositionDeg;
            out.payload.kind = PayloadKind::Position;
            // 速度只对毫米轴生效；度数轴带了速度一律拒绝，避免单位混用。
            if (has_speed && (unit != "mm" || !Number(command, "speed", out.payload.speed_mm_s) ||
                              out.payload.speed_mm_s <= 0)) return false;
            const auto& range = unit == "mm" ? cap->lift_mm : cap->lift_deg;
            if (!range.present || out.payload.value < range.range_min || out.payload.value > range.range_max)
                return false;
        } else if (command.type() == protocol::CMD_SET_LIFT_ENABLE) {
            // 只有关节型升降（P65）接受使能/失能；直线推杆没有断电松轴语义。
            if (!ExactKeys(command,{"target_id","enabled"})) return false;
            if (cap->model != "p65max_s") return false;
            const auto& enabled = command.params().at("enabled");
            if (enabled != "true" && enabled != "false") return false;
            out.operation = Operation::SetLiftEnabled;
            // 复用 out 时先清掉上一条命令的数值，避免与位置命令混用被校验拒绝。
            out.payload.kind = PayloadKind::Enabled;
            out.payload.value = 0.0F;
            out.payload.speed_mm_s = 0.0F;
            out.payload.direction = Direction::Up;
            out.payload.channel = 0;
            out.payload.raw_throttle = 0;
            out.payload.enabled = enabled == "true";
        } else if (command.type() == protocol::CMD_SET_RELAY || command.type() == protocol::CMD_SET_BRUSH) {
            const bool alias = command.type() == protocol::CMD_SET_BRUSH;
            if (alias ? !ExactKeys(command,{"target_id","enabled"}) :
                        !ExactKeys(command,{"target_id","channel","enabled"})) return false;
            unsigned channel = cap->deprecated_brush_channel;
            if (!alias) {
                const auto found = command.params().find("channel");
                if (found == command.params().end()) return false;
                const auto& text = found->second;
                const auto parsed = std::from_chars(text.data(), text.data() + text.size(), channel);
                if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return false;
            }
            if (channel < 1 || channel > 255 ||
                std::find(cap->channels.begin(), cap->channels.end(), channel) == cap->channels.end()) return false;
            const auto enabled = command.params().find("enabled");
            if (enabled == command.params().end() || (enabled->second != "true" && enabled->second != "false")) return false;
            out.operation = Operation::SetRelayChannel;
            out.payload.kind = PayloadKind::Channel;
            out.payload.channel = static_cast<std::uint16_t>(channel);
            out.payload.enabled = enabled->second == "true";
        } else if (command.type() == protocol::CMD_SET_POSITION) {
            // 吊点：绝对整数步。范围在这里先按能力表粗筛，Host 提交时再核一次。
            if (!ExactKeys(command, {"target_id", "position_steps"})) return false;
            const auto& text = command.params().at("position_steps");
            std::int32_t position = 0;
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), position);
            if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() ||
                position < cap->suspension_lower || position > cap->suspension_upper)
                return false;
            out.operation = Operation::SetSuspensionPosition;
            out.payload = MakeSuspensionPositionPayload(position);
        } else if (command.type() == protocol::CMD_STOP) {
            // 停止按型号类别分派：升降轴走 StopLift，吊点走 StopSuspension，其余仍走 StopClimb。
            out.operation = cap->kind == "lift"       ? Operation::StopLift
                            : cap->kind == "suspension" ? Operation::StopSuspension
                                                        : Operation::StopClimb;
            out.payload.kind = PayloadKind::None;
        } else if (command.type() == protocol::CMD_SET_SUCTION ||
                   command.type() == protocol::CMD_SET_AIR_KNIFE) {
            if (!ExactKeys(command,{"target_id","enabled"})) return false;
            out.operation = command.type() == protocol::CMD_SET_SUCTION
                                ? Operation::SetSuctionEnabled
                                : Operation::SetAirKnifeEnabled;
            out.payload.kind = PayloadKind::Enabled;
            const auto enabled = command.params().find("enabled");
            if (enabled == command.params().end() ||
                (enabled->second != "true" && enabled->second != "false"))
                return false;
            out.payload.enabled = enabled->second == "true";
        } else
            return false;
        return command.timeout_ms() != 0 && command.priority() >= 2 && command.priority() <= 5 &&
               std::find(cap->operations.begin(), cap->operations.end(), out.operation) !=
                   cap->operations.end() &&
               ValidateCommand(out, cap->limits, now).ok();
    }
    void StopAll(StopReason reason, std::uint64_t now, Pending* pending = nullptr) {
        ++stop_round;
        // A prior round's confirmations never authorize a new recovery.
        stop_outcomes.clear();
        for (const auto& cap : host.Capabilities()) {
            // 只读实例没有可停的动作，不参与停车确认，也不许把整轮停车拖成"未知"。
            if (cap.read_only) continue;
            if (!cap.stop_policy_approved) {
                StopOutcome(cap.instance_id, Phase::Unknown, ErrorCode::ECommandRejected,
                            CompletionBasis::Unconfirmed);
                if (pending) {
                    pending->unknown = true;
                    pending->error = ErrorCode::ECommandRejected;
                }
                continue;
            }
            ++stop_calls;
            const auto ticket =
                host.RequestStop(StopRequest{cap.instance_id, reason, now + kStopConfirmBudgetUs});
            if (ticket.ok())
                stop_tracking[ticket.value()] = {cap.instance_id, stop_round};
            else
                StopOutcome(cap.instance_id, Phase::Unknown, ticket.code(),
                            CompletionBasis::Unconfirmed);
            if (pending) {
                if (ticket.ok())
                    pending->tickets.insert(ticket.value());
                else {
                    pending->unknown = true;
                    pending->error = ticket.code();
                }
            }
        }
    }
    bool MayRecoverWatchdog() const {
        if (!bridge.WatchdogTripped() || bridge.EmergencyLatched() || StopUnknown() ||
            host.Capabilities().empty())
            return false;
        // 只要没有急停锁存，新命令即视为重新接管；不再要求每个模块给出"已停确认"——
        // write_ack 类模块（风机）本就没有可确认的停车反馈，否则看门狗跳闸后永久无法恢复。
        return true;
    }
    void Handle(const ipc::Request& request, const std::string& route, std::uint64_t now) {
        if (request.request_id().empty() || request.request_id().size() > 128)
            return;
        if (request.acknowledged_safety_boot_id() == BootString(boot) &&
            request.acknowledged_safety_event_seq() <= safety_event_seq) {
            while (!safety_events.empty() &&
                   safety_events.front().event_seq() <= request.acknowledged_safety_event_seq())
                safety_events.pop_front();
        }
        if (request.body_case() == ipc::Request::kQueryState) {
            ipc::Reply reply;
            reply.set_request_id(request.request_id());
            *reply.mutable_state() = State();
            *reply.mutable_message() = reply.state().message();
            Reliable(route, std::move(reply));
            return;
        }
        if (request.has_intent()) {
            const auto& intent = request.intent();
            if (!intent.active() &&
                (intent.channel() == ipc::DIRECT || intent.channel() == ipc::RELAY) &&
                intent.now_mono_us() <= now && now - intent.now_mono_us() <= 500000)
                if (!bridge.ControlIntent(intent.channel() == ipc::DIRECT
                                              ? control::CommandChannel::Direct
                                              : control::CommandChannel::Relay,
                                          intent.active(), intent.now_mono_us())) {
                    StopAll(StopReason::Emergency, now);
                    bridge.LatchEmergency();
            (void)latch.Latch("safety_overflow");
                }
            return;
        }
        if (!request.has_message())
            return;
        const auto& message = request.message();
        const Command* command = message.has_command() ? &message.command()
                                 : message.has_estop() ? &message.estop().command()
                                                       : nullptr;
        if (!command) {
            Reject(route, request, "", ErrorCode::EInvalidRequest);
            return;
        }
        if (command->device_id() != config.device_id || command->command_id().empty() ||
            command->timeout_ms() == 0 ||
            (request.channel() != ipc::DIRECT && request.channel() != ipc::RELAY)) {
            Reject(route, request, command->command_id(), ErrorCode::EInvalidRequest);
            return;
        }
        Pending pending;
        pending.route = route;
        pending.request_id = request.request_id();
        pending.command_id = command->command_id();
        pending.deadline = request.deadline_mono_us();
        const bool signed_stop_type = command->type() == protocol::CMD_ESTOP || command->type() == protocol::CMD_STOP;
        if (!signed_stop_type && (pending.deadline <= now ||
            pending.deadline > now + static_cast<std::uint64_t>(command->timeout_ms()) * 1000U)) {
            Reject(route, request, command->command_id(), ErrorCode::ECommandTimeout);
            return;
        }
        if (command->type() == protocol::CMD_ESTOP && command->priority() == 1 &&
            message.type() == protocol::ESTOP && message.has_estop()) {
            pending.deadline = now + std::max<uint64_t>(500000,static_cast<uint64_t>(command->timeout_ms())*1000U);
            StopAll(StopReason::Emergency, now, &pending);
            bridge.LatchEmergency();
            (void)latch.Latch("signed_estop");
            // Stop has already latched independently of ordinary request capacity.
            if (stops.size() >= kMaxStops) {
                // Stop was accepted independently of response tracking capacity.
                // Retain an honest Unknown terminal outcome on the reliable path.
                Reliable(route, Ack(pending, true, ErrorCode::Ok));
                Finish(pending, ErrorCode::EDeviceBusy, true, CompletionBasis::Unconfirmed);
                Reliable(route, std::move(pending.replies.front()));
                return;
            }
            pending.acknowledged = true;
            pending.replies.push_back(Ack(pending, true, ErrorCode::Ok));
            if (pending.tickets.empty())
                Finish(pending,
                       pending.error == ErrorCode::Ok ? ErrorCode::ECommandRejected : pending.error,
                       true, CompletionBasis::Unconfirmed);
            stops.emplace(next_token++, std::move(pending));
            return;
        }
        if (command->type() == protocol::CMD_ESTOP_CLEAR) {
            bool another_clear = false;
            for (const auto& entry : normal)
                another_clear = another_clear || (entry.second.clear && !entry.second.finished);
            if (request.channel() != ipc::DIRECT || request.tunneled() ||
                message.type() != protocol::COMMAND || !message.has_command() ||
                !command->params().empty() || command->priority() < 2 || command->priority() > 5 ||
                !bridge.EmergencyLatched() || !latch.Latched() || !latch.Healthy() ||
                StopUnknown() || !host.EmergencyClearReady(MonotonicUs()) || another_clear ||
                normal.size() >= kMaxNormal || reply_overflow_latched ||
                host.Capabilities().size() > 256) {
                const auto& blockers = host.EmergencyClearBlockers();
                Reject(route, request, command->command_id(), ErrorCode::ECommandRejected,
                       blockers.empty() ? "" : blockers.front().c_str());
                return;
            }
            pending.clear = true;
            pending.clear_key = command->key_id();
            pending.epoch = bridge.StopEpoch();
            auto& work = pending.clear_work;
            work.token = next_token++;
            work.stop_epoch = pending.epoch;
            work.deadline = pending.deadline;
            for (const auto& cap : host.Capabilities()) {
                if (cap.read_only) continue;
                auto& target = work.targets[work.count++];
                target.instance = cap.instance_id;
                target.fields = StopPredicateFieldsForOperations(cap.operations.data(), cap.operations.size());
            }
            if (!bridge.EnqueueClear(work)) {
                Reject(route, request, command->command_id(), ErrorCode::EDeviceBusy);
                return;
            }
            pending.acknowledged = true;
            pending.replies.push_back(Ack(pending, true, ErrorCode::Ok));
            normal.emplace(work.token, std::move(pending));
            return;
        }
        if (command->type() == protocol::CMD_STOP && message.type() == protocol::COMMAND &&
            message.has_command() && command->priority() >= 2 && command->priority() <= 5 &&
            command->params().size() == 1 && command->params().count("target_id")) {
            const auto* cap = Capability(command->params().at("target_id"));
            if (!cap || cap->read_only || !cap->stop_policy_approved) {
                Reject(route, request, command->command_id(), ErrorCode::ECommandRejected);
                return;
            }
            for (const auto& entry : normal)
                if (entry.second.clear && !entry.second.finished) {
                    bridge.LatchEmergency(); // New targeted STOP defeats pending global clear.
                    break;
                }
            pending.target = cap->runtime_id;
            pending.deadline = now + kStopConfirmBudgetUs;
            // Revoke RT permissions that have not reached Host admission. Keep
            // acknowledged tickets correlated: RequestCommandStop cancels unissued
            // Host work as Failed, while issued work retains its driver's terminal
            // classification/detail (or the unchanged deadline Unknown fallback).
            // Neither terminal delivery nor ordinary queue capacity delays STOP.
            for (auto& entry : normal) {
                auto& previous = entry.second;
                if (previous.target != pending.target || previous.finished || previous.acknowledged)
                    continue;
                previous.replies.push_back(Ack(previous, false, ErrorCode::ECommandRejected));
                previous.finished = true;
            }
            ++stop_calls;
            const auto ticket = host.RequestCommandStop(cap->instance_id, pending.deadline);
            pending.replies.push_back(Ack(pending, true, ErrorCode::Ok));
            pending.acknowledged = true;
            if (ticket.ok()) pending.tickets.insert(ticket.value());
            else Finish(pending, ticket.code(), true, CompletionBasis::Unconfirmed);
            if (stops.size() >= kMaxStops) {
                Reliable(route, std::move(pending.replies.front()));
                pending.replies.pop_front();
                if (!pending.finished) Finish(pending, ErrorCode::EDeviceBusy, true, CompletionBasis::Unconfirmed);
                Reliable(route, std::move(pending.replies.front()));
            } else stops.emplace(next_token++, std::move(pending));
            return;
        }
        if (message.type() != protocol::COMMAND || !message.has_command() ||
            normal.size() >= kMaxNormal || (bridge.EmergencyLatched() || StopUnknown())) {
            Reject(route, request, command->command_id(),
                   (bridge.EmergencyLatched() || StopUnknown()) ? ErrorCode::ECommandRejected
                                             : ErrorCode::EDeviceBusy);
            return;
        }
        const DriverCapability* cap = nullptr;
        if (!Decode(*command, pending.command, cap, now)) {
            Reject(route, request, command->command_id(), ErrorCode::EInvalidRequest,
                   command->type() == protocol::CMD_SET_LIFT && command->params().count("position_steps")
                       ? "改用 position + unit" : "");
            return;
        }
        pending.command.deadline_mono_us = pending.deadline;
        pending.target = cap->runtime_id;
        pending.epoch = bridge.StopEpoch();
        const auto token = next_token++;
        pending.recover_watchdog = MayRecoverWatchdog();
        // 到速/到位类命令要等机构真正动起来，租约不能短于它自己的确认预算，
        // 否则驱动会在链路看门狗周期到点就判超时。
        const auto channel_lease_us = request.channel() == ipc::DIRECT
                                          ? config.rt.watchdog_direct_us
                                          : config.rt.watchdog_relay_us;
        const auto budget_us = pending.deadline > now ? pending.deadline - now : 0;
        const auto lease_us = cap->completion_basis == CompletionBasis::FeedbackReached
                                  ? std::max<std::uint64_t>(channel_lease_us, budget_us)
                                  : channel_lease_us;
        if (!bridge.Enqueue(RtWork{
                token, pending.epoch, pending.command, cap->limits,
                cap->completion_basis == CompletionBasis::FeedbackReached, pending.recover_watchdog,
                lease_us})) {
            Reject(route, request, command->command_id(), ErrorCode::EDeviceBusy);
            return;
        }
        pending.channel = request.channel() == ipc::DIRECT ? control::CommandChannel::Direct
                                                           : control::CommandChannel::Relay;
        normal.emplace(token, std::move(pending));
    }
    void Decisions(std::uint64_t now) {
        RtDecision decision{};
        while (bridge.PopDecision(decision)) {
            auto found = normal.find(decision.token);
            if (found == normal.end())
                continue;
            auto& pending = found->second;
            if (pending.finished || pending.acknowledged)
                continue;
            auto error = decision.error;
            if (pending.epoch != bridge.StopEpoch() || bridge.EmergencyLatched() ||
                (bridge.WatchdogTripped() && (!pending.recover_watchdog || !MayRecoverWatchdog())))
                error = ErrorCode::ECommandRejected;
            const auto admission_now = std::max(now, MonotonicUs());
            if (pending.deadline <= admission_now ||
                decision.authorized_until_mono_us <= admission_now)
                error = ErrorCode::ECommandTimeout;
            if (error != ErrorCode::Ok) {
                pending.replies.push_back(Ack(pending, false, error));
                pending.finished = true;
                continue;
            }
            pending.command.deadline_mono_us =
                std::min(pending.command.deadline_mono_us, decision.authorized_until_mono_us);
            ++submit_calls;
            auto ticket = host.Submit(pending.command);
            pending.replies.push_back(Ack(pending, ticket.ok(), ticket.code()));
            if (ticket.ok()) {
                pending.acknowledged = true;
                pending.tickets.insert(ticket.value());
                // Only a successful Host admission renews the command lease.
                // Rejected/queue-full/stale-feedback messages never feed it.
                if (!bridge.ControlIntent(pending.channel, true, now)) {
                    StopAll(StopReason::Emergency, now);
                    bridge.LatchEmergency();
            (void)latch.Latch("safety_overflow");
                }
            } else
                pending.finished = true;
        }
    }
    void AbortClear(Pending& pending, ErrorCode error, bool unknown) {
        StopAll(StopReason::Emergency, MonotonicUs());
        bridge.LatchEmergency();
        (void)latch.Latch("clear_aborted");
        Finish(pending, error, unknown, CompletionBasis::Unconfirmed);
    }
    void ClearDecisions() {
        RtClearDecision result{};
        while (bridge.PopClearDecision(result)) {
            auto found = normal.find(result.token);
            if (found == normal.end() || !found->second.clear || found->second.finished) continue;
            auto& pending = found->second;
            const auto now = MonotonicUs();
            if (!result.accepted || pending.epoch != bridge.StopEpoch() ||
                result.stop_epoch != pending.epoch || now >= pending.deadline ||
                StopUnknown() || reply_overflow_latched || !latch.Healthy() ||
                !host.EmergencyClearReady(now)) {
                AbortClear(pending, now >= pending.deadline ? ErrorCode::ECommandTimeout
                                                           : ErrorCode::ECommandRejected,
                           now >= pending.deadline);
                continue;
            }
            if (!result.commit) {
                const auto persisted = latch.PersistSignedClear(pending.clear_key, pending.command_id);
                // fsync can consume the entire signed deadline; never commit a late write.
                if (!persisted.ok() || MonotonicUs() >= pending.deadline ||
                    bridge.StopEpoch() != pending.epoch) {
                    AbortClear(pending, persisted.ok() ? ErrorCode::ECommandTimeout : persisted.code(),
                               persisted.ok());
                    continue;
                }
                pending.clear_work.commit = true;
                if (!bridge.EnqueueClear(pending.clear_work))
                    AbortClear(pending, ErrorCode::EDeviceBusy, false);
            } else {
                bridge.RefreshHealth();
                if (!bridge.ConfirmClear(pending.epoch) ||
                    !host.ClearEmergencyLatch(MonotonicUs(), pending.deadline).ok() ||
                    MonotonicUs() >= pending.deadline) {
                    AbortClear(pending, ErrorCode::ECommandRejected, false);
                    continue;
                }
                latch.ConfirmSignedClear();
                // No driver Submit or setpoint restoration. Only the live RT mode and
                // independent stopped feedback permit a confirmed result.
                Finish(pending, ErrorCode::Ok, false, CompletionBasis::FeedbackReached);
                if (!pending.replies.empty()) *pending.replies.back().mutable_state() = State();
            }
        }
        const auto now = MonotonicUs();
        for (auto& entry : normal)
            if (entry.second.clear && !entry.second.finished && now >= entry.second.deadline)
                AbortClear(entry.second, ErrorCode::ECommandTimeout, true);
    }
    void Events() {
        for (std::size_t n = 0; n < 1024; ++n) {
            const auto result = host.PollResultWithDetail();
            if (!result.ok())
                break;
            const auto& envelope = result.value();
            const auto& event = envelope.event;
            if (!Terminal(event.phase))
                continue;
            auto stop = stop_tracking.find(event.ticket);
            if (stop != stop_tracking.end()) {
                StopOutcome(stop->second.instance, event.phase, event.error, event.completion_basis,
                            stop->second.round == stop_round);
                stop_tracking.erase(stop);
            }
            for (auto* collection : {&normal, &stops})
                for (auto& item : *collection) {
                    auto& pending = item.second;
                    if (!pending.tickets.erase(event.ticket))
                        continue;
                    // Select the message by the same arbitration as its error.
                    const bool select = event.phase == Phase::Unknown ||
                        (event.phase == Phase::Failed && !pending.unknown) ||
                        (event.phase == Phase::Confirmed && !pending.unknown && !pending.failed);
                    if (select) {
                        std::memset(pending.terminal_message,0,sizeof(pending.terminal_message));
                        if (envelope.origin != HostDetailOrigin::None)
                            std::memcpy(pending.terminal_message,envelope.detail.message,sizeof(pending.terminal_message));
                        pending.detail_ticket = event.ticket;
                        pending.detail_origin = envelope.origin;
                    }
                    if (event.phase == Phase::Unknown) {
                        pending.unknown = true;
                        pending.error = event.error;
                    } else if (event.phase == Phase::Failed) {
                        pending.failed = true;
                        if (!pending.unknown)
                            pending.error = event.error;
                    } else if (pending.basis == CompletionBasis::Unconfirmed ||
                               event.completion_basis == CompletionBasis::WriteAck)
                        pending.basis = event.completion_basis;
                    if (pending.tickets.empty())
                        Finish(pending, pending.error, pending.unknown, pending.basis, pending.terminal_message);
                }
        }
    }
    void Replies(std::uint64_t now) {
        // A blocked peer must not head-of-line block another peer's replies.
        const auto count = deferred.size();
        std::set<std::string> blocked;
        for (std::size_t n = 0; n < count; ++n) {
            auto item = std::move(deferred.front());
            deferred.pop_front();
            if (blocked.count(item.route) || !server.SendReply(item.route, item.reply).ok()) {
                ++reply_backpressure_count;
                blocked.insert(item.route);
                deferred.push_back(std::move(item));
            }
        }
        for (auto* collection : {&normal, &stops})
            for (auto it = collection->begin(); it != collection->end();) {
                auto& pending = it->second;
                if (!pending.finished && pending.deadline <= now) {
                    if (pending.acknowledged)
                        Finish(pending, ErrorCode::ECommandTimeout, true,
                               CompletionBasis::Unconfirmed);
                    else {
                        pending.replies.push_back(Ack(pending, false, ErrorCode::ECommandTimeout));
                        pending.finished = true;
                    }
                }
                while (!pending.replies.empty()) {
                    if (!server.SendReply(pending.route, pending.replies.front()).ok()) {
                        ++reply_backpressure_count;
                        break;
                    }
                    pending.replies.pop_front();
                }
                // Retain accepted terminal replies until the DEALER drains them; do
                // not consume ordinary queue storage needed by the stop mailbox.
                if (pending.finished && pending.replies.empty())
                    it = collection->erase(it);
                else
                    ++it;
            }
    }
    ipc::State State() {
        ipc::State state;
        state.set_driver_submit_count(submit_calls);
        state.set_driver_dispatch_count(host.Stats().dispatched);
        state.set_stop_request_count(stop_calls);
        state.set_sequence(++sequence);
        state.set_stop_unknown_count(stop_unknown_count);
        state.set_safety_event_seq(safety_event_seq);
        state.set_safety_event_overflow_count(safety_event_overflow_count);
        state.set_control_overflow_count(bridge.ControlOverflows());
        state.set_health_overflow_count(bridge.HealthOverflows());
        state.set_reply_backpressure_count(reply_backpressure_count);
        state.set_snapshot_overflow_count(bridge.SnapshotOverflows());
        for (const auto& event : safety_events) *state.add_safety_events() = event;
        for (const auto& entry : stop_outcomes) *state.add_stop_outcomes() = entry.second;
        auto* message = state.mutable_message();
        message->set_type(protocol::STATUS_REPORT);
        BootId transport = boot;
        for (std::size_t i = 0; i < 8; ++i)
            transport.bytes[15 - i] ^= static_cast<std::uint8_t>(sequence >> (i * 8U));
        transport.bytes[6] = (transport.bytes[6] & 15U) | 64U;
        transport.bytes[8] = (transport.bytes[8] & 63U) | 128U;
        message->set_id(BootString(transport));
        message->set_ts_us(WallClockUs());
        auto* status = message->mutable_status();
        status->set_device_id(config.device_id);
        status->set_boot_id(BootString(boot));
        status->set_schema_version(2);
        status->set_estop_state_known(latch.Healthy());
        // 急停状态只看本次运行内的锁存：文件里的历史原因只作记录，不决定现在是不是急停。
        status->set_estop_latched(bridge.EmergencyLatched() || StopUnknown());
        status->set_estop_clear_supported(latch.Healthy());
        for (const auto& blocker : host.EmergencyClearBlockers())
            status->add_estop_clear_blockers(blocker);
        for (const auto& reason : nlohmann::json::parse(latch.ReasonsJson()))
            status->add_estop_reasons(reason.get<std::string>());
        if (StopUnknown()) status->add_estop_reasons("stop_unknown");
        status->set_sample_seq(sequence);
        status->set_clock_domain("device_monotonic");
        status->set_validity(protocol::VALIDITY_VALID);
        status->set_max_age_ms(config.status_interval_ms * 3);
        // 真机不能报 mock：这个值只属于软件总线台架。现场一旦看到 mock，上位机会判成
        // "未上电/未就绪"，而实际三个模块都在正常工作。
        const bool mock_topology = !config.mock_buses.empty();
        status->set_mode(StopUnknown()               ? "stop_unknown"
                         : bridge.EmergencyLatched() ? "estop"
                         : bridge.WatchdogTripped()  ? "stopped"
                         : mock_topology             ? "mock"
                                                     : "running");
        auto* capabilities = status->mutable_capabilities();
        capabilities->set_protocol_version("1.0");
        capabilities->set_dictionary_version(1);
        for (const auto& cap : host.Capabilities()) {
            auto* item = capabilities->add_targets();
            item->set_target_id(cap.runtime_id);
            item->set_kind(cap.kind);
            // 只读实例不受急停锁存影响：陀螺仪在急停期间照旧上报姿态。
            const bool actuator_latched = !cap.read_only && (bridge.EmergencyLatched() || StopUnknown());
            item->set_available(cap.available && !actuator_latched);
            item->set_reason(actuator_latched ? "急停锁存中" : cap.source);
            item->set_feedback(Basis(cap.completion_basis));
            std::set<int> commands;
            for (auto op : cap.operations) {
                const auto type = CommandTypeFor(op);
                if (type != protocol::CMD_UNKNOWN && commands.insert(type).second)
                    item->add_supported_commands(type);
            }
            for (auto channel : cap.channels) item->add_channels(channel);
            for (const auto& unit : cap.position_units) item->add_position_units(unit);
            if (cap.deprecated_brush_channel &&
                std::find(cap.channels.begin(), cap.channels.end(), cap.deprecated_brush_channel) != cap.channels.end()) {
                item->set_deprecated_brush_channel(cap.deprecated_brush_channel);
                item->add_supported_commands(protocol::CMD_SET_BRUSH); // deprecated configured alias
            }
            const auto has = [&](Operation operation) {
                return std::find(cap.operations.begin(), cap.operations.end(), operation) !=
                       cap.operations.end();
            };
            auto range = [&](const char* parameter, float maximum, const char* unit) {
                auto* value = item->add_ranges();
                value->set_parameter(parameter);
                value->set_min_value("0");
                value->set_max_value(std::to_string(maximum));
                value->set_unit(unit);
            };
            if (has(Operation::SetThrusterPercent) || has(Operation::SetSuctionOutput) ||
                has(Operation::SetAirKnifeOutput))
                range("output_percent", cap.limits.max_percent, "%");
            if (has(Operation::Climb))
                range("speed_mps", cap.limits.max_climb_speed_mps, "m/s");
            for (const auto& unit : cap.position_units) {
                const auto& limits = unit == "mm" ? cap.lift_mm : cap.lift_deg;
                if (!limits.present) continue;
                auto* value = item->add_ranges();
                value->set_parameter("position");
                value->set_min_value(RangeNumber(limits.range_min));
                value->set_max_value(RangeNumber(limits.range_max));
                value->set_unit(unit);
            }
            if (has(Operation::SetSuspensionPosition)) {
                // 吊点范围是扣掉两侧停止预留后的可用行程，单位是原始步数，不是毫米/度。
                auto* value = item->add_ranges();
                value->set_parameter("position_steps");
                value->set_min_value(std::to_string(cap.suspension_lower));
                value->set_max_value(std::to_string(cap.suspension_upper));
                value->set_unit("steps");
            }
            DriverSnapshot snapshot{};
            if (!host.ReadSnapshot(cap.instance_id, snapshot).ok())
                continue;
            // 陀螺仪是零命令只读实例：不发布操作集，姿态通过下面的普通快照通道上报。
            bridge.PushSnapshot(snapshot);
            auto* target = status->add_targets();
            target->set_target_id(cap.runtime_id);
            target->set_boot_id(BootString(snapshot.boot_id));
            target->set_sample_seq(snapshot.sample_seq);
            target->set_sample_mono_us(snapshot.sample_mono_us);
            target->set_received_mono_us(snapshot.received_mono_us);
            target->set_validity(static_cast<protocol::SampleValidity>(snapshot.validity));
            target->set_max_age_ms(snapshot.max_age_ms);
            target->set_clock_domain("device_monotonic");
            target->set_error_code(ToString(snapshot.error));
            target->set_timestamp_source(static_cast<protocol::TimestampSource>(snapshot.timestamp_source));
            target->set_capture_uncertainty_us(snapshot.capture_uncertainty_us);
            target->set_pressure_reference(static_cast<protocol::PressureReference>(snapshot.pressure_reference));
            target->set_has_quality(snapshot.has_quality);
            if (snapshot.has_quality)
                target->set_quality(snapshot.quality);
            if (snapshot.has_manufacturer_error)
                target->set_manufacturer_error(std::to_string(snapshot.manufacturer_error));
            auto values = [&](const DriverValues& v, std::uint32_t fields, bool measured) {
                auto* map = measured ? target->mutable_measured() : target->mutable_target();
                auto add = [&](ValueField bit, const char* name, float value) {
                    if (fields & FieldMask(bit)) {
                        (*map)[name] = std::to_string(value);
                        target->add_valid_fields(std::string(measured ? "measured." : "target.") +
                                                 name);
                    }
                };
                add(ValueField::Percent, "output_percent", v.percent);
                add(ValueField::SpeedMps, "speed_mps", v.speed_mps);
                add(ValueField::PositionMm, "position_mm", v.position_mm);
                add(ValueField::CurrentA, "current_a", v.current_a);
                add(ValueField::TemperatureC, "temperature_c", v.temperature_c);
                add(ValueField::Pressure, "pressure_pa", v.pressure_pa);
                add(ValueField::Humidity, "humidity_rh", v.humidity_rh);
                add(ValueField::Voltage, "voltage_v", v.voltage_v);
                add(ValueField::PositionDeg, "position_deg", v.position_deg);
                add(ValueField::Attitude, "attitude_roll_rad", v.attitude_rad[0]);
                add(ValueField::Attitude, "attitude_pitch_rad", v.attitude_rad[1]);
                add(ValueField::Attitude, "attitude_yaw_rad", v.attitude_rad[2]);
                if (fields & FieldMask(ValueField::PositionCounts)) {
                    (*map)["position_counts"] = std::to_string(v.position_counts);
                    target->add_valid_fields(std::string(measured ? "measured." : "target.") + "position_counts");
                }
                if (fields & FieldMask(ValueField::Enabled)) {
                    (*map)["enabled"] = v.enabled ? "true" : "false";
                    target->add_valid_fields(measured ? "measured.enabled" : "target.enabled");
                }
                if (fields & FieldMask(ValueField::OutputBitmap)) {
                    // 逐路输出回读位图按十进制整数串下发，不经 float，避免精度与格式歧义。
                    (*map)["output_bitmap"] = std::to_string(v.output_bitmap);
                    target->add_valid_fields(std::string(measured ? "measured." : "target.") +
                                             "output_bitmap");
                }
            };
            values(snapshot.target, snapshot.target_fields, false);
            values(snapshot.measured, snapshot.measured_fields, true);
        }
        // 待接驱动只声明能力、不出实例：目标出现在能力表里但恒不可用，驱动补齐后原地生效。
        // 不进驱动主机，停车、看门狗、在线判定都不会看见它，因此不会拖住其它模块。
        for (const auto& instance : config.instances) {
            if (!instance.pending) continue;
            auto* item = capabilities->add_targets();
            item->set_target_id(instance.runtime_id);
            // 待接的辅助硬件按型号声明类别：吊点发绝对步数，陀螺仪只上报姿态、不下发命令。
            const bool suspension = instance.model == "im57ec20";
            const bool imu = instance.model == "wtgahrs02a";
            item->set_kind(suspension ? "suspension" : imu ? "imu" : "lift");
            item->set_available(false);
            item->set_reason("驱动未接入");
            item->set_feedback(Basis(instance.completion_basis));
            if (suspension) {
                item->add_supported_commands(protocol::CMD_SET_POSITION);
                item->add_supported_commands(protocol::CMD_STOP);
            } else if (!imu) {
                item->add_supported_commands(protocol::CMD_SET_LIFT);
                item->add_supported_commands(protocol::CMD_STOP);
                // 关节型升降支持显式使能与失能；直线推杆没有这个操作。
                if (instance.model == "p65max_s") item->add_supported_commands(protocol::CMD_SET_LIFT_ENABLE);
            }
            auto unit = [&](const char* name, const LiftRangeOptions& limits) {
                item->add_position_units(name);
                auto* value = item->add_ranges();
                value->set_parameter("position");
                value->set_min_value(RangeNumber(limits.range_min));
                value->set_max_value(RangeNumber(limits.range_max));
                value->set_unit(name);
            };
            if (instance.lift_options.mm.present) unit("mm", instance.lift_options.mm);
            if (instance.lift_options.deg.present) unit("deg", instance.lift_options.deg);
        }
        // Driver reads can take new device_monotonic samples. Timestamp the
        // completed aggregate observation, not the Tick/query entry time.
        // Use the actual clock, never a maximum/clamp of driver timestamps:
        // genuinely future or invalid source samples must remain unusable.
        const auto observed_mono_us = MonotonicUs();
        status->set_sample_mono_us(observed_mono_us);
        status->set_received_mono_us(observed_mono_us);
        return state;
    }
    void Tick(std::uint64_t now) {
        // 有在途命令就续期：命令仍在执行说明控制意图有效，
        // 否则到速/到位类命令会在等反馈期间被命令看门狗误判为超时。
        for (const auto& entry : normal) {
            const auto& pending = entry.second;
            if (!pending.finished && pending.acknowledged) {
                bridge.ControlIntent(pending.channel, true, now);
                break;
            }
        }
        bridge.RefreshHealth();
        const auto epoch = bridge.WatchdogEpoch();
        if (epoch != watchdog_epoch) {
            watchdog_epoch = epoch;
            StopAll(StopReason::Watchdog, now);
        }
        // Receive remains live even when normal work/terminal reply storage is full.
        for (std::size_t n = 0; n < 128; ++n) {
            ipc::Request request;
            std::string route;
            if (!server.Receive(request, route))
                break;
            // A request can be created after Tick sampled now, while this drain
            // is still receiving. Observe admission time per received request;
            // preserve a later caller-supplied boundary without moving deadlines.
            Handle(request, route, std::max(now, MonotonicUs()));
        }
        if (hooks.before_decisions)
            hooks.before_decisions(hooks.context);
        Decisions(now);
        host.Tick(now);
        for (const auto& cap : host.Capabilities()) {
            DriverSnapshot sample{};
            if (host.ReadSnapshot(cap.instance_id, sample).ok())
                bridge.PushSnapshot(sample);
        }
        Events();
        ClearDecisions();
        if (stop_unknown_latched && !latch.Latched()) (void)latch.Latch("stop_unknown");
        if (safety_overflow_latched && !bridge.EmergencyLatched()) {
            StopAll(StopReason::Emergency, now);
            bridge.LatchEmergency();
            (void)latch.Latch("safety_overflow");
        }
        Replies(now);
        if (now - last_state >= static_cast<std::uint64_t>(config.status_interval_ms) * 1000U) {
            last_state = now;
            server.Publish(State());
        }
    }
};
RuntimePipeline::RuntimePipeline(const DeviceConfig& cfg, RtBridge& bridge, driver::BootId boot,
                                 int high_water, driver::DriverModelRegistry registry,
                                 RuntimePipelineHooks hooks,
                                 std::unique_ptr<driver::HostTransportFactory> transport_factory)
    : impl_(std::make_unique<Impl>(cfg, bridge, boot, high_water, registry, hooks,
                                   std::move(transport_factory))) {}
RuntimePipeline::~RuntimePipeline() = default;
void RuntimePipeline::Tick(std::uint64_t now) {
    impl_->Tick(now);
}
void RuntimePipeline::FailClosed(std::uint64_t now) noexcept {
    // Last-resort physical/mock action precedes every allocating map/journal
    // or transport operation. One misbehaving driver cannot skip the rest.
    auto& p = *impl_;
    for (const auto& cap : p.host.Capabilities()) {
        if (!cap.stop_policy_approved)
            continue;
        ++p.stop_calls;
        try {
            (void)p.host.RequestStop({cap.instance_id, StopReason::Emergency, now + kStopConfirmBudgetUs});
        } catch (...) { /* Continue all instances; shutdown reports Unknown. */
        }
    }
    p.bridge.LatchEmergency();
    try { (void)p.latch.Latch("fail_closed"); } catch (...) {}
}
Status RuntimePipeline::Shutdown(std::uint64_t now) {
    auto& p = *impl_;
    if (p.shutting_down)
        return Status(ErrorCode::EDeviceOffline);
    p.shutting_down = true;
    p.StopAll(StopReason::Shutdown, now);
    p.bridge.LatchEmergency();
    // 正常停机不是急停：不往锁存文件里写原因，否则每次重启都会在开机时被当成急停恢复。
    p.host.Tick(now);
    p.Events();
    for (auto& item : p.normal) {
        auto& pending = item.second;
        if (!pending.finished && !pending.acknowledged) {
            pending.replies.push_back(p.Ack(pending, false, ErrorCode::EDeviceOffline));
            pending.finished = true;
        }
    }
    // Close explicitly produces Unknown for remaining issued tickets. Consume
    // those terminal events before destroying the host, then retry Close.
    for (std::size_t n = 0; n < 4; ++n) {
        if (p.host.Close().ok())
            break;
        p.Events();
    }
    for (auto* collection : {&p.normal, &p.stops})
        for (auto& item : *collection)
            if (!item.second.finished)
                p.Finish(item.second, ErrorCode::EDeviceOffline, true,
                         CompletionBasis::Unconfirmed);
    const auto budget = MonotonicUs() + 200000;
    do {
        p.Replies(MonotonicUs());
        p.server.Publish(p.State());
        // Core may durably ACK the safety journal during bounded shutdown.
        ipc::Request request;
        std::string route;
        for (std::size_t n = 0; n < 128 && p.server.Receive(request, route); ++n) {
            if (request.body_case() == ipc::Request::kQueryState)
                p.Handle(request, route, MonotonicUs());
            else
                p.Reject(route, request, "", ErrorCode::EDeviceOffline);
        }
        if (p.normal.empty() && p.stops.empty() && p.deferred.empty() && p.safety_events.empty())
            return Status::Ok();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (MonotonicUs() < budget);
    std::fprintf(stderr,
                 "shutdown retained undelivered IPC: normal=%zu stops=%zu replies=%zu safety=%zu\n",
                 p.normal.size(), p.stops.size(), p.deferred.size(), p.safety_events.size());
    return Status(ErrorCode::EDeviceBusy);
}
}  // namespace km3::middleware
