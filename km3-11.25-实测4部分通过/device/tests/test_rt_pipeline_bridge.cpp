#include "km3/middleware/rt_bridge.hpp"
#include "test_harness.hpp"
using namespace km3;
using namespace km3::middleware;
KM3_TEST(watchdog_direct_relay_switch_resets_and_same_channel_does_not_renew) {
    RtBridge b(control::SafetyThresholds{});
    KM3_REQUIRE(b.ControlIntent(control::CommandChannel::Direct, true, 1000000));
    b.Step(1000000);
    b.RefreshHealth();
    KM3_CHECK(!b.WatchdogTripped());
    KM3_REQUIRE(b.ControlIntent(control::CommandChannel::Relay, false, 1400000));
    b.Step(1400000);
    b.RefreshHealth();
    b.Step(1600000);
    b.RefreshHealth();
    KM3_CHECK(!b.WatchdogTripped());
    KM3_REQUIRE(b.ControlIntent(control::CommandChannel::Relay, false, 4000000));
    b.Step(4000000);
    b.RefreshHealth();
    KM3_CHECK(!b.WatchdogTripped());
    b.Step(4400001);
    b.RefreshHealth();
    KM3_CHECK(b.WatchdogTripped());
    KM3_CHECK_EQ(b.WatchdogEpoch(), std::uint64_t{1});
    RtBridge c(control::SafetyThresholds{});
    KM3_REQUIRE(c.ControlIntent(control::CommandChannel::Relay, true, 1000000));
    c.Step(1000000);
    KM3_REQUIRE(c.ControlIntent(control::CommandChannel::Direct, false, 2000000));
    c.Step(2000000);
    c.Step(2500000);
    c.RefreshHealth();
    KM3_CHECK(!c.WatchdogTripped());
    c.Step(2500001);
    c.RefreshHealth();
    KM3_CHECK(c.WatchdogTripped());
}
KM3_TEST(decision_backpressure_does_not_consume_work_and_health_epochs_survive_saturation) {
    RtBridge b(control::SafetyThresholds{});
    RtWork work{};
    work.command.instance_id = 1;
    work.command.operation = driver::Operation::SetThrusterPercent;
    work.command.payload.kind = driver::PayloadKind::Percent;
    work.command.deadline_mono_us = 10000000;
    work.limits = {80, 1};
    for (unsigned i = 0; i < 64; ++i) {
        work.token = i;
        KM3_REQUIRE(b.Enqueue(work));
    }
    b.Step(1000000);
    for (unsigned i = 0; i < 64; ++i) {
        work.token = i + 64;
        KM3_REQUIRE(b.Enqueue(work));
    }
    b.Step(1000000);
    KM3_CHECK_EQ(b.QueuedCommands(), std::size_t{64});
    RtDecision decision{};
    for (unsigned i = 0; i < 64; ++i) KM3_REQUIRE(b.PopDecision(decision));
    b.Step(1000000);
    KM3_CHECK_EQ(b.QueuedCommands(), std::size_t{0});
    KM3_REQUIRE(b.ControlIntent(control::CommandChannel::Direct, true, 1000000));
    b.Step(1000000);
    for (unsigned i = 0; i < 70; ++i) b.Step(1000001 + i);
    b.Step(1500001);
    b.RefreshHealth();
    // The next successfully pushed cumulative sample carries the missed epoch.
    b.Step(1500002);
    b.RefreshHealth();
    KM3_CHECK_EQ(b.WatchdogEpoch(), std::uint64_t{1});
    KM3_CHECK(b.HealthOverflows() > 0);
    KM3_CHECK(b.WatchdogTripped());
}
namespace {
RtClearWork ClearWork(RtBridge& bridge, std::uint64_t deadline=2000000) {
    driver::DriverSnapshot sample{};sample.instance_id=1;sample.boot_id.bytes[0]=1;
    sample.timestamp_source=km3::driver::TimestampSource::HostReceive;sample.sample_seq=1;sample.sample_mono_us=sample.received_mono_us=1000000;
    sample.max_age_ms=1000;sample.validity=driver::Validity::Valid;
    sample.measured_fields=driver::FieldMask(driver::ValueField::Percent);
    KM3_CHECK(bridge.PushSnapshot(sample));
    RtClearWork work{};work.token=1;work.stop_epoch=bridge.StopEpoch();
    work.deadline=deadline;work.count=1;work.targets[0]={1,sample.measured_fields};return work;
}
}
KM3_TEST(rt_clear_requires_prepare_fresh_zero_feedback_and_epoch_deadline_fences) {
    for(unsigned failure=0;failure<4;++failure) {
        RtBridge b(control::SafetyThresholds{});b.LatchEmergency();
        auto work=ClearWork(b);KM3_REQUIRE(b.EnqueueClear(work));b.Step(1000000);b.RefreshHealth();
        RtClearDecision decision{};KM3_REQUIRE(b.PopClearDecision(decision));KM3_REQUIRE(decision.accepted);
        work.commit=true;
        if(failure==0)b.LatchEmergency();
        if(failure==1)work.deadline=1000001;
        if(failure==2)work.token=99;
        if(failure==3) {
            driver::DriverSnapshot moving{};moving.instance_id=1;moving.boot_id.bytes[0]=1;
            moving.timestamp_source=driver::TimestampSource::HostReceive;moving.sample_seq=2;moving.sample_mono_us=moving.received_mono_us=1000001;
            moving.max_age_ms=1000;moving.validity=driver::Validity::Valid;
            moving.measured_fields=driver::FieldMask(driver::ValueField::Percent);moving.measured.percent=1;
            KM3_REQUIRE(driver::ValidateSnapshot(moving).ok());KM3_REQUIRE(b.PushSnapshot(moving));
        }
        KM3_REQUIRE(b.EnqueueClear(work));b.Step(1000001);b.RefreshHealth();
        KM3_REQUIRE(b.PopClearDecision(decision));KM3_CHECK(!decision.accepted);
        KM3_CHECK(b.EmergencyLatched());KM3_CHECK(!b.ConfirmClear(work.stop_epoch));
    }
}
KM3_TEST(rt_clear_commit_discards_queued_setpoints_and_new_stop_wins_before_boundary_confirmation) {
    RtBridge b(control::SafetyThresholds{});b.LatchEmergency();auto work=ClearWork(b);
    KM3_REQUIRE(b.EnqueueClear(work));b.Step(1000000);b.RefreshHealth();
    RtClearDecision decision{};KM3_REQUIRE(b.PopClearDecision(decision));KM3_REQUIRE(decision.accepted);
    RtWork motion{};motion.token=55;motion.stop_epoch=work.stop_epoch;
    motion.command.instance_id=1;motion.command.operation=driver::Operation::SetThrusterPercent;
    motion.command.payload.kind=driver::PayloadKind::Percent;motion.command.payload.value=20;
    motion.command.deadline_mono_us=2000000;motion.limits={80,1};
    KM3_REQUIRE(b.Enqueue(motion));work.commit=true;KM3_REQUIRE(b.EnqueueClear(work));
    b.Step(1000001);b.RefreshHealth();KM3_REQUIRE(b.PopClearDecision(decision));KM3_REQUIRE(decision.accepted);
    RtDecision old{};KM3_CHECK(!b.PopDecision(old));KM3_CHECK_EQ(b.QueuedCommands(),std::size_t{0});
    b.LatchEmergency();KM3_CHECK(!b.ConfirmClear(work.stop_epoch));KM3_CHECK(b.EmergencyLatched());
    b.Step(1000002);b.RefreshHealth();KM3_CHECK(b.EmergencyLatched());
}
KM3_TEST(commit_result_cannot_overtake_its_cleared_health_even_when_health_ring_full) {
    for(unsigned race=0;race<3;++race) {
        RtBridge b(control::SafetyThresholds{});b.LatchEmergency();auto work=ClearWork(b);
        for(unsigned i=0;i<64;++i)b.Step(1000000); // Fill old emergency health; do not drain.
        KM3_REQUIRE(b.EnqueueClear(work));b.Step(1000000);
        RtClearDecision decision{};KM3_REQUIRE(b.PopClearDecision(decision));KM3_REQUIRE(decision.accepted);
        work.commit=true;KM3_REQUIRE(b.EnqueueClear(work));b.Step(1000001);
        KM3_CHECK(!b.PopClearDecision(decision)); // RT committed, matching health cannot publish yet.
        b.RefreshHealth();KM3_CHECK(b.EmergencyLatched());
        if(race==1)b.LatchEmergency();
        b.Step(race==2 ? work.deadline : 1000002);
        KM3_REQUIRE(b.PopClearDecision(decision));
        // Acquire of decision precedes RefreshHealth, intentionally modelling the race.
        b.RefreshHealth();
        if(race==0) {
            KM3_CHECK(decision.accepted);KM3_CHECK(b.ConfirmClear(work.stop_epoch));
            KM3_CHECK(!b.EmergencyLatched());
        } else {
            KM3_CHECK(!decision.accepted);
            if(race==1)KM3_CHECK(!b.ConfirmClear(work.stop_epoch));
        }
    }
}
KM3_TEST(rt_clear_unknown_operation_permanently_blocks_both_registration_orders) {
    using driver::Operation;using driver::FieldMask;using driver::ValueField;
    const Operation unknown_first[]{Operation::SetRelayChannel,Operation::SetSuctionEnabled};
    const Operation unknown_last[]{Operation::SetSuctionEnabled,Operation::SetRelayChannel};
    const Operation supported[]{Operation::SetSuctionEnabled};
    const Operation invalid[]{Operation::Invalid};
    const Operation future[]{static_cast<Operation>(255)};
    KM3_CHECK_EQ(driver::StopPredicateFieldsForOperations(nullptr,0),0U);
    KM3_CHECK_EQ(driver::StopPredicateFieldsForOperations(supported,0),0U);
    KM3_CHECK_EQ(driver::StopPredicateFieldsForOperations(invalid,1),0U);
    KM3_CHECK_EQ(driver::StopPredicateFieldsForOperations(future,1),0U);
    for(unsigned kind=0;kind<3;++kind) {
        RtBridge bridge(control::SafetyThresholds{});bridge.LatchEmergency();
        driver::DriverSnapshot sample{};sample.instance_id=1;sample.boot_id.bytes[0]=1;
        sample.timestamp_source=driver::TimestampSource::HostReceive;sample.sample_seq=1;
        sample.sample_mono_us=sample.received_mono_us=1000000;sample.max_age_ms=1000;
        sample.validity=driver::Validity::Valid;sample.measured_fields=FieldMask(ValueField::Enabled);
        sample.measured.enabled=false;
        KM3_REQUIRE(driver::ValidateSnapshot(sample).ok());
        KM3_REQUIRE(driver::IsStoppedSnapshot(sample,1000000,FieldMask(ValueField::Enabled)));
        KM3_REQUIRE(bridge.PushSnapshot(sample));
        RtClearWork work{};work.token=1;work.stop_epoch=bridge.StopEpoch();work.deadline=2000000;work.count=1;
        work.targets[0]={1,driver::StopPredicateFieldsForOperations(kind==0?unknown_first:kind==1?unknown_last:supported,kind==2?1:2)};
        KM3_CHECK_EQ(work.targets[0].fields,kind==2?FieldMask(ValueField::Enabled):0U);
        KM3_REQUIRE(bridge.EnqueueClear(work));bridge.Step(1000000);bridge.RefreshHealth();
        RtClearDecision decision{};KM3_REQUIRE(bridge.PopClearDecision(decision));
        KM3_CHECK_EQ(decision.accepted,kind==2);
        if(kind==2) {
            work.commit=true;KM3_REQUIRE(bridge.EnqueueClear(work));bridge.Step(1000001);bridge.RefreshHealth();
            KM3_REQUIRE(bridge.PopClearDecision(decision));KM3_REQUIRE(decision.accepted);
            KM3_CHECK(bridge.ConfirmClear(work.stop_epoch));KM3_CHECK(!bridge.EmergencyLatched());
        } else KM3_CHECK(bridge.EmergencyLatched());
    }
}
KM3_TEST_MAIN()
