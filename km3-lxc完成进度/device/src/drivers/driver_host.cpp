#include "km3/driver_host.hpp"
#include <algorithm>
#include <array>
#include <limits>
#include <cstring>
#include <set>
#include "km3/clock.hpp"

namespace km3::driver {
namespace {
bool Supports(const DriverModelRegistration& registration, Operation operation) {
    for (std::size_t i = 0; i < registration.operation_count; ++i) if (registration.operations[i] == operation) return true;
    return false;
}
struct DetailSlot {
    HostDetailOrigin origin = HostDetailOrigin::None;
    char message[192]{};
};
// Validate the entire bounded source, but retain only complete code points
// fitting the 191-byte payload. A source cut at its capacity is a truncation.
bool CopyDetail(char (&out)[192], const char (&in)[192]) {
    std::size_t i = 0, kept = 0;
    while (i < sizeof(in) && in[i]) {
        const auto lead = static_cast<unsigned char>(in[i]);
        std::size_t n = lead < 0x80 ? 1 : lead >= 0xc2 && lead <= 0xdf ? 2 :
                        lead >= 0xe0 && lead <= 0xef ? 3 : lead >= 0xf0 && lead <= 0xf4 ? 4 : 0;
        if (!n) return false;
        if (i + n > sizeof(in)) break;
        for (std::size_t j = 1; j < n; ++j)
            if ((static_cast<unsigned char>(in[i+j]) & 0xc0) != 0x80) return false;
        const auto second = n > 1 ? static_cast<unsigned char>(in[i+1]) : 0;
        if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0) ||
            (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90)) return false;
        if (i + n <= sizeof(out)-1) kept = i+n;
        i += n;
    }
    std::memcpy(out, in, kept); out[kept] = 0;
    return true;
}
struct Record {
    bool used = false;
    bool accepted_read = false;
    bool issued = false;
    bool sent = false;
    bool sent_read = false;
    bool terminal = false;
    CommandTicket ticket = 0;
    CommandTicket local_ticket = 0;
    InstanceId instance_id = 0;
    std::uint64_t deadline = 0;
    DriverCommand command{};
    ResultEvent final{};
    DetailSlot accepted_detail{}, sent_detail{}, terminal_detail{};
};
void Finish(Record& r, BootId boot, Phase phase, ErrorCode code, std::uint64_t now,
            CompletionBasis basis = CompletionBasis::Unconfirmed) {
    r.terminal_detail = {};
    r.terminal_detail.origin = HostDetailOrigin::Host;
    const auto* text = ToString(code);
    std::memcpy(r.terminal_detail.message, text, std::strlen(text)+1);
    r.terminal = true;
    r.final = {r.ticket, r.instance_id, boot, phase, basis, code, false, 0, now};
}
// 驱动侧停止锁存复位。默认实现返回 ECommandRejected，表示"本驱动没有自带锁存"，
// 这与"复位失败"必须分开：前者照常清上层锁存，后者要原样保留并把原因带回去。
bool ReleaseDriverLatch(IDriver& driver, Status& error) {
    const Status released = driver.ReleaseStopLatch();
    if (released.ok() || released.code() == ErrorCode::ECommandRejected) {
        error = Status::Ok();
        return true;
    }
    error = released;
    return false;
}
}
struct DriverHost::Impl {
    struct Instance {
        const DriverInstance* config = nullptr;
        DriverModelRegistration registration{};
        IDriver* driver = nullptr;
        bool stop_latched = false;
        Record stop;
        std::vector<CanFilter> filters;
        StopReason stop_reason = StopReason::Emergency;
        bool watchdog_stop_confirmed = false;
        bool command_stop_recoverable = false;
        bool has_stop_predicate = false;
        bool read_only = false;
        std::shared_ptr<lift::Binding> binding;
        lift::ICommandDetailSource* detail_source = nullptr;
    };
    struct Owner {
        BusEndpoint endpoint;
        bool software = false;
        std::unique_ptr<ICanDevice> can;
        std::unique_ptr<IRs485Device> serial;
        lift::IDelegatedLiftEndpoint* delegated = nullptr;
        std::size_t module_slot = kMaxDriverInstances;
    };
    DeviceConfig config;
    BootId boot{};
    std::uint64_t now = 1;
    CommandTicket next_ticket = 1;
    bool running = false;
    bool accepting = false;
    std::vector<Instance> instances;
    std::vector<Owner> owners;
    std::vector<DriverCapability> capabilities;
    std::vector<std::string> emergency_clear_blockers;
    std::array<Record, kMaxDriverPending> records{};
    HostStats stats;
    std::uint64_t nondelegated_opens = 0;
    struct ModuleOpen {
        bool occupied = false;
        lift::IpcGeneration generation{};
        std::uint64_t high_water = 0;
    };
    std::array<ModuleOpen, kMaxDriverInstances> module_opens{};
    void Refresh() {
        for (std::size_t i=0;i<instances.size() && i<capabilities.size();++i)
            if (instances[i].binding) capabilities[i].available = instances[i].binding->Ready();
        for (const auto& owner : owners) if (owner.delegated && owner.module_slot < module_opens.size()) {
            auto& module = module_opens[owner.module_slot];
            module.high_water = std::max(module.high_water, owner.delegated->Readiness().physical_open_count);
        }
        stats.endpoint_open_count = nondelegated_opens;
        for (const auto& module : module_opens) if (module.occupied) stats.endpoint_open_count += module.high_water;
    }
    bool BindOwner(Owner& owner, const lift::IpcGeneration& generation) {
        if (owner.module_slot < module_opens.size())
            return module_opens[owner.module_slot].generation == generation;
        for (std::size_t i=0;i<module_opens.size();++i)
            if (module_opens[i].occupied && module_opens[i].generation == generation) {
                owner.module_slot=i; return true;
            }
        for (std::size_t i=0;i<module_opens.size();++i) if (!module_opens[i].occupied) {
            module_opens[i] = {true,generation,0}; owner.module_slot=i; return true;
        }
        return false;
    }
    ~Impl() { Release(); }
    void Release() {
        Refresh();
        for (auto& x : instances) if (x.driver) { x.registration.factory.destroy(x.driver); x.driver = nullptr; }
        for (auto& owner : owners) { if (owner.can) owner.can->Close(); if (owner.serial) owner.serial->Close(); }
        instances.clear(); owners.clear(); capabilities.clear(); emergency_clear_blockers.clear();
        running = accepting = false;
    }
    Instance* Find(InstanceId id) {
        for (auto& x : instances) if (x.config->instance_id == id) return &x;
        return nullptr;
    }
    std::size_t Queued() const {
        std::size_t n = 0;
        for (const auto& r : records) if (r.used && !r.issued && !r.terminal) ++n;
        return n;
    }
    CommandTicket NewTicket() {
        if (next_ticket == 0 || next_ticket == std::numeric_limits<CommandTicket>::max()) return 0;
        return next_ticket++;
    }
    Record* Match(Instance& x, CommandTicket local) {
        if (local && x.stop.used && x.stop.local_ticket == local) return &x.stop;
        for (auto& r : records) if (r.used && r.instance_id == x.config->instance_id && r.local_ticket == local && local != 0) return &r;
        return nullptr;
    }
    void Drain(Instance& x) {
        // 有界轮询防坏型号在一次Tick里无限产生事件；未取事件仍留型号队列。
        for (std::size_t i = 0; i < 3 * (kMaxDriverPending + 1); ++i) {
            auto event = x.driver->PollResult(); if (!event.ok()) break;
            // Binding changes detail on Poll. Copy exact-local before the next Poll,
            // including advisory failures; never ask ticket zero for a latest value.
            lift::CommandDetail detail{};
            const bool has_detail = event.value().ticket && x.detail_source &&
                x.detail_source->ReadCommandDetail(event.value().ticket, detail) &&
                detail.ticket == event.value().ticket && detail.instance_id == event.value().instance_id;
            DetailSlot slot{};
            if (has_detail && CopyDetail(slot.message, detail.message)) slot.origin = HostDetailOrigin::Driver;
            if (!ValidateResultEvent(event.value()).ok() || event.value().instance_id != x.config->instance_id ||
                !std::equal(std::begin(event.value().boot_id.bytes),std::end(event.value().boot_id.bytes),std::begin(boot.bytes))) continue;
            auto* r = Match(x, event.value().ticket); if (!r || r->terminal) continue;
            const auto& e = event.value();
            if (e.phase == Phase::Accepted && !r->accepted_read && r->accepted_detail.origin == HostDetailOrigin::None)
                r->accepted_detail = slot;
            if (e.phase == Phase::Sent) {
                if (!r->sent) r->sent_detail = slot;
                r->sent = true;
            }
            else if (e.phase == Phase::Confirmed || e.phase == Phase::Failed || e.phase == Phase::Unknown) {
                if (e.phase == Phase::Confirmed && (e.event_mono_us > r->deadline || e.completion_basis != x.config->completion_basis))
                    Finish(*r,boot,Phase::Unknown,e.event_mono_us > r->deadline ? ErrorCode::ECommandTimeout : ErrorCode::EVerifyFailed,now);
                else { r->final = e; r->final.ticket = r->ticket; r->terminal_detail = slot; r->terminal = true; }
                if (r == &x.stop) x.watchdog_stop_confirmed =
                    r->final.phase == Phase::Confirmed && r->final.error == ErrorCode::Ok;
            }
        }
    }
    Result<HostResult> ReadRecord(Record& r) {
        if (!r.used) return Result<HostResult>::Err(ErrorCode::ENotFound);
        HostResult out{};
        const DetailSlot* slot = nullptr;
        bool reclaim = false;
        if (!r.accepted_read) {
            r.accepted_read = true; slot = &r.accepted_detail;
            out.event = {r.ticket,r.instance_id,boot,Phase::Accepted,CompletionBasis::Unconfirmed,ErrorCode::Ok,false,0,now};
        } else if (r.sent && !r.sent_read) {
            r.sent_read = true; slot = &r.sent_detail;
            out.event = {r.ticket,r.instance_id,boot,Phase::Sent,CompletionBasis::Unconfirmed,ErrorCode::Ok,false,0,now};
        } else if (r.terminal) {
            out.event = r.final; slot = &r.terminal_detail; reclaim = true;
        } else return Result<HostResult>::Err(ErrorCode::ENotFound);
        out.local_ticket = r.local_ticket;
        out.origin = slot->origin;
        out.detail.ticket = r.ticket; out.detail.instance_id = r.instance_id;
        std::memcpy(out.detail.message, slot->message, sizeof(out.detail.message));
        // Copy all identity and phase detail before returning credit to Submit.
        if (reclaim) r = {};
        return Result<HostResult>::Ok(out);
    }
};
DriverHost::DriverHost() : impl_(std::make_unique<Impl>()) {}
DriverHost::~DriverHost() = default;
Status DriverHost::Start(const DeviceConfig& cfg, DriverModelRegistry registry, BootId boot,
                         HostTransportFactory* factory) {
    auto& h = *impl_;
    if (h.running) return Status(ErrorCode::EDeviceBusy);
    auto valid = ValidateDriverConfig(cfg); if (!valid.ok()) return valid;
    if (!IsValidBootId(boot) || (registry.count && registry.entries == nullptr)) return Status(ErrorCode::EInvalidConfig);
    std::set<std::string> models;
    for (std::size_t i = 0; i < registry.count; ++i) {
        const auto& model = registry.entries[i];
        if (!model.factory.model || !model.factory.create || !model.factory.destroy || !model.kind ||
            model.factory.api_version != kDriverApiVersion ||
            // 陀螺仪是零命令的只读传感器：允许 operation_count == 0，但仍不许是软件替身。
            (std::strcmp(model.kind, "imu") == 0 ?
                (model.software_only || model.operation_count != 0) : (!model.operations || !model.operation_count)) ||
            !models.insert(model.factory.model).second) return Status(ErrorCode::EInvalidConfig);
    }
    // 全部型号/绑定预检先于首个HAL工厂调用。
    for (const auto& x : cfg.instances) {
        const DriverModelRegistration* found = nullptr;
        for (std::size_t i = 0; i < registry.count; ++i) if (x.model == registry.entries[i].factory.model) found = &registry.entries[i];
        if (!found) {
            // 未接入的待接模块可能没编进本板固件：跳过它，不能让一个没上电的模块拖垮整机。
            if (x.pending) continue;
            return Status(ErrorCode::EInvalidConfig);
        }
        // 待接驱动只核型号：能力表要按型号发布操作集，总线与物理参数等驱动补齐后再核。
        if (x.pending) continue;
        // Typed model options are matched against registration metadata before any HAL creation.
        const std::string kind = found->kind;
        if (x.lift_options.present != (kind == "lift") ||
            x.pressure_options.present != (kind == "pressure") ||
            x.relay_options.present != (kind == "relay") ||
            x.suspension_options.present != (kind == "suspension") ||
            (kind == "imu") != (x.model == "wtgahrs02a"))
            return Status(ErrorCode::EInvalidConfig);
        if (kind == "lift" &&
            ((x.lift_options.mm.present && !Supports(*found, Operation::SetLiftPositionMm)) ||
             (x.lift_options.deg.present && !Supports(*found, Operation::SetLiftPositionDeg)) ||
             !Supports(*found, Operation::StopLift)))
            return Status(ErrorCode::EInvalidConfig);
        if (kind == "suspension" &&
            (!Supports(*found, Operation::SetSuspensionPosition) || !Supports(*found, Operation::StopSuspension)))
            return Status(ErrorCode::EInvalidConfig);
        if (kind == "relay" && !Supports(*found, Operation::SetRelayChannel))
            return Status(ErrorCode::EInvalidConfig);
        if (!found->software_only && (x.model == "pmp4010" || x.model == "p65max_s")) {
            const auto runtime = ValidatePhysicalLiftConfig(cfg, x);
            if (!runtime.ok()) return runtime;
        }
        bool software_bus = false;
        for (const auto& bus : cfg.mock_buses) if (bus.logical == x.bus) software_bus = true;
        if (software_bus != found->software_only || (!software_bus && !factory)) return Status(ErrorCode::EInvalidConfig);
    }
    h.config = cfg; h.boot = boot; h.now = MonotonicUs(); h.stats = {}; h.nondelegated_opens = 0; h.module_opens = {};
    h.records = {}; h.owners.reserve(cfg.instances.size()); h.instances.reserve(cfg.instances.size());
    auto fail = [&](ErrorCode error) { h.Release(); return Status(error); };
    for (const auto& x : h.config.instances) {
        // 待接驱动不进 owner、不建实例：能力表由运行期按 pending 声明另行发布，
        // 这里连快照都没有，退出后自然不会被任何停车/看门狗路径看到。
        if (x.pending) continue;
        auto owner = std::find_if(h.owners.begin(), h.owners.end(), [&](const auto& o) {return o.endpoint.logical == x.bus;});
        if (owner == h.owners.end()) {
            Impl::Owner o;
            bool is_can = false;
            for (const auto* group : {&h.config.rs485, &h.config.rs485_usb, &h.config.can, &h.config.usb_can, &h.config.mock_buses})
                for (const auto& ep : *group) if (ep.logical == x.bus) {
                    o.endpoint = ep; o.software = group == &h.config.mock_buses;
                    is_can = group == &h.config.can || group == &h.config.usb_can;
                }
            if (!o.software) {
                // 辅助硬件（刮条/吊点/陀螺仪）必须走各自的委托端点，否则拿不到绑定。
                const auto set_delegated = [&](IDevice* transport) {
                    auto* extension = dynamic_cast<lift::IDelegatedLiftEndpoint*>(transport);
                    if (extension && extension->Ownership() == lift::ReceiveOwnership::Delegated)
                        o.delegated = extension;
                    return o.delegated || (x.model != "ts5009_36b" && x.model != "im57ec20" &&
                                           x.model != "wtgahrs02a");
                };
                if (is_can) {
                    auto created = factory->CreateCan(o.endpoint); if (!created.ok()) return fail(created.code());
                    o.can = std::move(created.value()); if (!o.can) return fail(ErrorCode::EInternal);
                    if (!set_delegated(o.can.get())) return fail(ErrorCode::EInvalidConfig);
                    auto status = o.can->Open(); if (!status.ok()) return fail(status.code());
                } else {
                    auto created = factory->CreateSerial(o.endpoint); if (!created.ok()) return fail(created.code());
                    o.serial = std::move(created.value()); if (!o.serial) return fail(ErrorCode::EInternal);
                    if (!set_delegated(o.serial.get())) return fail(ErrorCode::EInvalidConfig);
                    auto status = o.serial->Open(); if (!status.ok()) return fail(status.code());
                }
                if (!o.delegated) ++h.nondelegated_opens;
            }
            h.owners.push_back(std::move(o)); owner = h.owners.end() - 1; ++h.stats.endpoint_owner_count;
        }
        DriverModelRegistration model{};
        for (std::size_t i = 0; i < registry.count; ++i) if (x.model == registry.entries[i].factory.model) model = registry.entries[i];
        DriverInstanceConfig request{x.instance_id,x.runtime_id.c_str(),x.model.c_str(),x.bus.c_str(),x.address};
        DriverFactoryContext context{&x,boot,owner->can.get(),owner->serial.get(),&h.now};
        std::shared_ptr<lift::Binding> binding;
        if (owner->delegated) {
            auto borrowed = owner->delegated->BorrowBinding(x.instance_id);
            if (!borrowed.ok() || !borrowed.value() || borrowed.value()->Instance() != x.instance_id)
                return fail(ErrorCode::EInvalidConfig);
            binding = std::move(borrowed.value());
            const auto generation = binding->Generation();
            if (!generation.module || !generation.helper ||
                !std::equal(generation.boot.begin(),generation.boot.end(),std::begin(boot.bytes)) ||
                !h.BindOwner(*owner,generation)) return fail(ErrorCode::EInvalidConfig);
        }
        auto created = model.factory.create(request,context);
        if (!created.ok()) return fail(created.code());
        if (!created.value()) return fail(ErrorCode::EInternal);
        h.instances.push_back({&x,model,created.value(),false,{},{}});
        auto& instance = h.instances.back();
        instance.binding = std::move(binding);
        instance.read_only = IsReadOnlyAuxiliary(x);
        instance.detail_source = dynamic_cast<lift::ICommandDetailSource*>(instance.driver);
        instance.has_stop_predicate = StopPredicateFieldsForOperations(model.operations, model.operation_count) != 0;
        if (!instance.read_only && !instance.has_stop_predicate)
            h.emergency_clear_blockers.push_back(x.runtime_id + ":no_stop_predicate");
        if (!owner->delegated && model.can_filters) h.instances.back().filters = model.can_filters(*created.value());
        // 只读实例不发布任何操作集，能力表照实说明它只能看不能动。
        h.capabilities.push_back({x.instance_id,x.runtime_id,x.inventory_id,x.model,model.kind,
            model.software_only ? "mock" : "hardware",{},
            x.limits,x.completion_basis,true,!instance.read_only && x.stop_policy_approved,{},{},0,{},{},
            instance.read_only});
        if (model.operation_count && !instance.read_only)
            h.capabilities.back().operations.assign(model.operations, model.operations + model.operation_count);
        auto& capability = h.capabilities.back();
        capability.operations.erase(std::remove_if(capability.operations.begin(),capability.operations.end(),
            [&](Operation op) { return (op == Operation::SetLiftPositionMm && !x.lift_options.mm.present) ||
                                     (op == Operation::SetLiftPositionDeg && !x.lift_options.deg.present); }),capability.operations.end());
        if (Supports(model, Operation::SetRelayChannel)) {
            capability.channels = x.relay_options.channels;
            capability.deprecated_brush_channel = x.relay_options.brush_channel;
        }
        if (!instance.read_only && Supports(model, Operation::SetLiftPositionMm) && x.lift_options.mm.present) {
            capability.position_units.push_back("mm");
            capability.lift_mm = x.lift_options.mm;
        }
        if (!instance.read_only && Supports(model, Operation::SetLiftPositionDeg) && x.lift_options.deg.present) {
            capability.position_units.push_back("deg");
            capability.lift_deg = x.lift_options.deg;
        }
        // 吊点的可用行程要扣掉两侧停止预留，避免下发到物理端限就来不及停。
        if (x.suspension_options.motion_enabled) {
            const auto& p = x.suspension_options;
            capability.suspension_lower = static_cast<std::int32_t>(
                static_cast<std::int64_t>(p.lower_position_raw) + p.stop_max_travel_raw);
            capability.suspension_upper = static_cast<std::int32_t>(
                static_cast<std::int64_t>(p.upper_position_raw) - p.stop_max_travel_raw);
        }
    }
    for (auto& owner : h.owners) if (owner.can && !owner.delegated) {
        std::vector<CanFilter> filters;
        bool receive_all = false;
        for (auto& x : h.instances) {
            if (x.config->bus != owner.endpoint.logical || !x.registration.receive_can) continue;
            if (x.filters.empty()) { receive_all = true; break; }
            const auto& part = x.filters; filters.insert(filters.end(),part.begin(),part.end());
        }
        // A single wildcard listener makes the HAL union universal. Explicit
        // {0,0} installs one SocketCAN CAN_RAW_FILTER; zero kernel filters
        // would disable receiving, whereas Mock's empty vector means all.
        if (receive_all) filters = {{0, 0}};
        auto status = owner.can->SetFilters(filters); if (!status.ok()) return fail(status.code());
    }
    h.Refresh(); h.running = h.accepting = true; return Status::Ok();
}
Result<CommandTicket> DriverHost::Submit(const DriverCommand& command) {
    auto& h = *impl_; ++h.stats.submit_calls;
    if (!h.accepting) return Result<CommandTicket>::Err(ErrorCode::EDeviceOffline);
    auto* x = h.Find(command.instance_id); if (!x) return Result<CommandTicket>::Err(ErrorCode::ENotFound);
    auto status = ValidateCommand(command,x->config->limits,std::max(h.now,MonotonicUs()));
    if (!status.ok()) return Result<CommandTicket>::Err(status.code());
    const auto capability = std::find_if(h.capabilities.begin(),h.capabilities.end(),
        [&](const DriverCapability& cap) { return cap.instance_id == command.instance_id; });
    if (capability == h.capabilities.end() ||
        std::find(capability->operations.begin(),capability->operations.end(),command.operation) == capability->operations.end())
        return Result<CommandTicket>::Err(ErrorCode::ECommandRejected);
    if (command.operation == Operation::SetRelayChannel &&
        std::find(x->config->relay_options.channels.begin(), x->config->relay_options.channels.end(),
                  command.payload.channel) == x->config->relay_options.channels.end())
        return Result<CommandTicket>::Err(ErrorCode::ECommandRejected);
    if (command.operation == Operation::SetLiftPositionMm || command.operation == Operation::SetLiftPositionDeg) {
        const auto& range = command.operation == Operation::SetLiftPositionMm
                                ? x->config->lift_options.mm : x->config->lift_options.deg;
        if (!range.present || command.payload.value < range.range_min || command.payload.value > range.range_max)
            return Result<CommandTicket>::Err(ErrorCode::ECommandRejected);
    }
    // 吊点目标必须落在扣掉停止预留后的可用行程内，越界直接拒，不做截断。
    if (command.operation == Operation::SetSuspensionPosition) {
        const auto target = SuspensionPositionSteps(command.payload);
        if (target < capability->suspension_lower || target > capability->suspension_upper)
            return Result<CommandTicket>::Err(ErrorCode::ECommandRejected);
    }
    // StopLift/StopSuspension share the dedicated stop mailbox; they never wait in the ordinary queue.
    if (command.operation == Operation::StopLift || command.operation == Operation::StopSuspension)
        return RequestCommandStop(command.instance_id, command.deadline_mono_us);
    // Clearing a servo alarm is never authority to recover a stopped instance.
    // 命令停机按可恢复标记解锁，驱动侧仍核对整组零位。
    const bool recover_watchdog = command.operation != Operation::ClearServoFault && x->stop_latched &&
                                  (x->stop_reason == StopReason::Watchdog || x->command_stop_recoverable) &&
                                  (x->watchdog_stop_confirmed || x->command_stop_recoverable) && !x->stop.used;
    if (x->stop_latched && !recover_watchdog) return Result<CommandTicket>::Err(ErrorCode::ECommandRejected);
    if (h.Queued() >= h.config.driver_queue_capacity) return Result<CommandTicket>::Err(ErrorCode::EDeviceBusy);
    // 恢复停机由框架显式发起，驱动侧锁存也在这一刻放开：不是"任意一条命令"去冲锁存。
    // 驱动侧复位要求整组真的停在零位，失败时必须原样保留上层锁存并把原因带回去：
    // 上层已经解锁、底层还在锁停，现场就是"界面正常运行、风机却怎么都叫不动"。
    if (recover_watchdog) {
        Status released{};
        if (!ReleaseDriverLatch(*x->driver, released))
            return Result<CommandTicket>::Err(released.code());
        x->stop_latched = false;
    }
    for (std::size_t i = 0; i < h.config.driver_max_pending; ++i) if (!h.records[i].used) {
        auto ticket = h.NewTicket(); if (!ticket) return Result<CommandTicket>::Err(ErrorCode::EInternal);
        auto& r = h.records[i]; r = {}; r.used = true; r.ticket = ticket; r.instance_id = command.instance_id;
        r.deadline = command.deadline_mono_us; r.command = command; ++h.stats.accepted;
        return Result<CommandTicket>::Ok(ticket);
    }
    return Result<CommandTicket>::Err(ErrorCode::EDeviceBusy);
}
Result<CommandTicket> DriverHost::RequestStop(const StopRequest& request) {
    auto& h = *impl_; ++h.stats.stop_requests;
    if (!h.accepting) return Result<CommandTicket>::Err(ErrorCode::EDeviceOffline);
    auto valid = ValidateStopRequest(request); if (!valid.ok()) return Result<CommandTicket>::Err(valid.code());
    auto* x = h.Find(request.instance_id); if (!x) return Result<CommandTicket>::Err(ErrorCode::ENotFound);
    if (x->read_only || !x->config->stop_policy_approved)
        return Result<CommandTicket>::Err(ErrorCode::ECommandRejected);
    // Escalation to ESTOP/shutdown must defeat a pending watchdog recovery.
    const bool was_command_stop=x->command_stop_recoverable;
    x->command_stop_recoverable = false;
    if (request.reason == StopReason::Emergency || request.reason == StopReason::Shutdown || !x->stop_latched || was_command_stop)
        x->stop_reason = request.reason;
    if (x->stop.used) return Result<CommandTicket>::Ok(x->stop.ticket);
    x->watchdog_stop_confirmed = false;
    const auto ticket = h.NewTicket(); if (!ticket) return Result<CommandTicket>::Err(ErrorCode::EInternal);
    x->stop_latched = true; x->stop = {}; x->stop.used = true; x->stop.ticket = ticket;
    x->stop.instance_id = request.instance_id; x->stop.deadline = request.deadline_mono_us;
    auto local = x->driver->RequestStop(request); // 先停止挂点，不等取消结果交付。
    if (!local.ok()) { x->stop = {}; return Result<CommandTicket>::Err(local.code()); }
    x->stop.local_ticket = local.value(); h.Drain(*x);
    for (auto& r : h.records) if (r.used && !r.issued && !r.terminal && r.instance_id == request.instance_id) {
        Finish(r,h.boot,Phase::Failed,ErrorCode::ECommandRejected,h.now); ++h.stats.cancelled;
    }
    ++h.stats.accepted; return Result<CommandTicket>::Ok(ticket);
}
Result<CommandTicket> DriverHost::RequestCommandStop(InstanceId instance, std::uint64_t deadline) {
    auto* target=impl_->Find(instance);
    if(!target)return Result<CommandTicket>::Err(ErrorCode::ENotFound);
    const bool hard_latch=target->stop_latched && target->stop_reason!=StopReason::Watchdog &&
                          !target->command_stop_recoverable;
    auto result=RequestStop({instance,StopReason::Emergency,deadline});
    if(result.ok() && !hard_latch)target->command_stop_recoverable=true;
    return result;
}
bool DriverHost::EmergencyClearReady(std::uint64_t now) const {
    const auto& h = *impl_;
    if (!h.accepting || h.instances.empty()) return false;
    for (const auto& record : h.records)
        if (record.used && !record.terminal) return false;
    // 只读实例（陀螺仪、未开运动的吊点）没有可停的东西，不能挡住急停解除；但至少要有一个执行器。
    bool has_actuator = false;
    for (const auto& x : h.instances) {
        if (x.read_only) continue;
        has_actuator = true;
        if (!x.stop_latched || x.stop.used || !x.watchdog_stop_confirmed ||
            !x.config->stop_policy_approved) return false;
        DriverSnapshot sample{};
        if (!x.driver->ReadSnapshot(x.config->instance_id, sample).ok()) return false;
        const auto fields = StopPredicateFieldsForOperations(x.registration.operations, x.registration.operation_count);
        if (!x.has_stop_predicate || !IsStoppedSnapshot(sample, now, fields)) return false;
    }
    return has_actuator;
}
const std::vector<std::string>& DriverHost::EmergencyClearBlockers() const {
    return impl_->emergency_clear_blockers;
}
Status DriverHost::ClearEmergencyLatch(std::uint64_t now, std::uint64_t deadline) {
    if (!EmergencyClearReady(now) || MonotonicUs() >= deadline) return Status(ErrorCode::ECommandRejected);
    // 先把每一路的驱动侧复位都走通，再统一清上层锁存：半途失败时不能一边报"急停已解除"、
    // 一边让某个模块仍然拒绝一切命令。
    for (auto& x : impl_->instances) {
        Status released{};
        if (!ReleaseDriverLatch(*x.driver, released)) return released;
    }
    // All earlier records are terminal, and no target/setpoint is submitted here.
    for (auto& x : impl_->instances) {
        x.stop_latched = false;
        x.command_stop_recoverable = false;
        x.watchdog_stop_confirmed = false;
    }
    return Status::Ok();
}
void DriverHost::Tick(std::uint64_t now) noexcept {
    auto& h = *impl_; if (!h.running || now < h.now) return; h.now = std::max(now,MonotonicUs());
    now = h.now; h.Refresh();
    for (auto& x : h.instances) {
        h.Drain(x);
        if (x.stop.used && !x.stop.terminal && now >= x.stop.deadline) Finish(x.stop,h.boot,Phase::Unknown,ErrorCode::ECommandTimeout,now);
    }
    for (auto& r : h.records) if (r.used && !r.terminal && now >= r.deadline)
        Finish(r,h.boot,r.issued ? Phase::Unknown : Phase::Failed,ErrorCode::ECommandTimeout,now);
    // 只有owner读取CAN，之后统一广播至型号过滤器回调；型号不得再Receive抢帧。
    for (auto& owner : h.owners) if (owner.can && !owner.delegated) for (unsigned budget = 0; budget < 64; ++budget) {
        auto frame = owner.can->Receive(0); if (!frame.ok()) break; ++h.stats.can_received;
        for (auto& x : h.instances) if (x.config->bus == owner.endpoint.logical && x.registration.receive_can) {
            bool matches = x.filters.empty();
            for (const auto& filter : x.filters) if ((frame.value().id & filter.mask) == (filter.id & filter.mask)) matches = true;
            if (matches) x.registration.receive_can(*x.driver,frame.value());
        }
    }
    if (!h.accepting) return;
    // 可选推进仍在唯一 owner 上串行执行；锁存不阻止停止进展，也不恢复普通授权。
    for (auto& x : h.instances) x.driver->Tick(now);
    Record* next = nullptr;
    for (auto& r : h.records) if (r.used && !r.issued && !r.terminal && (!next || r.ticket < next->ticket)) next = &r;
    if (next) {
        // Recheck the RT authorization lease immediately at dispatch; a stale
        // boundary Tick timestamp must never revive an expired permission.
        h.now = std::max(h.now,MonotonicUs());
        if (next->deadline <= h.now) {
            Finish(*next,h.boot,Phase::Failed,ErrorCode::ECommandTimeout,h.now);
            return;
        }
        auto* x = h.Find(next->instance_id);
        if (x->stop_latched) { Finish(*next,h.boot,Phase::Failed,ErrorCode::ECommandRejected,now); return; }
        auto result = x->driver->Submit(next->command); ++h.stats.dispatched;
        if (!result.ok()) Finish(*next,h.boot,Phase::Failed,result.code(),now);
        else { next->local_ticket = result.value(); next->issued = true; h.Drain(*x); }
    }
}
Status DriverHost::ReadSnapshot(InstanceId id, DriverSnapshot& out) const {
    auto* x = impl_->Find(id); if (!x) return Status(ErrorCode::ENotFound);
    return x->driver->ReadSnapshot(id,out);
}
Result<ResultEvent> DriverHost::PollResult() {
    auto out = PollResultWithDetail();
    return out.ok() ? Result<ResultEvent>::Ok(out.value().event) : Result<ResultEvent>::Err(out.code());
}
Result<HostResult> DriverHost::PollResultWithDetail() {
    auto& h = *impl_;
    for (auto& x : h.instances) { auto r = h.ReadRecord(x.stop); if (r.ok()) return r; }
    for (auto& r : h.records) { auto event = h.ReadRecord(r); if (event.ok()) return event; }
    return Result<HostResult>::Err(ErrorCode::ENotFound);
}
Status DriverHost::Close() {
    auto& h = *impl_; h.accepting = false; bool pending = false;
    for (auto& r : h.records) if (r.used) {
        if (!r.terminal) Finish(r,h.boot,r.issued ? Phase::Unknown : Phase::Failed,ErrorCode::EDeviceOffline,h.now);
        pending = true;
    }
    for (auto& x : h.instances) if (x.stop.used) {
        if (!x.stop.terminal) Finish(x.stop,h.boot,Phase::Unknown,ErrorCode::EDeviceOffline,h.now);
        pending = true;
    }
    if (pending) return Status(ErrorCode::EDeviceBusy);
    h.Release(); return Status::Ok();
}
const std::vector<DriverCapability>& DriverHost::Capabilities() const { impl_->Refresh(); return impl_->capabilities; }
HostStats DriverHost::Stats() const { impl_->Refresh(); return impl_->stats; }
Result<InstanceId> DriverHost::FindInstance(const std::string& name) const {
    for (const auto& x : impl_->instances) if (x.config->runtime_id == name) return Result<InstanceId>::Ok(x.config->instance_id);
    return Result<InstanceId>::Err(ErrorCode::ENotFound);
}

struct SoftwareDriver::Impl {
    DriverInstance config;
    BootId boot;
    const std::uint64_t* clock;
    std::vector<Operation> operations;
    DriverSnapshot snapshot{};
    // Simulator state is independent of the most recent command's target.
    // Only FeedbackReached publishes it; this never represents hardware feedback.
    DriverValues simulated_measured{};
    std::uint32_t simulated_measured_fields = 0;
    float position_target_mm = 0.0F, position_target_deg = 0.0F;
    std::array<ResultEvent,3> events{}, stop_events{};
    std::size_t count = 0, read = 0, stop_count = 0, stop_read = 0;
    CommandTicket next = 1, pending_stop = 0;
    std::uint64_t last_sample_clock = 0;
    std::uint32_t SimulatedFields() const {
        const auto has = [&](Operation op) { return std::find(operations.begin(),operations.end(),op)!=operations.end(); };
        // Preserve the legacy family priority; only explicit thruster enable
        // and raw capabilities add fields alongside the selected family.
        const auto extra_fields =
            (has(Operation::SetThrusterEnabled) ? FieldMask(ValueField::Enabled) : 0U) |
            (has(Operation::SetThrusterRawThrottle) ? FieldMask(ValueField::RawThrottle) : 0U);
        if(has(Operation::Climb)) return FieldMask(ValueField::SpeedMps) | extra_fields;
        if(has(Operation::SetThrusterPercent)||has(Operation::SetSuctionOutput)||has(Operation::SetAirKnifeOutput)) return FieldMask(ValueField::Percent) | extra_fields;
        if(has(Operation::SetLiftPositionMm)) return FieldMask(ValueField::PositionMm) | extra_fields;
        if(has(Operation::SetLiftPositionDeg)) return FieldMask(ValueField::PositionDeg) | extra_fields;
        if(has(Operation::SetRelayChannel)||has(Operation::SetSuctionEnabled)||has(Operation::SetAirKnifeEnabled)) return FieldMask(ValueField::Enabled) | extra_fields;
        return extra_fields;
    }
    std::uint64_t Now() const { return clock ? *clock : MonotonicUs(); }
    CommandTicket Apply(bool stop, const DriverCommand* command) {
        if (next == std::numeric_limits<CommandTicket>::max()) return 0;
        const auto ticket = next++; const auto now = Now();
        auto& output = stop ? stop_events : events;
        auto& write = stop ? stop_count : count; auto& consumed = stop ? stop_read : read;
        write = consumed = 0;
        output[write++] = {ticket,config.instance_id,boot,Phase::Accepted,CompletionBasis::Unconfirmed,ErrorCode::Ok,false,0,now};
        output[write++] = {ticket,config.instance_id,boot,Phase::Sent,CompletionBasis::Unconfirmed,ErrorCode::Ok,false,0,now};
        last_sample_clock = now;
        ++snapshot.sample_seq; snapshot.timestamp_source = TimestampSource::HostReceive; snapshot.sample_mono_us = snapshot.received_mono_us = now;
        snapshot.validity = Validity::Valid; snapshot.target_fields = snapshot.measured_fields = 0;
        snapshot.target = {}; snapshot.measured = {};
        if (stop) {
            snapshot.target_fields = SimulatedFields();
            // Hold each selected position independently of later output commands.
            // Position values never constitute stopped evidence.
            if (snapshot.target_fields & FieldMask(ValueField::PositionMm)) snapshot.target.position_mm = position_target_mm;
            if (snapshot.target_fields & FieldMask(ValueField::PositionDeg)) snapshot.target.position_deg = position_target_deg;
        } else if (command->operation == Operation::Climb) {
            snapshot.target_fields = FieldMask(ValueField::SpeedMps);
            snapshot.target.speed_mps = command->payload.value * (command->payload.direction == Direction::Down ? -1 : 1);
        } else if (command->operation == Operation::SetLiftPositionMm) {
            snapshot.target_fields = FieldMask(ValueField::PositionMm);
            snapshot.target.position_mm = command->payload.value;
            position_target_mm = snapshot.target.position_mm;
        } else if (command->operation == Operation::SetLiftPositionDeg) {
            snapshot.target_fields = FieldMask(ValueField::PositionDeg);
            snapshot.target.position_deg = command->payload.value;
            position_target_deg = snapshot.target.position_deg;
        } else if (command->operation == Operation::SetRelayChannel) {
            snapshot.target_fields = FieldMask(ValueField::Enabled);
            snapshot.target.enabled = command->payload.enabled;
        } else if (command->operation == Operation::StopClimb) snapshot.target_fields = FieldMask(ValueField::SpeedMps);
        else if (command->operation == Operation::SetThrusterPercent ||
                 command->operation == Operation::SetSuctionOutput || command->operation == Operation::SetAirKnifeOutput) {
            snapshot.target_fields = FieldMask(ValueField::Percent); snapshot.target.percent = command->payload.value;
        } else if (command->operation == Operation::SetThrusterRawThrottle) {
            snapshot.target_fields = FieldMask(ValueField::RawThrottle);
            snapshot.target.raw_throttle = command->payload.raw_throttle;
        } else if (command->operation == Operation::SetThrusterEnabled ||
                   command->operation == Operation::SetSuctionEnabled || command->operation == Operation::SetAirKnifeEnabled) {
            snapshot.target_fields = FieldMask(ValueField::Enabled); snapshot.target.enabled = command->payload.enabled;
        }
        if (config.completion_basis == CompletionBasis::FeedbackReached) {
            if (stop) {
                // Approved simulator stop clears every supported output at once;
                // selected position fields retain their last commanded targets.
                simulated_measured = snapshot.target;
                simulated_measured_fields = snapshot.target_fields;
            } else {
                // Observe only fields changed by this command. A percent update
                // cannot erase enabled, nor can disabling erase the last percent.
                const auto fields = snapshot.target_fields;
                if (fields & FieldMask(ValueField::RawThrottle))
                    simulated_measured.raw_throttle = snapshot.target.raw_throttle;
                if (fields & FieldMask(ValueField::Percent))
                    simulated_measured.percent = snapshot.target.percent;
                if (fields & FieldMask(ValueField::SpeedMps))
                    simulated_measured.speed_mps = snapshot.target.speed_mps;
                if (fields & FieldMask(ValueField::PositionMm))
                    simulated_measured.position_mm = snapshot.target.position_mm;
                if (fields & FieldMask(ValueField::PositionDeg))
                    simulated_measured.position_deg = snapshot.target.position_deg;
                if (fields & FieldMask(ValueField::Enabled))
                    simulated_measured.enabled = snapshot.target.enabled;
                simulated_measured_fields |= fields;
            }
            snapshot.measured = simulated_measured;
            snapshot.measured_fields = simulated_measured_fields;
        }
        if (config.completion_basis != CompletionBasis::Unconfirmed)
            output[write++] = {ticket,config.instance_id,boot,Phase::Confirmed,config.completion_basis,ErrorCode::Ok,false,0,now};
        return ticket;
    }
};
SoftwareDriver::SoftwareDriver(const DriverFactoryContext& context, const Operation* operations, std::size_t count)
    : impl_(std::make_unique<Impl>()) {
    auto& s = *impl_; s.config = *context.config; s.boot = context.boot_id; s.clock = context.now_mono_us;
    s.operations.assign(operations,operations+count); s.snapshot.instance_id = s.config.instance_id;
    s.snapshot.boot_id = s.boot; s.snapshot.max_age_ms = s.config.max_age_ms; s.snapshot.validity = Validity::Missing;
    if (s.config.completion_basis == CompletionBasis::FeedbackReached)
        s.simulated_measured_fields = s.SimulatedFields();
    s.last_sample_clock = s.Now();
}
SoftwareDriver::~SoftwareDriver() = default;
Result<CommandTicket> SoftwareDriver::Submit(const DriverCommand& command) {
    auto& s = *impl_;
    if (command.instance_id != s.config.instance_id) return Result<CommandTicket>::Err(ErrorCode::ENotFound);
    auto valid = ValidateCommand(command,s.config.limits,s.Now()); if (!valid.ok()) return Result<CommandTicket>::Err(valid.code());
    if (std::find(s.operations.begin(),s.operations.end(),command.operation) == s.operations.end()) return Result<CommandTicket>::Err(ErrorCode::ECommandRejected);
    if (command.operation == Operation::StopLift)
        return RequestStop({command.instance_id,StopReason::Emergency,command.deadline_mono_us});
    if (s.read != s.count) return Result<CommandTicket>::Err(ErrorCode::ECommandRejected);
    auto ticket = s.Apply(false,&command); if (!ticket) return Result<CommandTicket>::Err(ErrorCode::EInternal);
    return Result<CommandTicket>::Ok(ticket);
}
Result<CommandTicket> SoftwareDriver::RequestStop(const StopRequest& request) {
    auto& s = *impl_; auto valid = ValidateStopRequest(request); if (!valid.ok()) return Result<CommandTicket>::Err(valid.code());
    if (request.instance_id != s.config.instance_id) return Result<CommandTicket>::Err(ErrorCode::ENotFound);
    if (!s.config.stop_policy_approved) return Result<CommandTicket>::Err(ErrorCode::ECommandRejected);
    if (s.pending_stop) return Result<CommandTicket>::Ok(s.pending_stop);
    auto ticket = s.Apply(true,nullptr); if (!ticket) return Result<CommandTicket>::Err(ErrorCode::EInternal);
    s.pending_stop = ticket; return Result<CommandTicket>::Ok(ticket);
}
Status SoftwareDriver::ReadSnapshot(InstanceId id, DriverSnapshot& out) const {
    if (id != impl_->config.instance_id) return Status(ErrorCode::ENotFound);
    auto& s = *impl_;
    // Software-only feedback is an independent simulator sample, not a motion
    // command receipt. The first host clock advance observes its known zero
    // state, so freshness admission cannot deadlock the first mock command.
    // WriteAck/Unconfirmed still never invent measured hardware feedback.
    if (s.config.completion_basis == CompletionBasis::FeedbackReached &&
        s.Now() > s.last_sample_clock) {
        ++s.snapshot.sample_seq;
        s.snapshot.timestamp_source = TimestampSource::HostReceive;
        s.last_sample_clock = s.Now();
        s.snapshot.sample_mono_us = s.snapshot.received_mono_us = s.last_sample_clock;
        s.snapshot.validity = Validity::Valid;
        s.snapshot.measured = s.simulated_measured;
        s.snapshot.measured_fields = s.simulated_measured_fields;
    }
    out = s.snapshot;
    if (out.validity == Validity::Valid && !IsSnapshotFresh(out,s.Now())) out.validity = Validity::Stale;
    return Status::Ok();
}
Result<ResultEvent> SoftwareDriver::PollResult() {
    auto& s = *impl_;
    ResultEvent event{};
    if (s.stop_read != s.stop_count) event = s.stop_events[s.stop_read++];
    else if (s.read != s.count) event = s.events[s.read++];
    else return Result<ResultEvent>::Err(ErrorCode::ENotFound);
    if (event.phase == Phase::Confirmed && event.ticket == s.pending_stop) s.pending_stop = 0;
    return Result<ResultEvent>::Ok(event);
}
}  // namespace km3::driver
