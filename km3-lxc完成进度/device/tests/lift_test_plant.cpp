#include "lift_test_plant.hpp"
#include "od_access_generated.hpp"
#include <algorithm>
#include <cstring>
#include <unistd.h>
using namespace km3;
using namespace km3::lift;
namespace km3::lift::test_plant {
pt::Shared* shared = nullptr;
Packet current;
bool hang_open = false;
P65Options p65_options{};
bool p65_configured = false;
bool ConfigureP65(P65Options options) {
    if (p65_configured || pt::Load(shared->sdk_open_entered) || !options.powered_mask || (options.powered_mask & ~0x0fu)) return false;
    p65_options = options; p65_configured = true; return true;
}
std::uint64_t seen_pulse = 0;
Queue<512> rx_a, rx_b;
void Record(pt::Kind kind, unsigned physical, const CanFrame* frame,
            std::int64_t result, int saved_errno) noexcept {
    if (!shared) return;
    pt::Event event;
    event.kind = kind; event.physical = physical; event.at = MonotonicUs();
    event.tid = static_cast<std::uint64_t>(::syscall(SYS_gettid));
    event.result = result; event.saved_errno = saved_errno; event.packet = current;
    if (frame) event.packet.frame = *frame;
    (void)pt::Log(*shared, event);
}
std::array<Object, 40> objects{};
unsigned object_count = 0;
void Define(std::uint16_t index, std::uint8_t sub, std::uint32_t value) {
    for (const auto& access : pmp4010::od::kAccess)
        if (access.index == index && access.sub == sub && !access.variable_length) {
            objects[object_count++] = {index, sub, static_cast<std::uint8_t>(access.width), access.writable, value};
            return;
        }
    pt::Store(shared->invalid, 1);
}
Object* Find(std::uint16_t index, std::uint8_t sub) {
    for (unsigned i = 0; i < object_count; ++i)
        if (objects[i].index == index && objects[i].sub == sub) return &objects[i];
    return nullptr;
}
void Initialize() {
    Define(0x1000, 0, 1); Define(0x608f, 1, 12000); Define(0x608f, 2, 2);
    Define(0x6091, 1, 3); Define(0x6091, 2, 5); Define(0x6040, 0, 0);
    Define(0x6041, 0, 0x40); Define(0x6064, 0, 0); Define(0x606c, 0, 0);
    Define(0x2006, 0x12, 1); Define(0x603f, 0, 0); Define(0x1001, 0, 0);
    Define(0x6060, 0, 1); Define(0x6061, 0, 1); Define(0x2002, 1, 0);
    Define(0x607c, 0, 0); Define(0x607d, 1, static_cast<std::uint32_t>(-2000000000));
    Define(0x607d, 2, 2000000000); Define(0x607f, 0, 1000000); Define(0x6080, 0, 3000);
    Define(0x60c5, 0, 500000); Define(0x60c6, 0, 500000);
    Define(0x605a, 0, 2); Define(0x6085, 0, 500000); Define(0x6086, 0, 0);
    for (auto index : {0x6082, 0x6081, 0x6083, 0x6084, 0x607a})
        Define(static_cast<std::uint16_t>(index), 0, 0);
}
namespace {
std::array<std::array<Object, 40>, 3> additional_objects{};
std::array<PmmpState, 4> pmmp_state{};
PmmpOptions pmmp_options{};
bool pmmp_configured = false;
}
Object* FindForNode(unsigned node, std::uint16_t index, std::uint8_t sub) {
    if (node < 1 || node > 4) return nullptr;
    if (node == 1) return Find(index, sub);
    for (unsigned i = 0; i < object_count; ++i) {
        auto& object = additional_objects[node - 2][i];
        if (object.index == index && object.sub == sub) return &object;
    }
    return nullptr;
}
const PmmpState& StateForNode(unsigned node) { return pmmp_state.at(node - 1); }
bool ConfigurePmmp(PmmpOptions options) {
    if (pmmp_configured || pt::Load(shared->sdk_open_entered) || !object_count ||
        !options.node_mask || (options.node_mask & ~0x0fu)) return false;
    for (auto& bank : additional_objects) bank = objects;
    pmmp_options = options; pmmp_configured = true;
    for (unsigned node = 1; node <= 4; ++node) {
        const auto& c = options.nodes[node - 1];
        FindForNode(node, 0x608f, 1)->value = c.calibration[0];
        FindForNode(node, 0x608f, 2)->value = c.calibration[1];
        FindForNode(node, 0x6091, 1)->value = c.calibration[2];
        FindForNode(node, 0x6091, 2)->value = c.calibration[3];
        FindForNode(node, 0x6041)->value = c.statusword;
        FindForNode(node, 0x6064)->value = c.position;
        FindForNode(node, 0x603f)->value = c.history;
        FindForNode(node, 0x1001)->value = c.error_register;
    }
    return true;
}
std::uint32_t Word(const CanFrame& frame) {
    std::uint32_t word = 0;
    for (unsigned i = 0; i < 4; ++i) word |= std::uint32_t{frame.data[i + 4]} << (8 * i);
    return word;
}
void Word(CanFrame& frame, std::uint32_t word) {
    for (unsigned i = 0; i < 4; ++i) frame.data[i + 4] = static_cast<std::uint8_t>(word >> (8 * i));
}
void Sdo(const CanFrame& frame) {
    if (pt::Load(shared->silence_a) || frame.data[0] == 0x80) return;
    if (frame.fd || frame.extended || frame.remote || frame.dlc != 8 || frame.id < 0x601 || frame.id > 0x604 ||
        !(pmmp_options.node_mask & (1u << (frame.id - 0x601)))) {
        pt::Store(shared->invalid, 1); return;
    }
    if (pmmp_options.before_request) pmmp_options.before_request(frame);
    const auto node = frame.id - 0x600;
    auto& state = pmmp_state[node - 1];
    const auto find = [node](std::uint16_t i, std::uint8_t sub = 0) { return FindForNode(node, i, sub); };
    const auto index = static_cast<std::uint16_t>(frame.data[1] | (unsigned{frame.data[2]} << 8));
    auto* object = find(index, frame.data[3]);
    const auto prior = find(0x6040)->value;
    CanFrame reply; reply.id = 0x580 + node; reply.dlc = 8;
    std::copy_n(frame.data.begin(), 4, reply.data.begin());
    std::uint32_t abort = !object ? 0x06020000 : 0;
    if (!abort && frame.data[0] == 0x40) {
        reply.data[0] = static_cast<std::uint8_t>(0x43 | ((4 - object->width) << 2));
        Word(reply, object->value);
    } else if (!abort) {
        const auto expected = static_cast<std::uint8_t>(0x23 | ((4 - object->width) << 2));
        if (!object->writable) abort = 0x06010002;
        else if (frame.data[0] != expected) abort = 0x06070010;
        else {
            const auto mask = object->width == 4 ? UINT32_MAX : ((1u << (8 * object->width)) - 1);
            const auto previous = object->value;
            object->value = Word(frame) & mask; reply.data[0] = 0x60;
            if (index == 0x6060) find(0x6061)->value = object->value;
            if (index == 0x607a) state.target_written = true;
            if (index == 0x6040) {
                auto& sw = find(0x6041)->value;
                switch (object->value) {
                case 6: sw = 0x21; state.target_edge = false; state.target_written = false; break;
                case 7: sw = 0x23; state.target_edge = false; state.target_written = false; break;
                case 15:
                    if ((previous & 0x10) && state.target_edge) {
                        find(0x6064)->value = state.edge_target;
                        ++state.consumed;
                        state.target_edge = false;
                        sw = 0x427;
                    } else {
                        sw = (sw & 0x400) ? 0x427 : 0x27;
                    }
                    break;
                case 31:
                    if (!(previous & 0x10) && state.target_written) {
                        state.edge_target = find(0x607a)->value;
                        ++state.staged;
                        state.target_written = false; state.target_edge = true; sw = 0x1027;
                    }
                    break;
                case 2: case 11: sw = 7; state.target_edge = false; state.target_written = false; break;
                default: abort = 0x06090030; break;
                }
            }
        }
    }
    if (abort) { reply.data[0] = 0x80; Word(reply, abort); }
    if (!pmmp_options.reply || !pmmp_options.reply(frame, reply, prior)) rx_a.Push(reply);
}
std::array<bool, 4> enabled{};
std::array<std::array<std::uint8_t, 2>, 4> position{{{{0, 0x80}}, {{0, 0x80}}, {{0, 0x80}}, {{0, 0x80}}}};
P65PhysicalState ExportP65PhysicalState() noexcept {
    P65PhysicalState out{};
    for (unsigned i = 0; i < 4; ++i) {
        out.enabled[i] = enabled[i];
        std::copy_n(position[i].begin(), 2, out.position[i]);
    }
    return out;
}
bool ImportP65PhysicalState(const P65PhysicalState& state) noexcept {
    // Called once by a new test child, after Initialize and before SDK Open.
    for (unsigned i = 0; i < 4; ++i) {
        enabled[i] = state.enabled[i];
        std::copy_n(state.position[i], 2, position[i].begin());
    }
    return true;
}
CanFrame Feedback(unsigned joint, std::uint16_t mid) {
    CanFrame frame; frame.id = joint; frame.fd = true; frame.dlc = 12;
    frame.data[0] = static_cast<std::uint8_t>(mid); frame.data[1] = static_cast<std::uint8_t>(mid >> 8);
    frame.data[2] = position[joint - 1][0]; frame.data[3] = position[joint - 1][1];
    frame.data[5] = frame.data[7] = 0x80; frame.data[8] = 65;
    frame.data[9] = static_cast<std::uint8_t>((enabled[joint - 1] ? 1 : 0) | (pt::Load(shared->fault_b) ? 2 : 0));
    frame.data[10] = 48; return frame;
}
void QueueP65Pulse(unsigned count) noexcept {
    for (unsigned n = 0; n < count; ++n)
        for (unsigned joint = 1; joint <= 4; ++joint)
            if (p65_options.powered_mask & (1u << (joint - 1))) rx_b.Push(Feedback(joint, 0));
}
bool Special(const CanFrame& frame, unsigned joint, std::uint8_t value) {
    const auto offset = 2 + 10 * (joint - 1);
    return std::all_of(frame.data.begin() + offset, frame.data.begin() + offset + 9,
                       [](std::uint8_t x) { return x == 0xff; }) && frame.data[offset + 9] == value;
}
void P65(const CanFrame& frame) {
    if (!frame.fd || !frame.bitrate_switch || frame.id || frame.dlc != 64 || frame.extended || frame.remote) {
        pt::Store(shared->invalid, 1); return;
    }
    for (unsigned joint = 1; joint <= 6; ++joint)
        if (Special(frame, joint, 0xfd) || Special(frame, joint, 0xef)) pt::Store(shared->invalid, 1);
    const auto mid = static_cast<std::uint16_t>(frame.data[0] | (unsigned{frame.data[1]} << 8));
    for (unsigned joint = 1; joint <= 4; ++joint) {
        if (!(p65_options.powered_mask & (1u << (joint - 1)))) continue;
        const auto offset = 2 + 10 * (joint - 1);
        if (Special(frame, joint, 0xfc)) enabled[joint - 1] = true;
        else if (enabled[joint - 1] && p65_options.follow_position) position[joint - 1] = {frame.data[offset], frame.data[offset + 1]};
        if (!pt::Load(shared->silence_b)) rx_b.Push(Feedback(joint, mid));
    }
}
template <typename Raw> CanFrame Frame(const Raw& input, bool fd) {
    CanFrame frame; frame.id = input.id; frame.fd = fd; frame.bitrate_switch = fd;
    frame.remote = input.remoteFlag; frame.extended = input.externFlag; frame.dlc = input.dataLen;
    if (frame.IsDlcValid()) std::copy_n(input.data, frame.dlc, frame.data.begin());
    return frame;
}
template <typename Raw> UINT Receive(unsigned channel, Raw* out, UINT count, INT wait, bool fd) {
    if (!out || !count || wait || channel != (fd ? 0u : 1u)) { pt::Store(shared->invalid, 1); return 0; }
    pt::Add(fd ? shared->receive_b : shared->receive_a);
    if (fd && pt::Load(shared->rx_gate) && !pt::Load(shared->silence_b)) {
        const auto pulse = pt::Load(shared->pulse);
        if (pulse != seen_pulse) {
            seen_pulse = pulse;
            for (unsigned joint = 1; joint <= 4; ++joint)
                if (p65_options.powered_mask & (1u << (joint - 1))) rx_b.Push(Feedback(joint, 0));
            pt::Store(shared->pulse_ack, pulse);
        }
    }
    if (pmmp_options.pump) pmmp_options.pump();
    CanFrame frame;
    if (!(fd ? rx_b.Pop(frame) : rx_a.Pop(frame))) return 0;
    if (!fd && pmmp_options.received) pmmp_options.received(frame);
    std::memset(out, 0, sizeof(*out)); out->id = frame.id; out->dataLen = frame.dlc;
    std::copy_n(frame.data.begin(), frame.dlc, out->data);
    Record(pt::Kind::Rx, channel, &frame); return 1;
}
LysSdk Fake() {
    LysSdk sdk;
    sdk.open = [](UINT type, UINT index) -> UINT {
        pt::Store(shared->sdk_open_entered, MonotonicUs()); Record(pt::Kind::Open);
        if (hang_open) for (;;) ::pause();
        pt::Store(shared->sdk_open_returned, MonotonicUs()); return type == 41 && index == 0;
    };
    sdk.close = [](UINT, UINT) -> UINT { Record(pt::Kind::Close); return 1; };
    sdk.prepare_selection = [](UINT, const char*, UINT* count) -> UINT { *count = 1; return 1; };
    sdk.board_info = [](UINT, UINT, PLCAN_BOARD_INFO out) -> UINT {
        std::memset(out, 0, sizeof(*out)); std::strcpy(out->serialNumber, "TEST-ONLY-ID"); out->can_Num = 2; return 1;
    };
    sdk.init = [](UINT, UINT, UINT channel, PLCAN_INITFD_CONFIG config) -> UINT {
        pt::Event event; event.kind = pt::Kind::Init; event.physical = channel;
        event.at = MonotonicUs(); event.tid = static_cast<std::uint64_t>(::syscall(SYS_gettid));
        event.packet = current;
        if (!config) { pt::Store(shared->invalid, 1); return 0; }
        event.nominal_bitrate = config->abitBaudHz; event.data_bitrate = config->dbitBaudHz;
        event.nominal_timing = config->abit_timing; event.data_timing = config->dbit_timing;
        event.fd_enable = config->fdEn; event.iso_enable = config->isoEn;
        (void)pt::Log(*shared, event);
        if (channel > 1 || config->fdEn != (channel == 0 ? 1 : 0) || config->isoEn != 1 ||
            config->abitBaudHz != 1000000 || config->dbitBaudHz != 5000000 ||
            config->abit_timing != 0x01400106 || config->dbit_timing != 0x00800001)
            pt::Store(shared->invalid, 1);
        return 1;
    };
    sdk.start = [](UINT, UINT, UINT channel) -> UINT { Record(pt::Kind::Start, channel); return 1; };
    sdk.stop = [](UINT, UINT, UINT channel) -> UINT { Record(pt::Kind::StopResource, channel); return 1; };
    sdk.transmit = [](UINT, UINT, UINT channel, PLCAN_CAN_OBJ input, UINT count) -> UINT {
        if (channel != 1 || count != 1) { pt::Store(shared->invalid, 1); return 0; }
        const auto frame = Frame(*input, false); Record(pt::Kind::Tx, channel, &frame); Sdo(frame); return 1;
    };
    sdk.transmit_fd = [](UINT, UINT, UINT channel, PLCAN_CANFD_OBJ input, UINT count) -> UINT {
        if (channel || count != 1) { pt::Store(shared->invalid, 1); return 0; }
        const auto frame = Frame(*input, true); Record(pt::Kind::Tx, channel, &frame); P65(frame); return 1;
    };
    sdk.receive = [](UINT, UINT, UINT channel, PLCAN_CAN_OBJ out, UINT count, INT wait) -> UINT {
        return Receive(channel, out, count, wait, false);
    };
    sdk.receive_fd = [](UINT, UINT, UINT channel, PLCAN_CANFD_OBJ out, UINT count, INT wait) -> UINT {
        return Receive(channel, out, count, wait, true);
    };
    return sdk;
}
}  // namespace km3::lift::test_plant
