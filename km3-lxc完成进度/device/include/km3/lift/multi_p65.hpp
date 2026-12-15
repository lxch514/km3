#pragma once
#include "p65max_s_driver.hpp"
#include <array>

namespace km3::lift_bench {
// A prepared candidate is not a send. Controller admission/CompletePrepared use
// the SAME one physical Send outcome after Build. No virtual successful sends.
struct MultiP65Candidate {
    std::uint8_t joint_id = 0;
    std::uint64_t token = 0;
    CanFrame frame;
};
struct MultiP65Batch {
    CanFrame frame;
    std::array<MultiP65Candidate, 6> candidates{};
    std::size_t count = 0;
    std::uint16_t msgid = 0;
    std::uint64_t token = 0;
};
class MultiP65Slots {
public:
    explicit MultiP65Slots(std::uint8_t powered_mask);
    Status Observe(const CanFrame& feedback);
    // The overload without permits refuses every noncandidate powered slot.
    // Never infer current Controller permission from cached enabled/normal data.
    Result<MultiP65Batch> Build(const MultiP65Candidate* candidates, std::size_t count);
    Result<MultiP65Batch> Build(const MultiP65Candidate* candidates, std::size_t count,
                                const std::array<drivers::p65max_s::CarryPermit, 6>& permits);
    // Re-read permits at the ONE common admission boundary. Candidate tokens and
    // deadlines remain the owner's responsibility; this checks ALL carried slots.
    Status ValidateCarry(const MultiP65Batch& batch,
                         const std::array<drivers::p65max_s::CarryPermit, 6>& permits) const;
    // Must be called exactly once after actual HAL Send, never on a dry run.
    Status Complete(const MultiP65Batch& batch, Status actual_result);
    // Cancel only the unadmitted local preparation. No wire IO or phase claim.
    Status Cancel(const MultiP65Batch& batch);
    std::uint16_t NextMsgid() const { return next_msgid_; }
    bool WorkingSetInvalid() const { return working_set_invalid_; }
    bool Uncertain() const { return uncertain_; }

private:
    struct Slot {
        bool observed = false, enabled = false, normal_valid = false;
        std::array<std::uint8_t, 10> normal{};
    };
    static bool IsSpecial(const std::uint8_t* slot);
    Status CheckCarry(const MultiP65Batch& batch,
                      const std::array<drivers::p65max_s::CarryPermit, 6>& permits) const;
    std::array<Slot, 6> slots_{};
    std::uint8_t powered_mask_ = 0;
    bool configured_ = false, working_set_invalid_ = false, uncertain_ = false;
    std::uint16_t next_msgid_ = 1;
    std::uint64_t next_token_ = 0, prepared_token_ = 0;
};
}  // namespace km3::lift_bench
