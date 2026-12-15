#include "km3/lift/multi_p65.hpp"
#include <algorithm>
#include <limits>

namespace km3::lift_bench {
namespace p65 = drivers::p65max_s;
MultiP65Slots::MultiP65Slots(std::uint8_t mask)
    : powered_mask_(mask), configured_(mask != 0 && !(mask & ~0x3Fu)) {}
bool MultiP65Slots::IsSpecial(const std::uint8_t* slot) {
    return std::all_of(slot, slot + 9, [](auto byte) { return byte == 0xFF; }) &&
           (slot[9] == 0xFC || slot[9] == 0xFD || slot[9] == 0xEF);
}
Status MultiP65Slots::Observe(const CanFrame& frame) {
    if (frame.id < 1 || frame.id > 6)
        return Status(ErrorCode::EInvalidRequest);
    auto feedback = p65::Decode(static_cast<std::uint8_t>(frame.id), frame);
    if (!feedback)
        return Status(feedback.code());
    const auto index = frame.id - 1;
    if (!(powered_mask_ & (1u << index))) {
        working_set_invalid_ = true;
        return Status(ErrorCode::EInvalidConfig);
    }
    auto& slot = slots_[index];
    slot.observed = true;
    slot.enabled = feedback.value().Enabled();
    if (!slot.enabled)
        slot.normal_valid = false;
    return Status::Ok();
}
Result<MultiP65Batch> MultiP65Slots::Build(const MultiP65Candidate* candidates, std::size_t count) {
    return Build(candidates, count, {});
}
Result<MultiP65Batch> MultiP65Slots::Build(const MultiP65Candidate* candidates, std::size_t count,
                                           const std::array<p65::CarryPermit, 6>& permits) {
    const auto invalid = [](ErrorCode code) { return Result<MultiP65Batch>::Err(code); };
    if (!configured_ || working_set_invalid_)
        return invalid(ErrorCode::EInvalidConfig);
    if (uncertain_ || prepared_token_)
        return invalid(ErrorCode::EDeviceBusy);
    if (!candidates || !count || count > 6)
        return invalid(ErrorCode::EInvalidRequest);
    MultiP65Batch batch;
    batch.msgid = next_msgid_;
    batch.frame =
        p65::Encode(1, next_msgid_, {}).value();  // neutral only for explicitly absent/disabled
    std::uint8_t candidate_mask = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& c = candidates[i];
        if (c.joint_id < 1 || c.joint_id > 6 || !c.token)
            return invalid(ErrorCode::EInvalidRequest);
        const auto bit = std::uint8_t(1u << (c.joint_id - 1));
        const auto& f = c.frame;
        const auto msgid = std::uint16_t(f.data[0] | (std::uint16_t{f.data[1]} << 8));
        if (!(powered_mask_ & bit) || (candidate_mask & bit) || f.id != 0 || !f.fd ||
            !f.bitrate_switch || f.extended || f.remote || f.dlc != 64 || msgid != next_msgid_)
            return invalid(ErrorCode::EInvalidRequest);
        candidate_mask |= bit;
        batch.candidates[i] = c;
        const auto offset = 2 + 10 * (c.joint_id - 1);
        std::copy_n(f.data.begin() + offset, 10, batch.frame.data.begin() + offset);
    }
    for (unsigned index = 0; index < 6; ++index) {
        if (!(powered_mask_ & (1u << index)) || (candidate_mask & (1u << index)))
            continue;
        const auto& slot = slots_[index];
        if (!slot.observed)
            return invalid(ErrorCode::EDeviceOffline);
        if (slot.enabled) {
            if (!slot.normal_valid)
                return invalid(ErrorCode::EDeviceBusy);
            std::copy(slot.normal.begin(), slot.normal.end(),
                      batch.frame.data.begin() + 2 + 10 * index);
        }
    }
    batch.count = count;
    const auto carry = CheckCarry(batch, permits);
    if (!carry)
        return invalid(carry.code());
    if (++next_token_ == 0)
        ++next_token_;
    prepared_token_ = batch.token = next_token_;
    batch.count = count;
    return Result<MultiP65Batch>::Ok(batch);
}
Status MultiP65Slots::CheckCarry(const MultiP65Batch& batch,
                                 const std::array<p65::CarryPermit, 6>& permits) const {
    std::uint8_t candidate_mask = 0;
    for (std::size_t i = 0; i < batch.count; ++i) {
        const auto joint = batch.candidates[i].joint_id;
        if (joint < 1 || joint > 6)
            return Status(ErrorCode::EInvalidRequest);
        candidate_mask |= std::uint8_t(1u << (joint - 1));
    }
    for (unsigned index = 0; index < 6; ++index) {
        if (!(powered_mask_ & (1u << index)) || (candidate_mask & (1u << index)))
            continue;
        // Enabled carry must equal the owner's CURRENT normal HOLD, never a
        // last sent ramp. Disabled neutral also needs fresh Controller permission;
        // an observed bit alone has neither freshness nor safety authority.
        // The owner's own-FD disabled permit is separate from feedback freshness.
        const auto& permit = permits[index];
        const auto& slot = slots_[index];
        const auto* bytes = batch.frame.data.data() + 2 + 10 * index;
        if (!permit.allowed || !slot.observed ||
            (slot.enabled && (!slot.normal_valid || slot.normal != permit.hold_slot)) ||
            !std::equal(permit.hold_slot.begin(), permit.hold_slot.end(), bytes))
            return Status(ErrorCode::EDeviceBusy);
    }
    return Status::Ok();
}
Status MultiP65Slots::ValidateCarry(const MultiP65Batch& batch,
                                    const std::array<p65::CarryPermit, 6>& permits) const {
    if (!configured_ || working_set_invalid_)
        return Status(ErrorCode::EInvalidConfig);
    if (uncertain_ || !batch.token || batch.token != prepared_token_ ||
        batch.msgid != next_msgid_ || !batch.count || batch.count > 6)
        return Status(ErrorCode::ECommandRejected);
    return CheckCarry(batch, permits);
}
Status MultiP65Slots::Complete(const MultiP65Batch& batch, Status result) {
    if (!batch.token || batch.token != prepared_token_ || batch.msgid != next_msgid_)
        return Status(ErrorCode::ECommandRejected);
    prepared_token_ = 0;
    next_msgid_ = next_msgid_ == std::numeric_limits<std::uint16_t>::max() ? 1 : next_msgid_ + 1;
    if (!result) {
        uncertain_ = true;
        return result;
    }
    for (std::size_t i = 0; i < batch.count; ++i) {
        const auto& c = batch.candidates[i];
        auto& slot = slots_[c.joint_id - 1];
        const auto* bytes = batch.frame.data.data() + 2 + 10 * (c.joint_id - 1);
        if (IsSpecial(bytes)) {
            // Never repeat FC/FD/EF, nor retain an old-coordinate HOLD after EF.
            slot.normal_valid = false;
            // FC may have enabled before its response: future batches must block
            // until a real normal HOLD candidate exists, not emit neutral.
            if (bytes[9] != 0xEF)
                slot.observed = false;
        } else {
            std::copy_n(bytes, 10, slot.normal.begin());
            slot.normal_valid = true;
        }
    }
    return Status::Ok();
}
Status MultiP65Slots::Cancel(const MultiP65Batch& batch) {
    if (!batch.token || batch.token != prepared_token_)
        return Status(ErrorCode::ECommandRejected);
    prepared_token_ = 0;
    return Status::Ok();
}
}  // namespace km3::lift_bench
