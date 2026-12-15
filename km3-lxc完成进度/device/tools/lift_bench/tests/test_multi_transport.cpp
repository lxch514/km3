#include "multi_bus.hpp"
#include "multi_mock_can.hpp"
#include "multi_p65.hpp"
#include "pmp4010_linear.hpp"
#include "test_harness.hpp"
#include <algorithm>

using namespace km3;
using namespace km3::lift_bench;
namespace p65 = km3::drivers::p65max_s;
namespace {
CanFrame Feedback(unsigned joint, bool enabled = false) {
    CanFrame frame;
    frame.id = joint;
    frame.fd = true;
    frame.dlc = 12;
    frame.data[3] = frame.data[5] = frame.data[7] = 0x80;
    frame.data[9] = enabled ? 1 : 0;
    return frame;
}
MultiP65Candidate Normal(unsigned joint, unsigned mid, double position) {
    MultiP65Candidate c;
    c.joint_id = joint;
    c.token = joint;
    c.frame = p65::Encode(joint, mid, {position, 0, 3, 1, 0}).value();
    return c;
}

p65::CarryPermit OwnerPermit(unsigned joint, double position, bool enabled = true) {
    MultiMockCan physical(true, {static_cast<std::uint8_t>(joint)});
    physical.Silent();
    (void)physical.Open();
    p65::Config config;
    config.joint_id = joint;
    config.lift.present = config.lift.deg.present = true;
    config.lift.reduction_ratio = 1;
    config.lift.direction = 1;
    config.lift.deg.range_min = -30;
    config.lift.deg.range_max = 30;
    config.lift.deg.tolerance = .1;
    p65::Controller owner(physical, config);
    if (!owner.Disable(1000, true, true) || !owner.Tick(1000) || !owner.Tick(2000))
        return {};
    if (enabled) {
        if (!owner.Enable(2000) || !owner.Tick(2000))
            return {};
        // A real Controller consumes explicit healthy enabled readback at this
        // position and constructs its current HOLD; the slot cache alone cannot.
        auto observation = Feedback(joint, true);
        observation.data[0] = physical.Sent().back().data[0];
        observation.data[1] = physical.Sent().back().data[1];
        const auto normal = Normal(joint, 1, position).frame;
        const auto offset = 2 + 10 * (joint - 1);
        observation.data[2] = normal.data[offset];
        observation.data[3] = normal.data[offset + 1];
        physical.Inject(observation);
        if (!owner.Tick(3000))
            return {};
    }
    return owner.CarryAuthorization(3001);
}
}  // namespace
KM3_TEST(eight_nodes_reuse_linear_sessions_without_cross_talk) {
    MultiMockCan physical(false, {1, 2, 3, 4, 5, 6, 7, 8});
    KM3_REQUIRE(physical.Open());
    MultiNodeBus bus(physical);
    std::array<std::unique_ptr<ICanDevice>, 8> endpoints;
    std::array<std::unique_ptr<pmp4010::LinearSession>, 8> axes;
    for (unsigned i = 0; i < 8; ++i) {
        endpoints[i] = bus.Endpoint(i + 1);
        pmp4010::LinearConfig config;
        config.node_id = i + 1;
        axes[i] = std::make_unique<pmp4010::LinearSession>(*endpoints[i], config);
        KM3_REQUIRE(axes[i]->Open());
        KM3_CHECK(!axes[i]->Snapshot().enabled);
    }
    const auto read_only_count = physical.Sent().size();
    for (const auto& frame : physical.Sent()) KM3_CHECK_EQ(frame.data[0], 0x40);
    for (unsigned i = 0; i < 8; ++i) {
        KM3_REQUIRE(axes[i]->Enable());
        auto review = axes[i]->Review((i + 1) * 0.1, false, 0.2);
        KM3_REQUIRE(review);
        KM3_REQUIRE(axes[i]->Execute(review.value()));
        KM3_CHECK(!axes[i]->Execute(review.value()));
    }
    KM3_CHECK(physical.Sent().size() > read_only_count);
    SleepUntilMonotonic(MonotonicUs() + 450000);
    for (unsigned i = 0; i < 8; ++i) {
        KM3_REQUIRE(axes[i]->Poll());
        KM3_CHECK(axes[i]->Snapshot().position_mm > 0);
        KM3_CHECK(!bus.Quarantined(i + 1));
    }
}
KM3_TEST(cross_node_heartbeat_and_reply_are_preserved) {
    MultiMockCan physical(false, {1, 7});
    KM3_REQUIRE(physical.Open());
    MultiNodeBus bus(physical);
    auto one = bus.Endpoint(1), seven = bus.Endpoint(7);
    CanFrame heartbeat;
    heartbeat.id = 0x707;
    heartbeat.dlc = 1;
    heartbeat.data[0] = 5;
    physical.Inject(heartbeat);
    KM3_CHECK_EQ(one->Receive(0).code(), ErrorCode::ECommandTimeout);
    KM3_CHECK_EQ(bus.Queued(7), 1u);
    auto retained = seven->Receive(0);
    KM3_REQUIRE(retained);
    KM3_CHECK_EQ(retained.value().id, 0x707u);
}
KM3_TEST(no_response_quarantines_only_that_node_and_survives_new_endpoint) {
    MultiMockCan physical(false, {1, 2});
    KM3_REQUIRE(physical.Open());
    physical.DropReplies(1);
    MultiNodeBus bus(physical);
    auto first = bus.Endpoint(1), second = bus.Endpoint(2);
    pmp4010::LinearConfig config;
    config.sdo_timeout_ms = 2;
    pmp4010::LinearSession bad(*first, config);
    KM3_CHECK(!bad.Open());
    KM3_CHECK(bus.Quarantined(1));
    const auto before = physical.Sent().size();
    auto recreated = bus.Endpoint(1);
    CanFrame request;
    request.id = 0x601;
    request.dlc = 8;
    request.data[0] = 0x40;
    KM3_CHECK(!recreated->Send(request));
    KM3_CHECK_EQ(physical.Sent().size(), before);
    config.node_id = 2;
    pmp4010::LinearSession good(*second, config);
    KM3_CHECK(good.Open());
    KM3_CHECK(!bus.Quarantined(2));
}
KM3_TEST(cross_node_queue_overflow_fails_closed) {
    MultiMockCan physical(false, {1, 7});
    KM3_REQUIRE(physical.Open());
    MultiNodeBus bus(physical);
    auto one = bus.Endpoint(1);
    CanFrame heartbeat;
    heartbeat.id = 0x707;
    heartbeat.dlc = 1;
    for (unsigned i = 0; i <= MultiNodeBus::kQueueCapacity; ++i) physical.Inject(heartbeat);
    KM3_CHECK_EQ(one->Receive(0).code(), ErrorCode::EDeviceBusy);
    KM3_CHECK_EQ(bus.Failure(), ErrorCode::EDeviceBusy);
}
KM3_TEST(six_joint_single_frame_and_hold_cache_no_neutral_overwrite) {
    MultiP65Slots slots(0x3F);
    std::array<MultiP65Candidate, 6> candidates;
    for (unsigned i = 0; i < 6; ++i) {
        KM3_REQUIRE(slots.Observe(Feedback(i + 1, true)));
        candidates[i] = Normal(i + 1, slots.NextMsgid(), (i + 1) * 0.01);
    }
    auto first = slots.Build(candidates.data(), candidates.size());
    KM3_REQUIRE(first);
    KM3_REQUIRE(slots.Complete(first.value(), Status::Ok()));
    const auto old = first.value().frame;
    auto changed = Normal(3, slots.NextMsgid(), 0.09);
    std::array<p65::CarryPermit, 6> permits{};
    for (unsigned i = 0; i < 6; ++i) {
        permits[i] = OwnerPermit(i + 1, (i + 1) * 0.01);
        KM3_REQUIRE(permits[i].allowed);
    }
    KM3_CHECK(!slots.Build(&changed, 1));  // Cache has no current owner authority.
    auto next = slots.Build(&changed, 1, permits);
    KM3_REQUIRE(next);
    for (unsigned i = 0; i < 6; ++i) {
        if (i == 2)
            continue;
        const auto offset = 2 + 10 * i;
        KM3_CHECK(std::equal(old.data.begin() + offset, old.data.begin() + offset + 10,
                             next.value().frame.data.begin() + offset));
    }
    KM3_REQUIRE(slots.Complete(next.value(), Status::Ok()));
}
KM3_TEST(special_not_repeated_and_unknown_enabled_blocks_batch) {
    MultiP65Slots slots(3);
    KM3_REQUIRE(slots.Observe(Feedback(1)));
    KM3_REQUIRE(slots.Observe(Feedback(2)));
    auto first = Normal(1, slots.NextMsgid(), 0);
    first.frame = p65::EncodeSpecial(1, slots.NextMsgid(), p65::Special::Enable).value();
    std::array<p65::CarryPermit, 6> permits{};
    permits[1] = OwnerPermit(2, 0, false);
    KM3_REQUIRE(permits[1].allowed);
    auto batch = slots.Build(&first, 1, permits);
    KM3_REQUIRE(batch);
    KM3_REQUIRE(slots.Complete(batch.value(), Status::Ok()));
    auto other = Normal(2, slots.NextMsgid(), 0);
    KM3_CHECK(!slots.Build(&other, 1));  // FC may have enabled joint1, no HOLD cache yet.
    KM3_REQUIRE(slots.Observe(Feedback(1, true)));
    KM3_CHECK(!slots.Build(&other, 1));
    MultiP65Candidate pair[]{Normal(1, slots.NextMsgid(), 0), other};
    batch = slots.Build(pair, 2);
    KM3_REQUIRE(batch);
    const auto* bytes = batch.value().frame.data.data() + 2;
    KM3_CHECK(!std::all_of(bytes, bytes + 9, [](auto b) { return b == 0xFF; }));
    KM3_REQUIRE(slots.Complete(batch.value(), Status::Ok()));
}
KM3_TEST(unknown_powered_joint_latches_invalid_working_set) {
    MultiP65Slots slots(1);
    KM3_CHECK(!slots.Observe(Feedback(4)));
    KM3_CHECK(slots.WorkingSetInvalid());
    auto candidate = Normal(1, slots.NextMsgid(), 0);
    KM3_CHECK(!slots.Build(&candidate, 1));
}
KM3_TEST(cancel_does_not_advance_msgid_send_failure_is_uncertain_no_retry) {
    MultiP65Slots slots(1);
    auto candidate = Normal(1, 1, 0);
    auto batch = slots.Build(&candidate, 1);
    KM3_REQUIRE(batch);
    KM3_REQUIRE(slots.Cancel(batch.value()));
    KM3_CHECK_EQ(slots.NextMsgid(), 1);
    batch = slots.Build(&candidate, 1);
    KM3_REQUIRE(batch);
    KM3_CHECK(!slots.Complete(batch.value(), Status(ErrorCode::EDeviceError)));
    KM3_CHECK(slots.Uncertain());
    KM3_CHECK_EQ(slots.NextMsgid(), 2);
    KM3_CHECK(!slots.Build(&candidate, 1));
    KM3_CHECK(!slots.Complete(batch.value(), Status::Ok()));
}
KM3_TEST_MAIN()
