#include "multi_joint_bus.hpp"
#include "multi_mock_can.hpp"
#include "p65max_s_driver.hpp"
#include "test_harness.hpp"
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

using namespace km3;
using namespace km3::lift_bench;
namespace p65 = km3::drivers::p65max_s;
namespace {
struct Rig {
    MultiMockCan physical{true, {1, 2, 3, 4, 5, 6}};
    MultiP65Slots slots{0x3F};
    MultiJointBus bus{physical, slots};
    std::array<std::unique_ptr<ICanDevice>, 6> endpoints;
    std::array<std::unique_ptr<p65::Controller>, 6> axes;
    std::uint64_t now = 1000000;
    explicit Rig(const std::array<std::uint64_t, 6>& timeouts = {}, bool debug = false) {
        physical.Silent();
        (void)physical.Open();
        for (unsigned i = 0; i < 6; ++i) {
            endpoints[i] = bus.Endpoint(i + 1);
            p65::Config config;
            config.joint_id = i + 1;
            config.software_position_limits_enabled = !debug;
            config.host_torque_limit_enabled = !debug;
            if (timeouts[i])
                config.reply_timeout_us = timeouts[i];
            config.lift.present = config.lift.deg.present = true;
            config.lift.deg.range_min = -30;
            config.lift.deg.range_max = 30;
            config.lift.deg.tolerance = 0.1;
            config.lift.reduction_ratio = 1;
            config.lift.direction = 1;
            axes[i] = std::make_unique<p65::Controller>(*endpoints[i], config);
        }
    }
    Status Cycle(std::uint64_t advance = 10000, bool cancel_before = false,
                 std::atomic<bool>* cancel_after_boundary = nullptr) {
        now += advance;
        auto result = bus.Pump();
        if (!result)
            return result;
        std::array<p65::PreparedTransmission, 6> tx{};
        std::array<MultiP65Candidate, 6> candidates{};
        std::size_t count = 0;
        for (unsigned i = 0; i < 6; ++i) {
            result = axes[i]->PrepareTick(now, slots.NextMsgid(), &tx[i]);
            if (!result) {
                for (unsigned j = 0; j < i; ++j)
                    if (tx[j].token)
                        (void)axes[j]->CancelPrepared(tx[j].token);
                return result;
            }
            if (tx[i].token)
                candidates[count++] = {tx[i].joint_id, tx[i].token, tx[i].frame};
        }
        if (!count)
            return Status::Ok();
        std::array<p65::CarryPermit, 6> permits{};
        for (unsigned i = 0; i < 6; ++i) permits[i] = axes[i]->CarryAuthorization(now);
        auto batch = slots.Build(candidates.data(), count, permits);
        if (!batch || cancel_before) {
            for (unsigned i = 0; i < 6; ++i)
                if (tx[i].token)
                    (void)axes[i]->CancelPrepared(tx[i].token);
            if (batch)
                (void)slots.Cancel(batch.value());
            return batch ? Status(ErrorCode::ECommandRejected) : Status(batch.code());
        }
        // This check is the ONE common software admission boundary.
        for (unsigned i = 0; i < 6; ++i) permits[i] = axes[i]->CarryAuthorization(now);
        const auto carry = slots.ValidateCarry(batch.value(), permits);
        if (!carry) {
            for (unsigned i = 0; i < 6; ++i)
                if (tx[i].token)
                    (void)axes[i]->CancelPrepared(tx[i].token);
            (void)slots.Cancel(batch.value());
            return carry;
        }
        for (const auto& candidate : tx)
            if (candidate.token && now > candidate.valid_until_us)
                return Status(ErrorCode::ECommandRejected);
        if (cancel_after_boundary)
            cancel_after_boundary->store(true);
        for (unsigned i = 0; i < 6; ++i)
            if (tx[i].token) {
                result = axes[i]->AdmitPrepared(tx[i].token, now);
                if (!result)
                    return result;
            }
        const auto sent = physical.Send(batch.value().frame);
        for (unsigned i = 0; i < 6; ++i)
            if (tx[i].token)
                (void)axes[i]->CompletePrepared(tx[i].token, sent);
        (void)slots.Complete(batch.value(), sent);
        return sent;
    }
    bool Acquire() {
        for (auto& axis : axes)
            if (!axis->Disable(now, true, true))
                return false;
        return bool(Cycle()) && bool(Cycle());
    }
    bool Enable() {
        if (!Acquire())
            return false;
        for (auto& axis : axes)
            if (!axis->Enable(now))
                return false;
        return bool(Cycle()) && bool(Cycle());
    }
};
unsigned Specials(const std::vector<CanFrame>& frames, unsigned joint, unsigned special) {
    unsigned result = 0;
    for (const auto& frame : frames) {
        const auto* p = frame.data.data() + 2 + 10 * (joint - 1);
        bool all_ff = true;
        for (unsigned i = 0; i < 9; ++i) all_ff = all_ff && p[i] == 0xFF;
        if (all_ff && p[9] == special)
            ++result;
    }
    return result;
}
}  // namespace
KM3_TEST(silent_open_needs_explicit_group_fd_acquisition_no_initial_state) {
    Rig rig;
    KM3_REQUIRE(rig.Cycle());
    KM3_CHECK(rig.physical.Sent().empty());
    for (auto& axis : rig.axes) {
        KM3_CHECK(!axis->Snapshot(rig.now).has_feedback);
        KM3_REQUIRE(axis->Disable(rig.now, true, true));
    }
    std::array<p65::PreparedTransmission, 6> tx;
    for (unsigned i = 0; i < 6; ++i) {
        KM3_REQUIRE(rig.axes[i]->PrepareTick(rig.now, 1, &tx[i]));
        KM3_CHECK(tx[i].token != 0);
        KM3_CHECK(!rig.axes[i]->Snapshot(rig.now).disable_admitted);
        KM3_CHECK_EQ(rig.axes[i]->Snapshot(rig.now).tx_count, 0u);
        KM3_REQUIRE(rig.axes[i]->CancelPrepared(tx[i].token));
    }
    KM3_REQUIRE(rig.Cycle());
    KM3_CHECK_EQ(rig.physical.Sent().size(), 1u);
    KM3_REQUIRE(rig.Cycle());
    for (unsigned i = 0; i < 6; ++i) {
        const auto state = rig.axes[i]->Snapshot(rig.now);
        KM3_CHECK(state.fresh && !state.enabled && state.disable_admitted);
        KM3_CHECK_EQ(Specials(rig.physical.Sent(), i + 1, 0xFD), 1u);
        KM3_CHECK_EQ(Specials(rig.physical.Sent(), i + 1, 0xFC), 0u);
    }
}
KM3_TEST(six_controllers_share_one_real_frame_and_demux_independent_feedback) {
    Rig rig;
    KM3_REQUIRE(rig.Enable());
    KM3_CHECK_EQ(rig.physical.Sent().size(), 3u);  // full FD, full FC, first HOLD
    KM3_REQUIRE(rig.Cycle());
    for (unsigned i = 0; i < 6; ++i) {
        KM3_CHECK(!rig.axes[i]->SetSpeedDegS(1, rig.now));
        KM3_REQUIRE(rig.axes[i]->SetTargetDeg((i + 1) * 0.1, rig.now));
    }
    const auto baseline = rig.physical.Sent().size();
    for (unsigned cycle = 0; cycle < 12; ++cycle) KM3_REQUIRE(rig.Cycle());
    KM3_CHECK_EQ(rig.physical.Sent().size(), baseline + 12);
    for (unsigned i = 0; i < 6; ++i) {
        const auto state = rig.axes[i]->Snapshot(rig.now);
        KM3_CHECK(state.enabled && state.fresh);
        KM3_CHECK(state.position_deg > 0);
        KM3_CHECK_EQ(Specials(rig.physical.Sent(), i + 1, 0xFC), 1u);
        KM3_CHECK_EQ(Specials(rig.physical.Sent(), i + 1, 0xFD), 1u);
        KM3_CHECK_EQ(state.unmatched_count, 0u);
    }
}
KM3_TEST(single_fd_retains_other_enabled_holds_without_falsely_acknowledging_them) {
    Rig rig;
    KM3_REQUIRE(rig.Enable());
    KM3_REQUIRE(rig.Cycle(1000));  // consume all previous HOLD replies, no next TX due
    std::array<std::uint64_t, 6> matched{};
    for (unsigned i = 0; i < 6; ++i)
        matched[i] = rig.axes[i]->Snapshot(rig.now).matched_reply_count;
    const auto old = rig.physical.Sent().back();
    KM3_REQUIRE(rig.axes[0]->Disable(rig.now, true, true));
    KM3_REQUIRE(rig.Cycle(1000));
    const auto sent = rig.physical.Sent().back();
    for (unsigned i = 1; i < 6; ++i) {
        const auto offset = 2 + 10 * i;
        KM3_CHECK(std::memcmp(old.data.data() + offset, sent.data.data() + offset, 10) == 0);
    }
    KM3_REQUIRE(rig.Cycle(1000));
    for (unsigned i = 1; i < 6; ++i) {
        const auto state = rig.axes[i]->Snapshot(rig.now);
        KM3_CHECK_EQ(state.matched_reply_count, matched[i]);
        KM3_CHECK(state.enabled && state.fresh);
        KM3_CHECK(state.unmatched_count > 0);
    }
    KM3_CHECK_EQ(Specials(rig.physical.Sent(), 1, 0xFD), 2u);
}
KM3_TEST(cancelled_preparation_sends_nothing_and_cannot_accumulate_trajectory_jump) {
    Rig rig;
    KM3_REQUIRE(rig.Enable());
    KM3_REQUIRE(rig.Cycle(1000));
    for (auto& axis : rig.axes) KM3_REQUIRE(axis->SetTargetDeg(5, rig.now));
    const auto baseline = rig.physical.Sent().size();
    const auto old_target = rig.axes[0]->Snapshot(rig.now).target_deg;
    for (unsigned i = 0; i < 20; ++i) {
        const auto cycle = rig.Cycle(1000, true);
        KM3_CHECK(cycle || cycle.code() == ErrorCode::ECommandRejected);
        KM3_CHECK_EQ(rig.axes[0]->Snapshot(rig.now).target_deg, old_target);
    }
    KM3_CHECK_EQ(rig.physical.Sent().size(), baseline);
    KM3_REQUIRE(rig.Cycle(1000));
    KM3_CHECK_EQ(rig.axes[0]->Snapshot(rig.now).target_deg,
                 rig.axes[0]->Snapshot(rig.now).goal_deg);
}
KM3_TEST(real_send_failure_gives_every_admitted_joint_unknown_no_retry) {
    Rig rig;
    for (auto& axis : rig.axes) KM3_REQUIRE(axis->Disable(rig.now, true, true));
    rig.physical.FailSendAt(1);
    KM3_CHECK(!rig.Cycle());
    KM3_CHECK_EQ(rig.physical.Sent().size(), 1u);
    for (auto& axis : rig.axes) {
        const auto state = axis->Snapshot(rig.now);
        KM3_CHECK_EQ(state.phase, driver::Phase::Unknown);
        KM3_CHECK(state.disable_admitted);
        KM3_CHECK_EQ(state.tx_count, 1u);
    }
    KM3_CHECK(rig.slots.Uncertain());
    KM3_CHECK_EQ(rig.physical.Sent().size(), 1u);
}
KM3_TEST(group_boundary_prevents_late_cancel_from_splitting_same_frame_admission) {
    Rig rig;
    std::atomic<bool> cancel{false};
    for (auto& axis : rig.axes) KM3_REQUIRE(axis->EnableWithCapture(rig.now, true, true, &cancel));
    KM3_REQUIRE(rig.Cycle(10000, false, &cancel));
    KM3_CHECK_EQ(rig.physical.Sent().size(), 1u);
    for (auto& axis : rig.axes) {
        const auto state = axis->Snapshot(rig.now);
        KM3_CHECK(state.disable_admitted);
        KM3_CHECK_EQ(state.tx_count, 1u);
    }
    KM3_CHECK(!rig.Cycle());
    for (unsigned i = 1; i <= 6; ++i) KM3_CHECK_EQ(Specials(rig.physical.Sent(), i, 0xFC), 0u);
}
KM3_TEST(range_accepts_stationary_background_hold_but_rejects_motion_specials_and_prepared) {
    Rig rig;
    KM3_REQUIRE(rig.Enable());
    for (unsigned i = 0; i < 45; ++i) KM3_REQUIRE(rig.Cycle());
    auto& axis = *rig.axes[0];
    auto state = axis.Snapshot(rig.now);
    KM3_REQUIRE(state.stationary_observed && state.holding);
    KM3_REQUIRE(state.host_action_active && state.pending_msgid != 0);  // Background HOLD reply.
    KM3_REQUIRE(axis.SetRange(-5, 5, rig.now));
    KM3_CHECK_EQ(axis.Configuration().lift.deg.range_min, -5);
    KM3_CHECK_EQ(axis.Configuration().lift.deg.range_max, 5);
    KM3_CHECK(!axis.SetRange(1, 2, rig.now));  // Must include current position.
    KM3_REQUIRE(axis.SetTargetDeg(1, rig.now));
    KM3_CHECK(!axis.SetRange(-6, 6, rig.now));
    KM3_REQUIRE(axis.Stop(rig.now));
    KM3_REQUIRE(rig.Cycle(1000));  // Consume HOLD reply without sending another period.
    KM3_REQUIRE(axis.Enable(rig.now));
    KM3_CHECK(!axis.SetRange(-6, 6, rig.now));  // Queued FC.
    KM3_REQUIRE(axis.Stop(rig.now));
    KM3_REQUIRE(axis.Disable(rig.now, true, true));
    KM3_CHECK(!axis.SetRange(-6, 6, rig.now));  // Queued FD.
    KM3_REQUIRE(axis.Stop(rig.now));
    p65::PreparedTransmission tx;
    rig.now += 10000;
    KM3_REQUIRE(axis.PrepareTick(rig.now, rig.slots.NextMsgid(), &tx));
    KM3_REQUIRE(tx.token != 0);
    KM3_CHECK(!axis.SetRange(-6, 6, rig.now));  // Prepared ordinary HOLD.
    KM3_REQUIRE(axis.CancelPrepared(tx.token));
    KM3_REQUIRE(axis.Disable(rig.now, true, true));
    KM3_REQUIRE(rig.Cycle(1000));
    KM3_REQUIRE(rig.Cycle(1000));
    KM3_REQUIRE(axis.MechanicalZero(rig.now, true, true));
    KM3_CHECK(!axis.SetRange(-6, 6, rig.now));  // Queued EF.
}
KM3_TEST(cached_ramp_cannot_be_carried_after_owner_timeout_while_other_joint_sends) {
    Rig rig;
    KM3_REQUIRE(rig.Enable());
    KM3_REQUIRE(rig.Cycle(1000));
    KM3_REQUIRE(rig.axes[0]->SetTargetDeg(5, rig.now));
    rig.physical.DropReplies(1);
    KM3_REQUIRE(rig.Cycle(10000));
    const auto moving = rig.axes[0]->Snapshot(rig.now);
    KM3_REQUIRE(moving.trajectory_active && moving.pending_msgid != 0);
    const auto sent = rig.physical.Sent().size();
    KM3_REQUIRE(rig.Cycle(1000));  // Other joints consume HOLD replies before A's deadline.
    KM3_CHECK_EQ(rig.Cycle(29000).code(), ErrorCode::ECommandTimeout);
    KM3_CHECK_EQ(rig.axes[0]->Snapshot(rig.now).phase, driver::Phase::Unknown);
    KM3_REQUIRE(rig.axes[1]->Disable(rig.now, true, true));
    KM3_CHECK(!rig.Cycle(1000));
    KM3_CHECK_EQ(rig.physical.Sent().size(), sent);
    KM3_CHECK_EQ(rig.axes[0]->Snapshot(rig.now).matched_reply_count, moving.matched_reply_count);
}

KM3_TEST(shared_mid_still_respects_each_controller_fixed_deadline) {
    Rig rig({20000, 30000, 30000, 30000, 30000, 30000});
    KM3_REQUIRE(rig.Enable());
    const auto first = rig.axes[0]->Snapshot(rig.now);
    const auto second = rig.axes[1]->Snapshot(rig.now);
    KM3_REQUIRE(first.pending_msgid == second.pending_msgid && first.pending_msgid != 0);
    rig.now += 20000;
    KM3_REQUIRE(rig.bus.Pump());
    p65::PreparedTransmission tx;
    KM3_CHECK_EQ(rig.axes[0]->PrepareTick(rig.now, rig.slots.NextMsgid(), &tx).code(),
                 ErrorCode::ECommandTimeout);
    KM3_CHECK_EQ(tx.token, 0u);
    const auto expired = rig.axes[0]->Snapshot(rig.now);
    KM3_CHECK_EQ(expired.phase, driver::Phase::Unknown);
    KM3_CHECK_EQ(expired.matched_reply_count, first.matched_reply_count);
    KM3_CHECK_EQ(expired.feedback_mono_us, first.feedback_mono_us);
    KM3_REQUIRE(rig.axes[1]->PrepareTick(rig.now, rig.slots.NextMsgid(), &tx));
    const auto accepted = rig.axes[1]->Snapshot(rig.now);
    KM3_CHECK_EQ(accepted.phase, driver::Phase::Confirmed);
    KM3_CHECK_EQ(accepted.matched_reply_count, second.matched_reply_count + 1);
    KM3_CHECK_EQ(accepted.feedback_mono_us, rig.now);
    KM3_REQUIRE(tx.token != 0);
    KM3_REQUIRE(rig.axes[1]->CancelPrepared(tx.token));
}
KM3_TEST(healthy_pending_hold_can_carry_before_deadline_but_final_boundary_rechecks_all_members) {
    Rig rig;
    KM3_REQUIRE(rig.Enable());
    const auto sent_at = rig.now;
    const auto sent = rig.physical.Sent().size();
    KM3_REQUIRE(rig.bus.Pump());
    p65::PreparedTransmission tx;
    // Only this member consumes its HOLD reply; other members remain pending.
    KM3_REQUIRE(rig.axes[0]->PrepareTick(sent_at + 1, rig.slots.NextMsgid(), &tx));
    KM3_REQUIRE(!tx.token);
    KM3_REQUIRE(rig.axes[0]->Disable(sent_at + 1, true, true));
    KM3_REQUIRE(rig.axes[0]->PrepareTick(sent_at + 1, rig.slots.NextMsgid(), &tx));
    KM3_REQUIRE(tx.token != 0);
    MultiP65Candidate candidate{tx.joint_id, tx.token, tx.frame};
    KM3_CHECK(!rig.slots.Build(&candidate, 1));  // Legacy cache is not authorization.
    std::array<p65::CarryPermit, 6> permits{};
    for (unsigned i = 0; i < 6; ++i) permits[i] = rig.axes[i]->CarryAuthorization(sent_at + 29999);
    for (unsigned i = 1; i < 6; ++i) KM3_CHECK(permits[i].allowed);
    auto batch = rig.slots.Build(&candidate, 1, permits);
    KM3_REQUIRE(batch);
    KM3_REQUIRE(rig.slots.ValidateCarry(batch.value(), permits));
    const auto old = rig.physical.Sent().back();
    for (unsigned i = 1; i < 6; ++i) {
        const auto offset = 2 + 10 * i;
        KM3_CHECK(std::memcmp(old.data.data() + offset, batch.value().frame.data.data() + offset,
                              10) == 0);
    }
    for (unsigned i = 0; i < 6; ++i) permits[i] = rig.axes[i]->CarryAuthorization(sent_at + 30000);
    KM3_CHECK_EQ(rig.slots.ValidateCarry(batch.value(), permits).code(), ErrorCode::EDeviceBusy);
    KM3_REQUIRE(rig.slots.Cancel(batch.value()));
    KM3_REQUIRE(rig.axes[0]->CancelPrepared(tx.token));
    KM3_CHECK_EQ(rig.physical.Sent().size(), sent);
    for (unsigned i = 1; i < 6; ++i) {
        KM3_CHECK_EQ(rig.axes[i]->Snapshot(sent_at + 30000).phase, driver::Phase::Sent);
        KM3_CHECK_EQ(rig.axes[i]->Snapshot(sent_at + 30000).matched_reply_count, 0u);
    }
}

KM3_TEST(strict_zero_readback_restores_only_disabled_neutral_carry_without_stalling_other_hold) {
    Rig rig;
    KM3_REQUIRE(rig.Acquire());
    for (unsigned i : {0u, 3u}) KM3_REQUIRE(rig.axes[i]->Enable(rig.now));
    KM3_REQUIRE(rig.Cycle());
    KM3_REQUIRE(rig.Cycle());
    KM3_REQUIRE(rig.Cycle(1000));
    KM3_REQUIRE(rig.axes[0]->Snapshot(rig.now).enabled);
    KM3_REQUIRE(rig.axes[3]->Snapshot(rig.now).enabled);
    KM3_REQUIRE(rig.axes[0]->MechanicalZeroWithCapture(rig.now, true, true));
    KM3_REQUIRE(rig.Cycle(1000));  // Own FD, still carry the other enabled HOLD.
    KM3_REQUIRE(rig.Cycle(1000));  // New disabled observation admits strict EF.
    KM3_REQUIRE(rig.Cycle(1000));  // Strict healthy zero readback; no FC/HOLD on this axis.
    const auto zero = rig.axes[0]->Snapshot(rig.now);
    KM3_REQUIRE(zero.zero_operation.zero_readback_confirmed);
    KM3_REQUIRE(zero.zero_operation.phase == driver::Phase::Confirmed);
    KM3_REQUIRE(!zero.enabled && !zero.host_action_active);
    const auto other_matched = rig.axes[3]->Snapshot(rig.now).matched_reply_count;
    // Manual delay after m15 must not stop another powered member's HOLD.
    for (unsigned i = 0; i < 55; ++i) KM3_REQUIRE(rig.Cycle());
    const auto disabled = rig.axes[0]->Snapshot(rig.now);
    const auto held = rig.axes[3]->Snapshot(rig.now);
    KM3_CHECK(!disabled.fresh && !disabled.stationary_observed);
    KM3_CHECK_EQ(disabled.feedback_mono_us, zero.feedback_mono_us);
    KM3_CHECK_EQ(disabled.matched_reply_count, zero.matched_reply_count);
    KM3_CHECK_EQ(disabled.zero_operation.phase, driver::Phase::Confirmed);
    KM3_CHECK(held.enabled && held.fresh && held.holding && !held.safety_latched);
    KM3_CHECK(held.matched_reply_count > other_matched + 40);
    const auto* neutral = rig.physical.Sent().back().data.data() + 2;
    const auto expected = p65::Encode(1, 1, {}).value();
    KM3_CHECK(std::memcmp(neutral, expected.data.data() + 2, 10) == 0);
    KM3_REQUIRE(rig.axes[0]->EnableWithCapture(rig.now, true, true));
    for (unsigned i = 0; i < 5; ++i) KM3_REQUIRE(rig.Cycle());
    const auto enabled = rig.axes[0]->Snapshot(rig.now);
    KM3_CHECK(enabled.enabled && enabled.fresh && enabled.holding && !enabled.safety_latched);
    KM3_CHECK(rig.axes[3]->Snapshot(rig.now).fresh);
}

KM3_TEST(p65_tuning_changes_next_wire_gains_without_target_or_implicit_action) {
    Rig rig;
    KM3_REQUIRE(rig.Enable());
    for (unsigned i = 0; i < 50; ++i) KM3_REQUIRE(rig.Cycle());
    auto& axis = *rig.axes[0];
    const auto before = axis.Snapshot(rig.now);
    KM3_REQUIRE(before.stationary_observed);
    const auto sent = rig.physical.Sent().size();
    KM3_REQUIRE(axis.SetTuning(10, 0.2, 2.1, rig.now));
    const auto after = axis.Snapshot(rig.now);
    KM3_CHECK_EQ(rig.physical.Sent().size(), sent);
    KM3_CHECK_EQ(after.target_deg, before.target_deg);
    KM3_CHECK_EQ(after.goal_deg, before.goal_deg);
    KM3_CHECK_EQ(after.native_target_sent, before.native_target_sent);
    KM3_CHECK_EQ(after.pending_msgid, before.pending_msgid);
    KM3_CHECK_EQ(after.enabled, before.enabled);
    KM3_CHECK_EQ(axis.Configuration().kp, 10);
    KM3_CHECK_EQ(axis.Configuration().kd, 0.2);
    KM3_REQUIRE(rig.Cycle());
    const auto expected = p65::Encode(1, 1, {0, 0, 10, 0.2, 0}).value();
    const auto& actual = rig.physical.Sent().back();
    KM3_CHECK(std::memcmp(actual.data.data() + 6, expected.data.data() + 6, 4) == 0);
    KM3_CHECK(std::memcmp(actual.data.data() + 2, expected.data.data() + 2, 2) == 0);
    KM3_CHECK_EQ(Specials(rig.physical.Sent(), 1, 0xFC), 1u);
    KM3_CHECK_EQ(Specials(rig.physical.Sent(), 1, 0xFD), 1u);
    KM3_CHECK_EQ(Specials(rig.physical.Sent(), 1, 0xEF), 0u);
    // Historical high gain rejection and new gain acceptance share exactly the
    // same final native target. There is no step trajectory or speed setting.
    KM3_REQUIRE(axis.SetTuning(500, 0.2, 2.1, rig.now));
    KM3_CHECK(!axis.ReviewTargetDeg(10, rig.now));
    KM3_CHECK_EQ(axis.Snapshot(rig.now).native_rejection_reason, 1u);
    KM3_CHECK(std::abs(axis.Snapshot(rig.now).final_predicted_nm) > 87);
    KM3_REQUIRE(axis.SetTuning(10, 0.2, 2.1, rig.now));
    KM3_REQUIRE(axis.ReviewTargetDeg(10, rig.now));
    KM3_CHECK(std::abs(axis.Snapshot(rig.now).final_predicted_nm) < 2.1);
    KM3_CHECK_EQ(axis.Snapshot(rig.now).target_deg, before.target_deg);
    KM3_REQUIRE(axis.SetTargetDeg(10, rig.now));
    KM3_CHECK(!axis.SetTuning(9, 0.3, 2.1, rig.now));
    KM3_CHECK_EQ(axis.Configuration().kp, 10);
}

KM3_TEST(p65_tuning_invalid_stale_and_prepared_requests_are_atomic) {
    Rig rig;
    KM3_REQUIRE(rig.Enable());
    for (unsigned i = 0; i < 50; ++i) KM3_REQUIRE(rig.Cycle());
    auto& axis = *rig.axes[0];
    const auto sent = rig.physical.Sent().size();
    for (const double invalid : {0.0, -1.0, std::numeric_limits<double>::infinity(),
                                 std::numeric_limits<double>::quiet_NaN()}) {
        KM3_CHECK(!axis.SetTuning(invalid, 0.2, 2.1, rig.now));
        KM3_CHECK(!axis.SetTuning(10, invalid, 2.1, rig.now));
        KM3_CHECK(!axis.SetTuning(10, 0.2, invalid, rig.now));
    }
    KM3_CHECK(!axis.SetTuning(501, 0.2, 2.1, rig.now));
    KM3_CHECK(!axis.SetTuning(10, 5.01, 2.1, rig.now));
    KM3_CHECK(!axis.SetTuning(10, 0.2, 100.01, rig.now));
    KM3_CHECK(!axis.SetTuning(10, 0.2, 2.1, rig.now + 100001));
    KM3_CHECK_EQ(axis.Configuration().kp, 3);
    KM3_CHECK_EQ(axis.Configuration().kd, 1);
    KM3_CHECK_EQ(rig.physical.Sent().size(), sent);
    KM3_REQUIRE(rig.bus.Pump());
    p65::PreparedTransmission tx;
    KM3_REQUIRE(axis.PrepareTick(rig.now + 10000, rig.slots.NextMsgid(), &tx));
    KM3_REQUIRE(tx.token != 0);
    KM3_CHECK(!axis.SetTuning(10, 0.2, 2.1, rig.now + 10000));
    KM3_REQUIRE(axis.CancelPrepared(tx.token));
    KM3_CHECK_EQ(axis.Configuration().kp, 3);
}

KM3_TEST(p65_tuning_disabled_restore_keeps_aged_own_fd_evidence_without_refresh_or_actions) {
    Rig rig;
    KM3_CHECK(!rig.axes[0]->SetTuning(10, 0.2, 2.1, rig.now));
    KM3_REQUIRE(rig.Acquire());
    const auto before = rig.axes[0]->Snapshot(rig.now);
    KM3_REQUIRE(before.fresh && !before.enabled && !before.stationary_observed);
    const auto sent = rig.physical.Sent().size();
    KM3_REQUIRE(rig.axes[0]->SetTuning(10, 0.2, 2.1, rig.now));
    KM3_CHECK_EQ(rig.physical.Sent().size(), sent);
    KM3_CHECK_EQ(rig.axes[0]->Snapshot(rig.now).target_deg, before.target_deg);
    KM3_CHECK(!rig.axes[0]->Snapshot(rig.now).enabled);
    const auto later = rig.now + 21000000;
    const auto stale = rig.axes[0]->Snapshot(later);
    KM3_REQUIRE(!stale.fresh && rig.axes[0]->CarryAuthorization(later).allowed);
    KM3_REQUIRE(rig.axes[0]->SetTuning(20, 0.3, 3, later));
    KM3_CHECK_EQ(rig.axes[0]->Configuration().kp, 20);
    KM3_CHECK_EQ(rig.axes[0]->Configuration().kd, 0.3);
    KM3_CHECK_EQ(rig.axes[0]->Configuration().torque_limit_nm, 3);
    const auto after = rig.axes[0]->Snapshot(later);
    KM3_CHECK_EQ(rig.physical.Sent().size(), sent);
    KM3_CHECK_EQ(after.target_deg, stale.target_deg);
    KM3_CHECK_EQ(after.goal_deg, stale.goal_deg);
    KM3_CHECK_EQ(after.feedback_mono_us, stale.feedback_mono_us);
    KM3_CHECK_EQ(after.sample_seq, stale.sample_seq);
    KM3_CHECK_EQ(after.disable_admitted, stale.disable_admitted);
    KM3_CHECK(!after.fresh && !after.enabled && !after.stationary_observed);
    KM3_CHECK(rig.axes[0]->CarryAuthorization(later).allowed);
    KM3_CHECK(!rig.axes[0]->Enable(later));
    KM3_CHECK(!rig.axes[0]->ReviewTargetDeg(1, later));
    KM3_CHECK_EQ(rig.physical.Sent().size(), sent);
}

KM3_TEST(p65_tuning_new_gains_revalidate_existing_hold_residual_and_measured_torque) {
    Rig rig;
    KM3_REQUIRE(rig.Enable());
    rig.physical.DropReplies(1);
    const auto encoded = p65::Encode(1, 1, {p65::DegToRad(1), 0, 0, 0, 0.3}).value();
    for (unsigned i = 0; i < 50; ++i) {
        CanFrame feedback;
        feedback.id = 1;
        feedback.fd = feedback.bitrate_switch = true;
        feedback.dlc = 12;
        const auto mid = rig.axes[0]->Snapshot(rig.now).pending_msgid;
        KM3_REQUIRE(mid != 0);
        feedback.data[0] = mid & 0xFF;
        feedback.data[1] = mid >> 8;
        std::copy_n(encoded.data.begin() + 2, 4, feedback.data.begin() + 2);
        std::copy_n(encoded.data.begin() + 10, 2, feedback.data.begin() + 6);
        feedback.data[9] = 1;
        rig.physical.Inject(feedback);
        KM3_REQUIRE(rig.Cycle());
    }
    auto& axis = *rig.axes[0];
    const auto before = axis.Snapshot(rig.now);
    KM3_REQUIRE(before.stationary_observed);
    const auto sent = rig.physical.Sent().size();
    KM3_CHECK(!axis.SetTuning(500, 0.2, 2.1, rig.now));  // New HOLD predicts >8 N·m.
    KM3_CHECK(!axis.SetTuning(3, 1, 0.1, rig.now));      // Measured ~0.3 N·m.
    KM3_CHECK_EQ(axis.Configuration().kp, 3);
    KM3_CHECK_EQ(axis.Configuration().kd, 1);
    KM3_CHECK_EQ(axis.Configuration().torque_limit_nm, 2.1);
    KM3_CHECK_EQ(axis.Snapshot(rig.now).target_deg, before.target_deg);
    KM3_CHECK_EQ(axis.Snapshot(rig.now).error, before.error);
    KM3_CHECK_EQ(rig.physical.Sent().size(), sent);
}

KM3_TEST(p65_positive_gains_reject_encoded_zero_and_accept_exact_rounding_boundary) {
    const double kp_boundary = p65::kKpMax / (2 * 65535.0);
    const double kd_boundary = p65::kKdMax / (2 * 65535.0);
    const double kp_zero = kp_boundary * 0.99;
    const double kd_zero = kd_boundary * 0.99;
    KM3_CHECK(!p65::PositiveControlGains(kp_zero, 0.2));
    KM3_CHECK(!p65::PositiveControlGains(10, kd_zero));
    KM3_CHECK(p65::PositiveControlGains(kp_boundary, kd_boundary));
    const auto encoded = p65::Encode(1, 1, {0, 0, kp_boundary, kd_boundary, 0}).value();
    KM3_CHECK_EQ(encoded.data[6], 1);
    KM3_CHECK_EQ(encoded.data[7], 0);
    KM3_CHECK_EQ(encoded.data[8], 1);
    KM3_CHECK_EQ(encoded.data[9], 0);
    Rig rig;
    auto config = rig.axes[0]->Configuration();
    config.kp = kp_zero;
    p65::Controller tiny_kp(*rig.endpoints[0], config);
    KM3_CHECK(!tiny_kp.IsConfigured());
    config.kp = 10;
    config.kd = kd_zero;
    p65::Controller tiny_kd(*rig.endpoints[0], config);
    KM3_CHECK(!tiny_kd.IsConfigured());
    config.kp = kp_boundary;
    config.kd = kd_boundary;
    p65::Controller boundary(*rig.endpoints[0], config);
    KM3_CHECK(boundary.IsConfigured());
    KM3_CHECK(rig.physical.Sent().empty());
    KM3_REQUIRE(rig.Acquire());
    const auto sent = rig.physical.Sent().size();
    const auto before = rig.axes[0]->Snapshot(rig.now);
    KM3_CHECK(!rig.axes[0]->SetTuning(kp_zero, 0.2, 2.1, rig.now));
    KM3_CHECK(!rig.axes[0]->SetTuning(10, kd_zero, 2.1, rig.now));
    KM3_CHECK_EQ(rig.axes[0]->Configuration().kp, 3);
    KM3_CHECK_EQ(rig.axes[0]->Configuration().kd, 1);
    KM3_CHECK_EQ(rig.axes[0]->Snapshot(rig.now).target_deg, before.target_deg);
    KM3_CHECK_EQ(rig.physical.Sent().size(), sent);
    KM3_REQUIRE(rig.axes[0]->SetTuning(kp_boundary, kd_boundary, 2.1, rig.now));
    KM3_CHECK_EQ(rig.axes[0]->Configuration().kp, kp_boundary);
    KM3_CHECK_EQ(rig.axes[0]->Configuration().kd, kd_boundary);
    KM3_CHECK_EQ(rig.physical.Sent().size(), sent);
}

KM3_TEST(global_stop_preserves_stale_explicitly_disabled_neutral_carry_for_other_hold) {
    Rig rig;
    KM3_REQUIRE(rig.Acquire());
    KM3_REQUIRE(rig.axes[0]->Enable(rig.now));
    KM3_REQUIRE(rig.Cycle());
    KM3_REQUIRE(rig.Cycle());
    for (unsigned i = 0; i < 2100; ++i) KM3_REQUIRE(rig.Cycle());
    KM3_REQUIRE(rig.axes[0]->Snapshot(rig.now).fresh);
    for (unsigned i = 1; i < 6; ++i) {
        KM3_REQUIRE(!rig.axes[i]->Snapshot(rig.now).fresh);
        KM3_REQUIRE(rig.axes[i]->CarryAuthorization(rig.now).allowed);
    }
    const auto fc = Specials(rig.physical.Sent(), 1, 0xFC);
    const auto fd = Specials(rig.physical.Sent(), 1, 0xFD);
    KM3_REQUIRE(rig.axes[0]->Stop(rig.now));
    for (unsigned i = 1; i < 6; ++i) {
        // Stale state cannot confirm a physical Stop; it also cannot erase the
        // existing own-FD neutral permit and strand another joint's HOLD.
        KM3_CHECK(!rig.axes[i]->Stop(rig.now));
        KM3_CHECK(rig.axes[i]->CarryAuthorization(rig.now).allowed);
        KM3_CHECK(!rig.axes[i]->Snapshot(rig.now).fresh);
        KM3_CHECK(!rig.axes[i]->Snapshot(rig.now).safety_latched);
        KM3_CHECK_EQ(rig.axes[i]->Snapshot(rig.now).error, ErrorCode::Ok);
    }
    const auto matched = rig.axes[0]->Snapshot(rig.now).matched_reply_count;
    for (unsigned i = 0; i < 30; ++i) KM3_REQUIRE(rig.Cycle());
    const auto held = rig.axes[0]->Snapshot(rig.now);
    KM3_CHECK(held.fresh && held.enabled && held.holding && !held.safety_latched);
    KM3_CHECK(held.matched_reply_count >= matched + 29);
    KM3_CHECK_EQ(Specials(rig.physical.Sent(), 1, 0xFC), fc);
    KM3_CHECK_EQ(Specials(rig.physical.Sent(), 1, 0xFD), fd);
    KM3_REQUIRE(rig.axes[0]->ReviewTargetDeg(1, rig.now));
}

KM3_TEST(stale_stop_does_not_create_disabled_carry_or_restore_faulted_uncertain_enable_state) {
    {
        Rig rig;
        CanFrame unsolicited;
        unsolicited.id = 1;
        unsolicited.fd = unsolicited.bitrate_switch = true;
        unsolicited.dlc = 12;
        unsolicited.data[3] = unsolicited.data[5] = unsolicited.data[7] = 0x80;
        rig.physical.Inject(unsolicited);
        KM3_REQUIRE(rig.bus.Pump());
        p65::PreparedTransmission tx;
        KM3_REQUIRE(rig.axes[0]->PrepareTick(rig.now, rig.slots.NextMsgid(), &tx));
        KM3_REQUIRE(rig.axes[0]->Snapshot(rig.now).fresh);
        KM3_CHECK(!rig.axes[0]->CarryAuthorization(rig.now).allowed);
        KM3_CHECK(!rig.axes[0]->SetTuning(10, 0.2, 2.1, rig.now));
        KM3_CHECK(!rig.axes[0]->SetTuning(10, 0.2, 2.1, rig.now + 21000000));
        KM3_CHECK(!rig.axes[0]->Stop(rig.now + 21000000));
        KM3_CHECK(!rig.axes[0]->CarryAuthorization(rig.now + 21000000).allowed);
    }
    {
        Rig rig;
        KM3_REQUIRE(rig.Acquire());
        rig.physical.FaultNode(1);
        KM3_REQUIRE(rig.bus.Pump());
        p65::PreparedTransmission tx;
        (void)rig.axes[0]->PrepareTick(rig.now + 1, rig.slots.NextMsgid(), &tx);
        KM3_CHECK(!rig.axes[0]->SetTuning(10, 0.2, 2.1, rig.now + 21000000));
        KM3_CHECK(!rig.axes[0]->Stop(rig.now + 21000000));
        KM3_CHECK(!rig.axes[0]->CarryAuthorization(rig.now + 21000000).allowed);
        KM3_CHECK(rig.axes[0]->Snapshot(rig.now + 21000000).safety_latched);
    }
    {
        Rig rig;
        rig.physical.FailSendAt(1);
        KM3_CHECK(!rig.Acquire());
        KM3_CHECK(!rig.axes[0]->SetTuning(10, 0.2, 2.1, rig.now + 21000000));
        KM3_CHECK(!rig.axes[0]->Stop(rig.now + 21000000));
        KM3_CHECK(!rig.axes[0]->CarryAuthorization(rig.now + 21000000).allowed);
    }
    {
        Rig rig;
        KM3_REQUIRE(rig.Acquire());
        KM3_REQUIRE(rig.axes[0]->Enable(rig.now));
        KM3_REQUIRE(rig.Cycle());
        KM3_CHECK(rig.axes[0]->Snapshot(rig.now).pending_msgid != 0);
        KM3_CHECK(!rig.axes[0]->SetTuning(10, 0.2, 2.1, rig.now));
        (void)rig.axes[0]->Stop(rig.now);
        KM3_CHECK(!rig.axes[0]->CarryAuthorization(rig.now).allowed);
    }
}

KM3_TEST(host_step_carry_repeats_only_last_admitted_reference_without_advancing_credit) {
    Rig rig({}, true);
    KM3_REQUIRE(rig.Enable());
    for (unsigned i = 0; i < 50; ++i) KM3_REQUIRE(rig.Cycle());
    KM3_REQUIRE(rig.bus.Pump());
    ++rig.now;
    for (auto& axis : rig.axes) {
        p65::PreparedTransmission tx;
        KM3_REQUIRE(axis->PrepareTick(rig.now, rig.slots.NextMsgid(), &tx));
        KM3_REQUIRE(!tx.token);
    }
    auto& step = *rig.axes[0];
    KM3_REQUIRE(step.SetMotionMode(p65::MotionMode::HostStep, p65::RadToDeg(.1),
                                  p65::RadToDeg(.001), rig.now));
    KM3_REQUIRE(step.SetTargetDeg(p65::RadToDeg(.01), rig.now));
    KM3_REQUIRE(rig.Cycle());
    const auto admitted = step.Snapshot(rig.now);
    KM3_CHECK_EQ(rig.physical.Sent().back().data[2], 2u);
    KM3_REQUIRE(rig.bus.Pump());
    // Drain step's ACK at a subperiod boundary, then prepare only axis2.
    p65::PreparedTransmission tx;
    KM3_REQUIRE(step.PrepareTick(rig.now + 1, rig.slots.NextMsgid(), &tx));
    KM3_REQUIRE(!tx.token);
    rig.now += 10000;
    KM3_REQUIRE(rig.axes[1]->PrepareTick(rig.now, rig.slots.NextMsgid(), &tx));
    KM3_REQUIRE(tx.token);
    const MultiP65Candidate candidate{2, tx.token, tx.frame};
    std::array<p65::CarryPermit, 6> permits;
    for (unsigned i = 0; i < 6; ++i) permits[i] = rig.axes[i]->CarryAuthorization(rig.now);
    auto batch = rig.slots.Build(&candidate, 1, permits);
    KM3_REQUIRE(batch);
    KM3_REQUIRE(rig.slots.ValidateCarry(batch.value(), permits));
    const std::array<std::uint8_t, 10> expected =
        {2, 0x80, 0, 0x80, 0x89, 1, 0x33, 0x33, 0, 0x80};
    KM3_CHECK(std::equal(expected.begin(), expected.end(), batch.value().frame.data.begin() + 2));
    KM3_REQUIRE(rig.axes[1]->AdmitPrepared(tx.token, rig.now));
    const auto sent = rig.physical.Send(batch.value().frame);
    KM3_REQUIRE(rig.axes[1]->CompletePrepared(tx.token, sent));
    KM3_REQUIRE(rig.slots.Complete(batch.value(), sent));
    KM3_CHECK_EQ(step.Snapshot(rig.now).target_deg, admitted.target_deg);
    KM3_CHECK_EQ(step.Snapshot(rig.now).tx_count, admitted.tx_count);
    KM3_CHECK(!step.Snapshot(rig.now).reference_complete);
    KM3_REQUIRE(rig.Cycle());
    KM3_CHECK_EQ(rig.physical.Sent().back().data[2], 4u);
}
KM3_TEST_MAIN()
