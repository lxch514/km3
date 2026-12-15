#include "lift_p3g_test_protocol.hpp"
#include "lift_test_plant.hpp"
#include "helper_backend.hpp"
#include <cstring>
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/stat.h>
using namespace km3;
using namespace km3::lift;
namespace pt = km3::lift::pipeline_test;
using namespace km3::lift::test_plant;
extern "C" ssize_t __real_recv(int, void*, size_t, int);
extern "C" ssize_t __real_send(int, const void*, size_t, int);
extern "C" ssize_t __wrap_recv(int fd, void* data, size_t size, int flags) {
    const auto result = __real_recv(fd, data, size, flags); const int saved = errno;
    if (shared && (fd == 198 || fd == 199) && size == sizeof(Packet) && result == ssize_t(sizeof(Packet))) {
        current = *static_cast<Packet*>(data); Record(pt::Kind::Request, 99, nullptr, result, saved);
    }
    errno = saved; return result;
}
extern "C" ssize_t __wrap_send(int fd, const void* data, size_t size, int flags) {
    const auto result = __real_send(fd, data, size, flags); const int saved = errno;
    if (shared && (fd == 198 || fd == 199) && size == sizeof(Packet)) {
        current = *static_cast<const Packet*>(data); Record(pt::Kind::Reply, 99, nullptr, result, saved);
    }
    errno = saved; return result;
}
namespace {
p3g::Shared* outer_sdk = nullptr;
LysSdk base_sdk;
p3g::P65Shared* p65_shared = nullptr;
// Active only on the actual RunHelper dispatch thread and during its lifetime.
pid_t p65_dispatch_tid = 0;
struct P65Joint {
    bool fc = false, hold = false, first_target = false;
    std::uint8_t anchor[2]{};
    CanFrame previous{};
};
P65Joint p65_joints[4]{};
bool p65_silent = false, p65_selected = false, p65_old_sent = false;
bool p65_late_pending = false, p65_failed = false;
std::uint64_t p65_controls = 0, p65_tx_at = 0, p65_due = 0;
unsigned p65_mid = 0;
CanFrame p65_tx{}, p65_late{}, p65_old{};
void P65Log(p3g::P65Event e, p3g::P65EventKind kind) {
    if (!p65_shared) return;
    e.at = MonotonicUs(); e.pid = ::getpid(); e.tid = ::syscall(SYS_gettid);
    e.kind = kind; e.module_index = p65_shared->config.module_index;
    e.physical = 0; e.slot = 1;
    // Control consumption/queued-input records are not SDK calls or IPC packets.
    // In particular, do not correlate them with the stale last request packet.
    if (kind != p3g::P65EventKind::ControlAck &&
        !(kind == p3g::P65EventKind::Generated && e.sequence)) e.packet = current;
    if (!p65_shared->events.Push(e)) pt::Store(shared->invalid, 1);
}
void P65Physical() {
    if (!p65_shared) return;
    const auto applied = ExportP65PhysicalState();
    for (unsigned i = 0; i < 4; ++i) {
        p65_shared->physical.enabled[i] = applied.enabled[i];
        std::copy_n(applied.position[i], 2, p65_shared->physical.position[i]);
    }
    pt::Add(p65_shared->physical_epoch);
}
void P65Pump() {
    if (!p65_shared) return;
    p3g::P65Control c{};
    while (p65_shared->controls.Pop(c)) {
        if (c.version != 1 || c.bytes != sizeof(c) || c.sequence <= p65_controls ||
            unsigned(c.kind) > unsigned(p3g::P65ControlKind::PulsePair)) {
            pt::Store(shared->invalid, 1); continue;
        }
        p65_controls = c.sequence;
        if (c.kind == p3g::P65ControlKind::Silence) p65_silent = true;
        else if (c.kind == p3g::P65ControlKind::Resume) {
            p65_silent = false; p65_selected = false;
            const auto head_before = rx_b.head, tail_before = rx_b.tail;
            // The original plant encoder appends one MID0 per powered joint.
            // Inspect those actual queue entries on this same dispatch thread;
            // no SDK callback, parent reception or copied sample is fabricated.
            QueueP65Pulse(1);
            const auto head_after = rx_b.head;
            unsigned expected = 0, queued_mask = 0;
            for (unsigned j = 0; j < 4; ++j)
                if (p65_shared->config.powered_mask & (1u << j)) ++expected;
            bool valid = head_after - head_before == expected && rx_b.tail == tail_before;
            for (auto n = head_before; n < head_after; ++n) {
                const auto& frame = rx_b.frames[n % rx_b.frames.size()];
                const bool joint = frame.id >= 1 && frame.id <= 4;
                const unsigned bit = joint ? (1u << (frame.id - 1)) : 0;
                valid &= joint && (p65_shared->config.powered_mask & bit) && !(queued_mask & bit) &&
                    frame.fd && !frame.extended && !frame.remote &&
                    frame.dlc == 12 && !frame.data[0] && !frame.data[1] && !(frame.data[9] & 2);
                queued_mask |= bit;
                p3g::P65Event queued{};
                queued.sequence = c.sequence; queued.rx = frame; queued.joint = frame.id;
                // For Generated+sequence only: tx_at/due are actual queue head
                // before/after, occurrence is its untouched tail. call_id=0,
                // sdk_result=0 and empty packet explicitly mean queued, not RX.
                queued.tx_at = head_before; queued.due = head_after; queued.occurrence = tail_before;
                P65Log(queued, p3g::P65EventKind::Generated);
            }
            if (!valid || queued_mask != p65_shared->config.powered_mask) {
                pt::Store(shared->invalid, 1); continue; // Never ACK invalid/overflowed input.
            }
        }
        else {
            // Both bytes come from the original plant encoder. No normal pulse
            // may enter this intentionally bounded two-reply drain.
            CanFrame discarded{}; while (rx_b.Pop(discarded)) {}
            p65_silent = false; QueueP65Pulse(2);
        }
        p3g::P65Event e{}; e.sequence = c.sequence;
        P65Log(e, p3g::P65EventKind::ControlAck);
    }
}
bool P65Select(const CanFrame& f, std::uint64_t call) {
    if (!p65_shared || !f.fd || f.dlc != 64 || f.id || f.extended || f.remote) return false;
    P65Pump();
    const auto& c = p65_shared->config;
    unsigned first_mask = 0;
    for (unsigned j = 1; j <= 4; ++j) {
        if (!(c.powered_mask & (1u << (j - 1)))) continue;
        auto& state = p65_joints[j - 1]; const auto o = 2 + 10 * (j - 1);
        const bool special = std::all_of(f.data.begin() + o, f.data.begin() + o + 9,
                                        [](auto b) { return b == 255; });
        if (special && f.data[o + 9] == 0xfc) state.fc = true;
        else if (state.fc && !special) {
            if (!state.hold) { state.hold = true; state.anchor[0] = f.data[o]; state.anchor[1] = f.data[o + 1]; }
            else if (!state.first_target && (state.anchor[0] != f.data[o] || state.anchor[1] != f.data[o + 1])) {
                first_mask |= 1u << (j - 1); state.first_target = true;
            }
        }
    }
    p3g::P65Event e{}; e.call_id = call; e.tx = f; e.tx_at = MonotonicUs();
    e.mid = unsigned(f.data[0]) | (unsigned(f.data[1]) << 8); e.occurrence = first_mask;
    P65Log(e, p3g::P65EventKind::Tx);
    if (!p65_selected && c.scenario != p3g::P65Scenario::Pass &&
        ((c.scenario == p3g::P65Scenario::AggregateFail && first_mask == c.powered_mask) ||
         (c.scenario != p3g::P65Scenario::AggregateFail && (first_mask & (1u << (c.selected_joint - 1)))))) {
        p65_selected = true; p65_tx = f; p65_tx_at = e.tx_at; p65_mid = e.mid;
        p65_due = p65_tx_at + c.delay_us; p65_old = p65_joints[c.selected_joint - 1].previous;
        e.joint = c.selected_joint; e.old_mid = unsigned(p65_old.data[0]) | (unsigned(p65_old.data[1]) << 8);
        e.due = p65_due;
        P65Log(e, p3g::P65EventKind::Withheld);
        return c.scenario == p3g::P65Scenario::AggregateFail && !p65_failed;
    }
    return false;
}
UINT P65Receive(UINT t, UINT i, UINT ch, PLCAN_CANFD_OBJ out, UINT count, INT wait,
                std::uint64_t call) {
    P65Pump();
    UINT result = base_sdk.receive_fd(t, i, ch, out, count, wait);
    if (!p65_shared || !out || count != 1 || ch || wait) return result;
    const auto& c = p65_shared->config; CanFrame frame{};
    if (result == 1) {
        frame.id = out->id; frame.fd = true; frame.bitrate_switch = true;
        frame.dlc = out->dataLen; frame.extended = out->externFlag; frame.remote = out->remoteFlag;
        if (frame.IsDlcValid()) std::copy_n(out->data, frame.dlc, frame.data.begin());
        p3g::P65Event e{}; e.call_id = call; e.rx = frame; e.tx = p65_tx; e.tx_at = p65_tx_at;
        e.joint = frame.id; e.mid = unsigned(frame.data[0]) | (unsigned(frame.data[1]) << 8);
        P65Log(e, p3g::P65EventKind::Generated);
        const bool selected = p65_selected && (c.scenario == p3g::P65Scenario::AggregateFail || frame.id == c.selected_joint);
        if (p65_silent || (selected && (e.mid == p65_mid || e.mid == 0))) {
            if (selected && e.mid == p65_mid && c.scenario == p3g::P65Scenario::LateTarget && !p65_late_pending) {
                p65_late = frame; p65_late_pending = true; e.due = p65_due;
                P65Log(e, p3g::P65EventKind::Due);
            } else P65Log(e, p3g::P65EventKind::Withheld);
            result = 0;
        }
    }
    if (!p65_silent && p65_selected && c.scenario == p3g::P65Scenario::OldMid && !p65_old_sent &&
        p65_old.id && (p65_old.data[0] || p65_old.data[1])) {
        frame = p65_old; p65_old_sent = true; result = 1;
        p3g::P65Event e{}; e.call_id = call; e.rx = frame; e.tx = p65_tx;
        e.tx_at = p65_tx_at; e.joint = frame.id; e.mid = p65_mid;
        e.old_mid = unsigned(frame.data[0]) | (unsigned(frame.data[1]) << 8);
        P65Log(e, p3g::P65EventKind::OldDelivered);
    } else if (!p65_silent && p65_late_pending && MonotonicUs() >= p65_due) {
        frame = p65_late; p65_late_pending = false; result = 1;
    }
    if (result == 1) {
        std::memset(out, 0, sizeof(*out)); out->id = frame.id; out->dataLen = frame.dlc;
        out->externFlag = frame.extended; out->remoteFlag = frame.remote;
        std::copy_n(frame.data.begin(), frame.dlc, out->data);
        p3g::P65Event e{}; e.call_id = call; e.rx = frame; e.tx = p65_tx; e.tx_at = p65_tx_at;
        e.due = p65_due; e.joint = frame.id; e.mid = unsigned(frame.data[0]) | (unsigned(frame.data[1]) << 8);
        e.sdk_result = 1; P65Log(e, p3g::P65EventKind::Delivered);
        if (frame.id >= 1 && frame.id <= 4 && e.mid && !p65_selected) p65_joints[frame.id - 1].previous = frame;
    }
    return result;
}
std::uint64_t callback_sequence = 0, anchor_ordinal = 0;
bool anchor_transmit_returned = false;
p3g::SdkEvent Begin(p3g::SdkCall call, unsigned type, unsigned index, unsigned physical = 99,
                     unsigned count = 0, int wait = 0, const CanFrame* frame = nullptr) {
    p3g::SdkEvent e{}; e.at = MonotonicUs(); e.pid = ::getpid(); e.tid = ::syscall(SYS_gettid);
    e.call_id = ++callback_sequence; e.call = call; e.phase = p3g::SdkPhase::Enter;
    e.physical = physical; e.slot = physical == 1 ? 0 : physical == 0 ? 1 : 99;
    e.type = type; e.device_index = index; e.count = count; e.wait = wait; e.packet = current;
    if (frame) e.frame = *frame;
    const int saved = errno; p3g::LogSdk(*outer_sdk,e); errno = saved; return e;
}
UINT End(p3g::SdkEvent e, UINT result, int saved) {
    e.at = MonotonicUs(); e.phase = p3g::SdkPhase::Return; e.result = result; e.saved_errno = saved;
    p3g::LogSdk(*outer_sdk,e); errno = saved; return result;
}
void Fault(p3g::SdkEvent e, bool hang) {
    e.at = MonotonicUs(); e.phase = p3g::SdkPhase::FaultHit; e.ordinal = 1;
    p3g::LogSdk(*outer_sdk,e); pt::Store(outer_sdk->fault_enter_us,e.at); pt::Add(outer_sdk->fault_hits);
    if (hang) for (;;) ::pause();
}
template<class Raw> CanFrame RawFrame(const Raw& r, bool fd) {
    CanFrame f{}; f.id=r.id; f.fd=fd; f.bitrate_switch=fd; f.dlc=r.dataLen;
    f.extended=r.externFlag; f.remote=r.remoteFlag;
    if (f.IsDlcValid()) std::copy_n(r.data,f.dlc,f.data.begin());
    return f;
}
bool Anchor(unsigned physical, const CanFrame& f) {
    const auto epoch=pt::Load(outer_sdk->arm_epoch);
    if (!epoch) return false;
    pt::Store(outer_sdk->arm_ack,epoch);
    const auto& spec=outer_sdk->fault;
    if (physical!=spec.physical || f.fd || f.remote || f.extended || f.id!=0x600+spec.node ||
        f.dlc!=8 || f.data[0]!=0x23 || f.data[1]!=(spec.index&255) || f.data[2]!=(spec.index>>8) || f.data[3]!=spec.sub) return false;
    return ++anchor_ordinal==spec.occurrence;
}
void HalTrace(void*, const LysTraceRecord& trace) {
    const int saved=errno; auto e=Begin(p3g::SdkCall::Hal,0,trace.device_index,current.slot==0?1:0);
    e.at=MonotonicUs(); e.phase=p3g::SdkPhase::Trace; e.trace=trace; e.saved_errno=saved;
    p3g::LogSdk(*outer_sdk,e); errno=saved;
}
LysSdk FaultSdk() {
    using C=p3g::SdkCall; base_sdk=Fake(); auto sdk=base_sdk;
    sdk.open=[](UINT t,UINT i)->UINT {
        auto e=Begin(C::Open,t,i);
        if (outer_sdk->fault.kind==p3g::SdkFault::OpenHang && t==41 && i==0) Fault(e,true);
        const auto r=base_sdk.open(t,i); return End(e,r,errno);
    };
    sdk.close=[](UINT t,UINT i)->UINT {auto e=Begin(C::Close,t,i);const auto r=base_sdk.close(t,i);return End(e,r,errno);};
    sdk.board_info=[](UINT t,UINT i,PLCAN_BOARD_INFO out)->UINT {
        auto e=Begin(C::BoardInfo,t,i);const auto r=base_sdk.board_info(t,i,out);const int saved=errno;
        if (r && out) {std::memset(out->serialNumber,0,sizeof(out->serialNumber));std::strcpy(out->serialNumber,outer_sdk->fault.initial_serial);std::strcpy(e.serial,out->serialNumber);}
        return End(e,r,saved);
    };
    sdk.init=[](UINT t,UINT i,UINT ch,PLCAN_INITFD_CONFIG cfg)->UINT {auto e=Begin(C::Init,t,i,ch);const auto r=base_sdk.init(t,i,ch,cfg);return End(e,r,errno);};
    sdk.start=[](UINT t,UINT i,UINT ch)->UINT {auto e=Begin(C::Start,t,i,ch);const auto r=base_sdk.start(t,i,ch);return End(e,r,errno);};
    sdk.stop=[](UINT t,UINT i,UINT ch)->UINT {auto e=Begin(C::Stop,t,i,ch);const auto r=base_sdk.stop(t,i,ch);return End(e,r,errno);};
    sdk.transmit=[](UINT t,UINT i,UINT ch,PLCAN_CAN_OBJ raw,UINT count)->UINT {
        const auto frame=raw&&count?RawFrame(*raw,false):CanFrame{};
        auto e=Begin(C::Transmit,t,i,ch,count,0,&frame);const bool selected=Anchor(ch,frame);
        const auto kind=outer_sdk->fault.kind;
        if (selected && kind==p3g::SdkFault::TxHangAfterAnchor) Fault(e,true);
        if (selected && kind==p3g::SdkFault::DisconnectAfterAnchor) {Fault(e,false);return End(e,0,ENODEV);}
        const auto r=base_sdk.transmit(t,i,ch,raw,count);const int saved=errno;
        End(e,r,saved);
        if (selected && kind==p3g::SdkFault::RxHangAfterAnchor && r==1) anchor_transmit_returned=true;
        errno=saved;return r;
    };
    sdk.transmit_fd=[](UINT t,UINT i,UINT ch,PLCAN_CANFD_OBJ raw,UINT count)->UINT {
        const auto f=raw&&count?RawFrame(*raw,true):CanFrame{};auto e=Begin(C::TransmitFd,t,i,ch,count,0,&f);
        const bool selected = P65Select(f, e.call_id);
        auto r=base_sdk.transmit_fd(t,i,ch,raw,count); const int saved=errno;
        P65Physical();
        if (selected) {
            // One outer SDK call applies the original plant once, then returns
            // zero once. The only SDK Return record below is this actual result.
            p65_failed = true; r = 0;
            p3g::P65Event fault{}; fault.call_id = e.call_id; fault.tx = f;
            fault.tx_at = p65_tx_at; fault.mid = p65_mid; fault.sdk_result = 0;
            fault.occurrence = 1; P65Log(fault, p3g::P65EventKind::FailedAggregate);
        }
        return End(e,r,saved);
    };
    sdk.receive=[](UINT t,UINT i,UINT ch,PLCAN_CAN_OBJ out,UINT count,INT wait)->UINT {
        auto e=Begin(C::Receive,t,i,ch,count,wait);
        if (outer_sdk->fault.kind==p3g::SdkFault::RxHangAfterAnchor && anchor_transmit_returned && ch==1 && count==1 && wait==0) Fault(e,true);
        const auto r=base_sdk.receive(t,i,ch,out,count,wait); const int saved=errno;
        if (r && out && count) e.frame = RawFrame(*out,false);
        return End(e,r,saved);
    };
    sdk.receive_fd=[](UINT t,UINT i,UINT ch,PLCAN_CANFD_OBJ out,UINT count,INT wait)->UINT {
        auto e=Begin(C::ReceiveFd,t,i,ch,count,wait);
        const auto r=P65Receive(t,i,ch,out,count,wait,e.call_id); const int saved=errno;
        if (r && out && count) e.frame = RawFrame(*out,true);
        return End(e,r,saved);
    };
    return sdk;
}
}
extern "C" int __real_poll(pollfd*, nfds_t, int);
extern "C" int __wrap_poll(pollfd* fds, nfds_t nfds, int timeout) {
    // Only the test P65 main dispatch idle wait is subdivided. Bootstrap,
    // raw-trace writer, other threads and all old26/default calls stay exact.
    if (!p65_dispatch_tid || !p65_shared || ::syscall(SYS_gettid) != p65_dispatch_tid ||
        timeout != -1 || nfds != 2 || !fds || fds[0].fd != 198 || fds[1].fd != 199 ||
        fds[0].events != POLLIN || fds[1].events != POLLIN || fds[0].revents || fds[1].revents)
        return __real_poll(fds, nfds, timeout);
    for (;;) {
        const int before = errno;
        P65Pump();
        errno = before;
        const int result = __real_poll(fds, nfds, 1);
        const int saved = errno;
        P65Pump();
        errno = saved;
        // RunHelper exits on zero. Keep timeout retries INSIDE this wrapper;
        // return real readiness/error, including EINTR, with real revents.
        if (result != 0) return result;
    }
}
// Bounded reply scripting lives only in this child. SDK callbacks do not wait:
// the original plant generates/applies each reply before it can be withheld.
namespace {
using namespace p3g;
struct RuleState { FaultRule rule{}; unsigned matches = 0, hits = 0; std::uint64_t epoch = 0; bool started = false; };
struct NodePhase {
    std::uint64_t epoch = 0; unsigned mask = 0, target_writes = 0;
    SdoPhase phase = SdoPhase::Observation;
    bool enable_written = false, enable_complete = false, review_started = false;
    std::uint32_t overlay = 0;
};
struct PendingReply {
    bool active = false, gated = false; unsigned rule = 16;
    std::uint64_t tx_at = 0, due = 0, expires = 0;
    ScriptEvent event{};
};
RuleState rules[16]{};
NodePhase node_phase[4]{};
PendingReply pending_replies[32]{};
unsigned rule_count = 0;
std::uint64_t control_sequence = 0;
CanFrame waiting_request{};
unsigned CalibrationBit(const CanFrame& f) {
    const auto index = unsigned(f.data[1]) | (unsigned(f.data[2]) << 8);
    if (index == 0x608f && (f.data[3] == 1 || f.data[3] == 2)) return 1u << (f.data[3] - 1);
    if (index == 0x6091 && (f.data[3] == 1 || f.data[3] == 2)) return 1u << (f.data[3] + 1);
    if (f.data[3]) return 0;
    switch (index) {
    case 0x6041: return 16; case 0x6064: return 32; case 0x606c: return 64;
    case 0x2006: return 0; case 0x603f: return 256; case 0x1001: return 512;
    default: return 0;
    }
}
void ScriptLog(ScriptEvent e, ScriptEventKind kind) {
    e.at = MonotonicUs(); e.tid = ::syscall(SYS_gettid); e.kind = kind; e.packet = current;
    e.waiting = waiting_request;
    if (e.node >= 1 && e.node <= 4) {
        const auto& n = node_phase[e.node - 1]; e.mask = n.mask;
        e.statusword = FindForNode(e.node, 0x6041)->value;
        e.history = FindForNode(e.node, 0x603f)->value;
        e.error_register = FindForNode(e.node, 0x1001)->value;
        e.controlword = FindForNode(e.node, 0x6040)->value;
        e.position = FindForNode(e.node, 0x6064)->value;
        e.target = FindForNode(e.node, 0x607a)->value;
        const auto& state = StateForNode(e.node); e.staged = state.staged; e.consumed = state.consumed;
    }
    if (!outer_sdk->scripts.Push(e)) pt::Store(shared->invalid, 1);
}
void Delivered(ScriptEvent e) {
    rx_a.Push(e.reply);
    if (e.request.data[0] == 0x40 && e.reply.data[0] != 0x80) {
        auto& n = node_phase[e.node - 1];
        if (e.epoch == n.epoch) {
            unsigned bit = CalibrationBit(e.request);
            if (e.request.data[1] == 0x06 && e.request.data[2] == 0x20 && e.request.data[3] == 0x12) bit = 128;
            n.mask |= bit;
            if (n.mask == 1023 && e.request.data[1] == 0x01 && e.request.data[2] == 0x10) {
                ScriptLog(e, ScriptEventKind::Complete);
                if (n.enable_written && !n.enable_complete) n.enable_complete = true;
            }
        }
    }
    ScriptLog(e, ScriptEventKind::Delivered);
}
void Resolve(PendingReply& pending) {
    auto e = pending.event;
    const auto effect = pending.rule < rule_count ? rules[pending.rule].rule.effect : ReplyEffect::Pass;
    if (effect == ReplyEffect::Drop) { pending.active = false; return; }
    if (effect == ReplyEffect::Late) {
        pending.gated = false; pending.due = pending.tx_at + rules[pending.rule].rule.delay_us;
        e.due = pending.due; pending.event = e; ScriptLog(e, ScriptEventKind::Due); return;
    }
    Delivered(e); pending.active = false;
}
void ScriptPump(bool fresh_upload = false) {
    ScriptControl c{};
    while (outer_sdk->controls.Pop(c)) {
        if (c.version != 1 || c.bytes != sizeof(c) || c.sequence <= control_sequence ||
            unsigned(c.kind) > unsigned(ScriptControlKind::Release)) { pt::Store(shared->invalid, 1); continue; }
        control_sequence = c.sequence;
        ScriptEvent e{}; e.sequence = c.sequence; e.script_id = c.rule.script_id; e.node = c.rule.node;
        if (c.kind == ScriptControlKind::Arm) {
            const auto& r = c.rule;
            if (rule_count == 16 || !r.script_id || r.node < 1 || r.node > 4 || !r.index || r.index > 0xffff || r.sub > 255 ||
                r.update_index > 0xffff || r.update_sub > 255 ||
                !r.occurrence || r.prior_bit4 < -1 || r.prior_bit4 > 1 ||
                unsigned(r.phase) > unsigned(SdoPhase::ExplicitQuickStop) ||
                unsigned(r.effect) > unsigned(ReplyEffect::WarningOverlay) ||
                (r.effect == ReplyEffect::Late && r.delay_us != 75000)) { pt::Store(shared->invalid, 1); continue; }
            bool duplicate = false;
            for (unsigned i = 0; i < rule_count; ++i) duplicate |= rules[i].rule.script_id == r.script_id;
            if (duplicate) { pt::Store(shared->invalid, 1); continue; }
            rules[rule_count++].rule = r; ScriptLog(e, ScriptEventKind::Arm);
        } else {
            for (auto& p : pending_replies) if (p.active && p.gated && p.event.script_id == c.rule.script_id) {
                p.event.sequence = c.sequence; ScriptLog(p.event, ScriptEventKind::Release); Resolve(p);
            }
        }
        ScriptLog(e, ScriptEventKind::Ack);
    }
    const auto now = MonotonicUs();
    for (auto& p : pending_replies) if (p.active) {
        if (p.gated && now >= p.expires) {
            ScriptLog(p.event, ScriptEventKind::Expired); pt::Store(shared->invalid, 1);
            // Expiry fails the fixture and releases a genuine reply for bounded cleanup.
            Delivered(p.event); p.active = false;
        } else if (!p.gated && now >= p.due) {
            // Only ScriptBefore can establish a fresh outstanding upload. A pump
            // during Receive may still remember a request whose normal reply is
            // already queued; appending Late there would put it after that reply.
            if (p.rule < rule_count && rules[p.rule].rule.effect == ReplyEffect::Late &&
                (!fresh_upload || waiting_request.fd || waiting_request.extended || waiting_request.remote ||
                 waiting_request.dlc != 8 || waiting_request.id < 0x601 ||
                 waiting_request.id > 0x604 || waiting_request.id == 0x600 + p.event.node ||
                 waiting_request.data[0] != 0x40)) continue;
            Delivered(p.event); p.active = false;
        }
    }
}
void ScriptReceived(const CanFrame& f) {
    if (waiting_request.id == f.id + 0x80 &&
        std::equal(f.data.begin() + 1, f.data.begin() + 4, waiting_request.data.begin() + 1))
        waiting_request = {};
}
void ScriptBefore(const CanFrame& f) {
    waiting_request = f;
    ScriptPump(true);
    const auto node = f.id - 0x600; auto& n = node_phase[node - 1];
    const auto index = unsigned(f.data[1]) | (unsigned(f.data[2]) << 8);
    if (f.data[0] == 0x40 && index == 0x608f && f.data[3] == 1) {
        ++n.epoch; n.mask = 0;
        if (n.enable_complete && !n.review_started) { n.phase = SdoPhase::ReviewPoll1; n.review_started = true; }
        else if (n.enable_written && !n.enable_complete) n.phase = SdoPhase::EnablePoll;
        else if (n.phase == SdoPhase::ReviewPoll1) n.phase = SdoPhase::Observation;
        ScriptEvent e{}; e.node = node; e.epoch = n.epoch; e.request = f; e.phase = n.phase;
        for (unsigned i = 0; i < rule_count; ++i) {
            auto& r = rules[i];
            if (r.rule.node != node || r.started || r.rule.phase != SdoPhase::PreActionObservation) continue;
            r.started = true; r.epoch = n.epoch; e.script_id = r.rule.script_id;
            if (r.rule.update_index) {
                auto* object = FindForNode(node, static_cast<std::uint16_t>(r.rule.update_index),
                                          static_cast<std::uint8_t>(r.rule.update_sub));
                if (!object) pt::Store(shared->invalid, 1);
                else { object->value = r.rule.update_value; ScriptLog(e, ScriptEventKind::Updated); }
            }
        }
        ScriptLog(e, ScriptEventKind::EpochStart);
    }
    if (index == 0x6041 && f.data[0] == 0x40) {
        // D22 deliberately persistent startup test input, four-node mode only.
        // QuickStop still applies the original bit4/state bank effects first.
        // These are genuine generated upload bytes, never parent status edits.
        const auto initial = outer_sdk->config.nodes[node - 1].statusword;
        if (initial == 0x0008) FindForNode(node, 0x6041)->value = 0x0008;
        else if (initial == 0x00a7) n.overlay |= 0x80;
        if (n.overlay) FindForNode(node, 0x6041)->value |= n.overlay;
    }
    if (f.data[0] != 0x40) {
        const auto previous = FindForNode(node, 0x6040)->value;
        if (index == 0x607a) n.phase = ++n.target_writes == 1 ? SdoPhase::EnableAnchor : SdoPhase::MoveToGoal;
        if (index == 0x6040) {
            const auto value = Word(f) & 0xffff;
            if (value == 2) n.phase = SdoPhase::ExplicitQuickStop;
            else if (value == 31 && !(previous & 16)) n.phase = SdoPhase::MoveToRisingEdge;
            else if (value == 15 && (previous & 16)) n.phase = SdoPhase::FinalFallingEdge;
            else if (value == 15 && !n.enable_written) { n.enable_written = true; n.phase = SdoPhase::EnablePoll; }
        }
    }
}
bool ScriptReply(const CanFrame& f, const CanFrame& reply, std::uint32_t prior) {
    const auto node = f.id - 0x600; auto& n = node_phase[node - 1];
    ScriptEvent e{}; e.node = node; e.epoch = n.epoch; e.phase = n.phase;
    e.request = f; e.reply = reply; e.tx_at = MonotonicUs();
    const auto index = unsigned(f.data[1]) | (unsigned(f.data[2]) << 8);
    unsigned selected = 16, gate_rule = 16;
    for (unsigned i = 0; i < rule_count; ++i) {
        auto& r = rules[i]; const auto& spec = r.rule;
        if (spec.node != node || r.hits) continue;
        const bool pre = spec.phase == SdoPhase::PreActionObservation;
        const bool phase = pre ? r.started && r.epoch == n.epoch : spec.phase == n.phase;
        if (pre && r.epoch == n.epoch && spec.gate_epoch && index == 0x608f && f.data[3] == 1 && f.data[0] == 0x40) gate_rule = i;
        if (!phase || spec.index != index || spec.sub != f.data[3] || spec.upload != (f.data[0] == 0x40) ||
            (Word(f) & spec.value_mask) != spec.value ||
            (spec.prior_bit4 >= 0 && unsigned(spec.prior_bit4) != ((prior >> 4) & 1))) continue;
        if (++r.matches != spec.occurrence) continue;
        ++r.hits; selected = i; e.script_id = spec.script_id; e.phase = spec.phase; e.hits = r.hits;
        ScriptLog(e, ScriptEventKind::Match);
        if (spec.effect == ReplyEffect::WarningOverlay) {
            n.overlay |= 0x80; FindForNode(node, 0x6041)->value |= 0x80;
            FindForNode(node, 0x603f)->value = 0x2312; FindForNode(node, 0x1001)->value = 0x11;
        }
    }
    ScriptLog(e, ScriptEventKind::Generated);
    const bool gate = gate_rule < rule_count || (selected < rule_count && rules[selected].rule.effect == ReplyEffect::Gate);
    const auto effect = selected < rule_count ? rules[selected].rule.effect : ReplyEffect::Pass;
    if (gate || effect == ReplyEffect::Late) {
        for (auto& p : pending_replies) if (!p.active) {
            p = {}; p.active = true; p.gated = gate; p.rule = selected; p.tx_at = e.tx_at;
            if (gate) {
                e.script_id = rules[gate_rule < rule_count ? gate_rule : selected].rule.script_id;
                p.expires = e.tx_at + 20000; e.due = p.expires;
            } else { p.due = e.tx_at + rules[selected].rule.delay_us; e.due = p.due; }
            p.event = e; ScriptLog(e, gate ? ScriptEventKind::GateEntered : ScriptEventKind::Due); return true;
        }
        pt::Store(shared->overflow, 1); return true;
    }
    if (effect != ReplyEffect::Drop) Delivered(e);
    return true;
}
}
int main(int argc, char** argv) {
    if (argc != 4 || std::strcmp(argv[1], "--runtime") || std::strcmp(argv[2], "normal")) return 2;
    const int fd = ::open(argv[3], O_RDWR | O_CLOEXEC);
    struct stat st{};
    if (fd < 0 || ::fstat(fd, &st) ||
        (st.st_size != off_t(sizeof(p3g::Shared)) && st.st_size != off_t(sizeof(p3g::P65Shared)))) return 3;
    const auto mapping_bytes = static_cast<std::size_t>(st.st_size);
    void* memory = ::mmap(nullptr, mapping_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    ::close(fd);
    if (memory == MAP_FAILED) return 3;
    auto* outer = static_cast<p3g::Shared*>(memory);
    if (!p3g::Valid(*outer)) return 3;
    if (mapping_bytes == sizeof(p3g::P65Shared)) {
        p65_shared = static_cast<p3g::P65Shared*>(memory);
        if (!p3g::Valid(*p65_shared)) return 3;
        p65_silent = p65_shared->config.cold_rx;
    }
    outer_sdk = outer;
    shared = &outer->legacy;
    if (shared->magic != pt::kMagic || shared->version != pt::kVersion || shared->bytes != sizeof(pt::Shared) ||
        shared->capacity != pt::kCapacity || !__atomic_is_lock_free(8, &shared->head)) return 3;
    pt::Store(shared->helper_pid, static_cast<std::uint64_t>(::getpid()));
    if (!ConfigureP65({outer->config.powered_mask, outer->config.follow_position})) return 3;
    IpcGeneration generation;
    auto configs = ReadRuntimeBootstrap({198, 199}, generation);
    if (!configs) { pt::Store(shared->invalid, 1); return 4; }
    current.generation = generation; Record(pt::Kind::Bootstrap);
    Initialize();
    if (p65_shared && p65_shared->import_physical) {
        test_plant::P65PhysicalState state{};
        for (unsigned j=0;j<4;++j) {
            state.enabled[j] = p65_shared->physical.enabled[j];
            std::copy_n(p65_shared->physical.position[j],2,state.position[j]);
        }
        if (!ImportP65PhysicalState(state)) return 3;
    }
    Find(0x608f,1)->value = outer->config.calibration[0];
    Find(0x608f,2)->value = outer->config.calibration[1];
    Find(0x6091,1)->value = outer->config.calibration[2];
    Find(0x6091,2)->value = outer->config.calibration[3];
    if (outer->config.four_pmmp) {
        PmmpOptions options; options.node_mask = 0x0f;
        options.before_request = ScriptBefore; options.reply = ScriptReply;
        options.pump = [] { ScriptPump(); }; options.received = ScriptReceived;
        for (unsigned i = 0; i < 4; ++i) {
            const auto& c = outer->config.nodes[i]; auto& n = options.nodes[i];
            std::copy_n(c.calibration, 4, n.calibration); n.statusword = c.statusword;
            n.position = c.position; n.history = c.history; n.error_register = c.error_register;
        }
        if (!ConfigurePmmp(options)) { pt::Store(shared->invalid, 1); return 3; }
    }
    // Default None delegates byte-for-byte as before; B0 observers only exist in B0 children.
    const bool observe = p65_shared || outer->config.observe_sdk || outer->fault.kind != p3g::SdkFault::None || std::strcmp(outer->fault.initial_serial,"TEST-ONLY-ID");
    if (observe) for (auto& c : configs.value()) { c.trace_callback=HalTrace; c.trace_context=nullptr; }
    if (p65_shared) p65_dispatch_tid = static_cast<pid_t>(::syscall(SYS_gettid));
    const int result = RunHelper({198, 199}, std::move(configs.value()), observe ? FaultSdk() : Fake(), {}, generation);
    p65_dispatch_tid = 0; // Disable the wrapper before any teardown/unmap poll.
    P65Physical();
    pt::Store(shared->finished, 1);
    ::munmap(memory, mapping_bytes);
    return result;
}
