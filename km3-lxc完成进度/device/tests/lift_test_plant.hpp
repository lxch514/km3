#pragma once
#include "lift_pipeline_test_protocol.hpp"
#include "helper_backend.hpp"
#include "km3/clock.hpp"
#include <array>

namespace km3::lift::test_plant {
namespace pt = km3::lift::pipeline_test;
extern pt::Shared* shared;
extern Packet current;
extern bool hang_open;
struct P65Options { std::uint8_t powered_mask = 0x0f; bool follow_position = true; };
// Test child only; configure once before Initialize/SDK Open. Legacy callers keep defaults.
bool ConfigureP65(P65Options);
struct P65PhysicalState {
    bool enabled[4]{};
    std::uint8_t position[4][2]{};
};
P65PhysicalState ExportP65PhysicalState() noexcept;
void QueueP65Pulse(unsigned count) noexcept;
bool ImportP65PhysicalState(const P65PhysicalState&) noexcept;
template <std::size_t N> struct Queue {
    std::array<CanFrame, N> frames{};
    std::size_t head = 0, tail = 0;
    void Push(const CanFrame& frame) {
        if (head - tail == N) { pt::Store(shared->overflow, 1); return; }
        frames[head++ % N] = frame;
    }
    bool Pop(CanFrame& frame) {
        if (head == tail) return false;
        frame = frames[tail++ % N]; return true;
    }
};
extern Queue<512> rx_a, rx_b;
struct PmmpNodeOptions {
    std::uint32_t calibration[4] = {12000, 2, 3, 5};
    std::uint32_t statusword = 0x40, position = 0, history = 0, error_register = 0;
};
struct PmmpOptions {
    std::uint8_t node_mask = 1;
    PmmpNodeOptions nodes[4]{};
    void (*before_request)(const CanFrame&) = nullptr;
    bool (*reply)(const CanFrame&, const CanFrame&, std::uint32_t) = nullptr;
    void (*pump)() = nullptr;
    void (*received)(const CanFrame&) = nullptr;
};
// One physical classic bus, one encoder, independent OD/edge banks. Called once
// after Initialize and before SDK Open; legacy users remain node1 only.
bool ConfigurePmmp(PmmpOptions);
struct PmmpState { bool target_written = false, target_edge = false; std::uint32_t edge_target = 0;
    std::uint64_t staged = 0, consumed = 0; };
const PmmpState& StateForNode(unsigned node);
struct Object { std::uint16_t index; std::uint8_t sub, width; bool writable; std::uint32_t value; };
void Record(pt::Kind kind, unsigned physical = 99, const CanFrame* frame = nullptr,
            std::int64_t result = 1, int saved_errno = 0) noexcept;
Object* Find(std::uint16_t index, std::uint8_t sub = 0);
Object* FindForNode(unsigned node, std::uint16_t index, std::uint8_t sub = 0);
void Initialize();
std::uint32_t Word(const CanFrame& frame);
void Word(CanFrame& frame, std::uint32_t word);
void Sdo(const CanFrame& frame);
LysSdk Fake();
}  // namespace km3::lift::test_plant
