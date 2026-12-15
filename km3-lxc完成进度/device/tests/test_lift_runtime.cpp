#include "lift_owner_fixture.hpp"
#include "test_harness.hpp"
#include <cstring>
using namespace km3;
using namespace km3::lift;
using namespace km3::lift::test;

KM3_TEST(mailbox_missing_and_exact_instance_are_validated) {
    Rig r;
    driver::DriverSnapshot s;
    KM3_REQUIRE(r.binding->ReadSnapshot(7, s));
    KM3_CHECK(driver::ValidateSnapshot(s));
    KM3_CHECK(s.validity == driver::Validity::Missing);
    KM3_CHECK_EQ(s.sample_seq, 0U);
    KM3_CHECK(r.binding->ReadSnapshot(8, s).code() == ErrorCode::ENotFound);
    KM3_CHECK(!r.binding->Ready());
    KM3_CHECK(r.binding->PollResult().code() == ErrorCode::ENotFound);
}
KM3_TEST(mailbox_busy_reserved_before_release_and_no_post_push_write) {
    Rig r;
    r.Ready();
    struct Context { Rig* rig; unsigned completions = 0; } context{&r};
    MailboxBinding::TestHooks hooks;
    hooks.context = &context;
    hooks.after_command_publish = [](void* p) {
        auto& c = *static_cast<Context*>(p);
        MailCommand command;
        if (!c.rig->binding->OwnerTakeCommand(command) || !c.rig->Finish(command)) std::abort();
        ++c.completions;
    };
    r.binding->SetTestHooks(hooks);
    for (unsigned i = 0; i < 8; ++i) KM3_REQUIRE(r.binding->Submit(r.Command()));
    KM3_CHECK_EQ(context.completions, 8U);
    KM3_CHECK(r.binding->Submit(r.Command()).code() == ErrorCode::EDeviceBusy);
    // Full ordinary reservations cannot block the independently budgeted Stop.
    auto stop = r.binding->RequestStop({7, driver::StopReason::Watchdog, MonotonicUs() + 1000});
    KM3_REQUIRE(stop);
    MailStop copied;
    KM3_REQUIRE(r.binding->OwnerTakeStop(copied));
    KM3_CHECK(r.binding->OwnerEvent(copied.ticket, driver::Phase::Accepted, ErrorCode::Ok,
                                  driver::CompletionBasis::Unconfirmed));
    KM3_CHECK(r.binding->OwnerEvent(copied.ticket, driver::Phase::Unknown,
                                  ErrorCode::ECommandTimeout, driver::CompletionBasis::Unconfirmed));
    unsigned events = 0, terminals = 0;
    driver::CommandTicket last = 0;
    while (auto e = r.binding->PollResult()) {
        ++events;
        if (e.value().phase == driver::Phase::Failed || e.value().phase == driver::Phase::Unknown)
            ++terminals;
        last = e.value().ticket;
        CommandDetail detail;
        KM3_CHECK(r.binding->ReadCommandDetail(last, detail));
        KM3_CHECK_EQ(detail.ticket, last);
    }
    KM3_CHECK_EQ(events, 26U);
    KM3_CHECK_EQ(terminals, 9U);
    CommandDetail detail;
    KM3_CHECK(r.binding->ReadCommandDetail(last, detail));
    KM3_CHECK(!r.binding->ReadCommandDetail(last + 1000, detail));
    KM3_CHECK(r.binding->Submit(r.Command()));
}
KM3_TEST(mailbox_stop_copy_ack_repeat_upgrade_payload_immutable) {
    Rig r;
    r.Ready();
    Barrier barrier;
    MailboxBinding::TestHooks hooks;
    hooks.context = &barrier;
    hooks.during_stop_copy = Barrier::Pause;
    r.binding->SetTestHooks(hooks);
    const driver::StopRequest original{7, driver::StopReason::Watchdog, MonotonicUs() + 1000};
    auto first = r.binding->RequestStop(original);
    KM3_REQUIRE(first);
    MailStop copy;
    std::thread owner([&] { if (!r.binding->OwnerTakeStop(copy)) std::abort(); });
    barrier.Wait();
    auto repeated = r.binding->RequestStop({7, driver::StopReason::Emergency, original.deadline_mono_us + 99});
    KM3_REQUIRE(repeated);
    KM3_CHECK_EQ(first.value(), repeated.value());
    KM3_CHECK_EQ(r.binding->SafetyEpoch(), 1U);
    barrier.state.store(2);
    owner.join();
    KM3_CHECK(copy.request.reason == original.reason);
    KM3_CHECK_EQ(copy.request.deadline_mono_us, original.deadline_mono_us);
    KM3_CHECK_EQ(r.binding->RequestStop(original).value(), first.value());
    KM3_CHECK(r.binding->OwnerEvent(copy.ticket, driver::Phase::Accepted, ErrorCode::Ok,
                                  driver::CompletionBasis::Unconfirmed));
    KM3_CHECK(r.binding->OwnerEvent(copy.ticket, driver::Phase::Unknown,
                                  ErrorCode::ECommandTimeout, driver::CompletionBasis::Unconfirmed));
    KM3_REQUIRE(r.binding->PollResult());
    KM3_CHECK_EQ(r.binding->RequestStop(original).value(), first.value());
    KM3_REQUIRE(r.binding->PollResult());
    auto next = r.binding->RequestStop(original);
    KM3_REQUIRE(next);
    KM3_CHECK(next.value() != first.value());
}
KM3_TEST(mailbox_seal_waits_admitted_producer_before_final_drain) {
    Rig r;
    r.Ready();
    Barrier barrier;
    MailboxBinding::TestHooks hooks;
    hooks.context = &barrier;
    hooks.before_command_publish = Barrier::Pause;
    r.binding->SetTestHooks(hooks);
    bool accepted = true;
    std::thread producer([&] { accepted = r.binding->Submit(r.Command()).ok(); });
    barrier.Wait();
    KM3_CHECK_EQ(r.signals->ActiveProducers(), 1U);
    r.signals->Seal();
    KM3_CHECK(!r.signals->final_drain_requested.load());
    KM3_CHECK_EQ(r.signals->ActiveProducers(), 1U);
    barrier.state.store(2);
    producer.join();
    KM3_CHECK(!accepted);
    KM3_CHECK_EQ(r.signals->ActiveProducers(), 0U);
    r.signals->final_drain_requested.store(true);
    MailCommand command;
    KM3_CHECK(!r.binding->OwnerTakeCommand(command));
    KM3_CHECK(!r.binding->Submit(r.Command()));
    KM3_CHECK_EQ(r.signals->ActiveProducers(), 0U);
}
KM3_TEST(mailbox_snapshot_full_fault_overlay_and_post_fault_recovery) {
    Rig r;
    for (unsigned i = 1; i <= 4; ++i) r.Ready(i);
    auto latest = r.Sample(5);
    r.Health(latest);
    KM3_CHECK(!r.binding->OwnerSnapshot(latest));
    driver::DriverSnapshot out;
    KM3_REQUIRE(r.binding->ReadSnapshot(7, out));
    KM3_CHECK(out.validity == driver::Validity::Valid);  // old healthy, still fresh
    KM3_CHECK_EQ(out.sample_seq, 4U);
    const auto original_time = out.sample_mono_us;
    for (unsigned i = 6; i <= 9; ++i) r.Ready(i);
    auto fault = r.Sample(10);
    fault.validity = driver::Validity::Fault;
    fault.error = ErrorCode::EDeviceError;
    fault.has_manufacturer_error = true;
    fault.manufacturer_error = 0x2312;
    r.Health(fault, false);
    KM3_CHECK(!r.binding->OwnerSnapshot(fault));
    KM3_CHECK(!r.binding->Ready());
    KM3_REQUIRE(r.binding->ReadSnapshot(7, out));
    KM3_CHECK(out.validity == driver::Validity::Fault);
    KM3_CHECK_EQ(out.manufacturer_error, 0x2312U);
    // Scalar healthy status cannot revive any pre-fault envelope.
    auto recovery = r.Sample(11);
    r.Health(recovery);
    KM3_REQUIRE(r.binding->ReadSnapshot(7, out));
    KM3_CHECK(out.validity == driver::Validity::Stale);
    KM3_CHECK(out.sample_mono_us >= original_time);
    KM3_CHECK(r.binding->OwnerSnapshot(recovery));
    KM3_REQUIRE(r.binding->ReadSnapshot(7, out));
    KM3_CHECK(out.validity == driver::Validity::Valid);
    KM3_CHECK_EQ(out.sample_seq, 11U);
    KM3_CHECK_EQ(out.sample_mono_us, recovery.sample_mono_us);
    KM3_CHECK(driver::ValidateSnapshot(out));
    // No new real sample: a repeated health cache cannot clear a later fault.
    r.Health(fault, false);
    r.Health(recovery);
    KM3_CHECK(!r.binding->Ready());
    KM3_CHECK(r.binding->SnapshotDrops() >= 2);
}
KM3_TEST(mailbox_original_deadline_stop_and_module_failure_revoke_authorization) {
    Rig r;
    r.Ready();
    auto submitted = r.binding->Submit(r.Command());
    KM3_REQUIRE(submitted);
    MailCommand c;
    KM3_REQUIRE(r.binding->OwnerTakeCommand(c));
    KM3_CHECK(r.binding->Authorized(c, MonotonicUs()));
    KM3_CHECK(!r.binding->Authorized(c, c.command.deadline_mono_us));
    KM3_REQUIRE(r.binding->RequestStop({7, driver::StopReason::Emergency, MonotonicUs() + 1000}));
    KM3_CHECK(!r.binding->Authorized(c, MonotonicUs()));
    KM3_CHECK(!r.binding->Ready());
    driver::DriverSnapshot stopped;
    KM3_REQUIRE(r.binding->ReadSnapshot(7, stopped));
    KM3_CHECK(stopped.validity == driver::Validity::Stale);
    KM3_CHECK(r.Finish(c, false));
    r.signals->failure.store(static_cast<int>(ErrorCode::ECommandTimeout));
    driver::DriverSnapshot out;
    KM3_REQUIRE(r.binding->ReadSnapshot(7, out));
    KM3_CHECK(out.validity == driver::Validity::Fault);
    KM3_CHECK(out.error == ErrorCode::ECommandTimeout);
    KM3_CHECK(driver::ValidateSnapshot(out));
    // Retained binding continues terminal delivery after shutdown/failure.
    KM3_REQUIRE(r.binding->PollResult());
    KM3_REQUIRE(r.binding->PollResult());
}

KM3_TEST(mailbox_rejected_admission_preserves_terminal_detail) {
    Rig r;
    r.Ready();
    auto first = r.binding->Submit(r.Command());
    KM3_REQUIRE(first);
    MailCommand command;
    KM3_REQUIRE(r.binding->OwnerTakeCommand(command));
    KM3_REQUIRE(r.Finish(command, false));
    KM3_REQUIRE(r.binding->PollResult());
    auto terminal = r.binding->PollResult();
    KM3_REQUIRE(terminal);
    KM3_CHECK_EQ(terminal.value().ticket, first.value());
    KM3_CHECK(terminal.value().phase == driver::Phase::Failed);
    CommandDetail before{};
    KM3_REQUIRE(r.binding->ReadCommandDetail(first.value(), before));
    KM3_CHECK_EQ(before.ticket, first.value());
    KM3_CHECK(std::strcmp(before.message, "exact terminal") == 0);
    MailboxBinding::TestHooks hooks;
    hooks.context = r.signals.get();
    hooks.before_command_publish = [](void* p) { static_cast<ModuleSignals*>(p)->Seal(); };
    r.binding->SetTestHooks(hooks);
    KM3_CHECK(r.binding->Submit(r.Command()).code() == ErrorCode::EDeviceOffline);
    CommandDetail after{};
    KM3_REQUIRE(r.binding->ReadCommandDetail(first.value(), after));
    KM3_CHECK_EQ(after.ticket, first.value());
    KM3_CHECK_EQ(after.instance_id, before.instance_id);
    KM3_CHECK(std::memcmp(after.message, before.message, sizeof(before.message)) == 0);
}

namespace {
bool ValidUtf8(const std::string& text) {
    std::size_t i = 0;
    while (i < text.size()) {
        const auto c = static_cast<unsigned char>(text[i]);
        unsigned n = c < 0x80 ? 1 : c >= 0xc2 && c <= 0xdf ? 2 :
                     c >= 0xe0 && c <= 0xef ? 3 : c >= 0xf0 && c <= 0xf4 ? 4 : 0;
        if (!n || i + n > text.size()) return false;
        for (unsigned j = 1; j < n; ++j)
            if ((static_cast<unsigned char>(text[i+j]) & 0xc0) != 0x80) return false;
        if (n >= 3) {
            const auto second = static_cast<unsigned char>(text[i+1]);
            if ((c == 0xe0 && second < 0xa0) || (c == 0xed && second >= 0xa0) ||
                (c == 0xf0 && second < 0x90) || (c == 0xf4 && second >= 0x90)) return false;
        }
        i += n;
    }
    return true;
}
}
KM3_TEST(mailbox_detail_retains_complete_utf8_prefix) {
    const char* characters[] = {"A", "\xc2\xa2", "\xe4\xb8\xad", "\xf0\x9f\x98\x80"};
    for (const auto* ch : characters) {
        for (std::size_t prefix = 187; prefix <= 191; ++prefix) {
            Rig r;
            r.Ready();
            auto submitted = r.binding->Submit(r.Command());
            KM3_REQUIRE(submitted);
            MailCommand command;
            KM3_REQUIRE(r.binding->OwnerTakeCommand(command));
            KM3_REQUIRE(r.binding->OwnerEvent(command.ticket, driver::Phase::Accepted, ErrorCode::Ok,
                                             driver::CompletionBasis::Unconfirmed));
            std::string input(prefix, 'x');
            input += ch;
            input += "tail";
            std::string expected(prefix, 'x');
            const std::size_t width = std::strlen(ch);
            if (prefix + width <= 191) {
                expected += ch;
                expected += std::string("tail").substr(0, 191 - expected.size());
            }
            KM3_REQUIRE(r.binding->OwnerEvent(command.ticket, driver::Phase::Failed,
                                              ErrorCode::ECommandRejected,
                                              driver::CompletionBasis::Unconfirmed, input.c_str()));
            KM3_REQUIRE(r.binding->PollResult());
            auto terminal = r.binding->PollResult();
            KM3_REQUIRE(terminal);
            KM3_CHECK_EQ(terminal.value().ticket, submitted.value());
            CommandDetail detail{};
            KM3_REQUIRE(r.binding->ReadCommandDetail(submitted.value(), detail));
            KM3_CHECK_EQ(detail.ticket, submitted.value());
            const auto* end = static_cast<const char*>(std::memchr(detail.message, '\0', sizeof(detail.message)));
            KM3_REQUIRE(end);
            const std::string actual(detail.message, static_cast<std::size_t>(end - detail.message));
            KM3_CHECK(ValidUtf8(actual));
            KM3_CHECK(actual == expected);
            KM3_CHECK_EQ(detail.message[expected.size()], '\0');
        }
    }
    // Short input must remain byte-for-byte unchanged.
    Rig r;
    r.Ready();
    auto submitted = r.binding->Submit(r.Command());
    KM3_REQUIRE(submitted);
    MailCommand command;
    KM3_REQUIRE(r.binding->OwnerTakeCommand(command));
    const char* short_text = "short \xe4\xb8\xad\xf0\x9f\x98\x80";
    KM3_REQUIRE(r.binding->OwnerEvent(command.ticket, driver::Phase::Accepted, ErrorCode::Ok,
                                     driver::CompletionBasis::Unconfirmed, short_text));
    KM3_REQUIRE(r.binding->PollResult());
    CommandDetail detail{};
    KM3_REQUIRE(r.binding->ReadCommandDetail(submitted.value(), detail));
    KM3_CHECK_EQ(detail.ticket, submitted.value());
    KM3_CHECK(std::strcmp(detail.message, short_text) == 0);
}
#include "p65max_s_registration.hpp"
#include <cstdlib>
#include <new>
#include <poll.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <cstdarg>
thread_local bool boundary_probe = false;
std::atomic<unsigned> boundary_allocations{0}, boundary_releases{0}, boundary_syscalls{0};
void* operator new(std::size_t bytes) {
    if (boundary_probe) ++boundary_allocations;
    if (auto* p = std::malloc(bytes ? bytes : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { if (boundary_probe && p) ++boundary_releases; std::free(p); }
void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { ::operator delete(p); }
extern "C" {
int __real_poll(pollfd*, nfds_t, int);
int __wrap_poll(pollfd* f, nfds_t n, int t) { if (boundary_probe) ++boundary_syscalls; return __real_poll(f,n,t); }
ssize_t __real_send(int, const void*, size_t, int);
ssize_t __wrap_send(int f, const void* p, size_t n, int s) { if (boundary_probe) ++boundary_syscalls; return __real_send(f,p,n,s); }
ssize_t __real_recv(int, void*, size_t, int);
ssize_t __wrap_recv(int f, void* p, size_t n, int s) { if (boundary_probe) ++boundary_syscalls; return __real_recv(f,p,n,s); }
int __real_pthread_mutex_lock(pthread_mutex_t*);
int __wrap_pthread_mutex_lock(pthread_mutex_t* m) { if (boundary_probe) ++boundary_syscalls; return __real_pthread_mutex_lock(m); }
int __real_nanosleep(const timespec*, timespec*);
int __wrap_nanosleep(const timespec* a, timespec* b) { if (boundary_probe) ++boundary_syscalls; return __real_nanosleep(a,b); }
pid_t __real_waitpid(pid_t, int*, int);
pid_t __wrap_waitpid(pid_t p, int* s, int o) { if (boundary_probe) ++boundary_syscalls; return __real_waitpid(p,s,o); }
ssize_t __real_readlink(const char*, char*, size_t);
ssize_t __wrap_readlink(const char* a, char* b, size_t n) { if (boundary_probe) ++boundary_syscalls; return __real_readlink(a,b,n); }
int __real_open(const char*, int, ...);
int __wrap_open(const char* p, int flags, ...) {
    if (boundary_probe) ++boundary_syscalls;
    mode_t mode = 0; if (flags & O_CREAT) { va_list args; va_start(args, flags); mode = va_arg(args, mode_t); va_end(args); }
    return __real_open(p,flags,mode);
}
}
KM3_TEST(owner_A_native_parameters_feedback_and_paired_facade) {
    NativeRig r(1); r.InitialDisabled();
    KM3_REQUIRE(r.bindings[0]->Ready());
    KM3_CHECK_EQ(r.owner->PhysicalActionAttemptsForTesting(), 0u);
    KM3_CHECK(r.owner->PhysicalReadAttemptsForTesting() > 0);
    KM3_CHECK(r.transport.tx[1].empty());
    auto ticket = r.bindings[0]->Submit(r.Command()); KM3_REQUIRE(ticket);
    r.Step();
    driver::DriverSnapshot drained; KM3_REQUIRE(r.bindings[0]->ReadSnapshot(1, drained));
    r.Step();
    const auto events = r.Events();
    KM3_REQUIRE(events.size() == 3);
    KM3_CHECK(events[0].phase == driver::Phase::Accepted);
    KM3_CHECK(events[1].phase == driver::Phase::Sent);
    KM3_CHECK(events[2].phase == driver::Phase::Confirmed);
    KM3_CHECK(events[2].completion_basis == driver::CompletionBasis::FeedbackReached);
    // Native E06 inverse: 12000/2 * 5/3 / 4 = 2500 counts/mm; direction once.
    KM3_CHECK_EQ(static_cast<std::int32_t>(r.transport.Get("target_position")), -2500);
    KM3_CHECK_EQ(r.transport.Get("profile_velocity"), 5000u);
    KM3_CHECK_EQ(r.transport.Get("profile_acceleration"), 7500u);
    KM3_CHECK_EQ(r.transport.Get("profile_deceleration"), 10000u);
    KM3_CHECK_EQ(r.transport.Get("profile_ramp_type"), 0u);
    for (const auto& frame : r.transport.tx[0]) if ((frame.data[0] & 0xe0) == 0x20) {
        std::printf("A paired_slot0 classic id=%03x bytes=", frame.id);
        for (unsigned b = 0; b < frame.dlc; ++b) { std::printf("%02x", frame.data[b]); }
        std::puts("");
    }
    driver::DriverSnapshot sample; KM3_REQUIRE(r.bindings[0]->ReadSnapshot(1, sample));
    KM3_CHECK(sample.sample_seq > 1); KM3_CHECK_EQ(sample.measured.position_counts, -2500);
    KM3_CHECK_EQ(sample.measured.position_mm, 1.0f);
    KM3_CHECK(sample.sample_mono_us <= sample.received_mono_us);
    KM3_CHECK(sample.measured_fields & driver::FieldMask(driver::ValueField::SpeedMps));
    (void)r.owner->TraceHealth();
    KM3_CHECK_EQ(r.transport.trace_calls[0], 1u); KM3_CHECK_EQ(r.transport.trace_calls[1], 0u);
    KM3_CHECK(r.transport.receive_calls[0] > 0); KM3_CHECK_EQ(r.transport.receive_calls[1], 0u);
}
KM3_TEST(owner_A_stop_mid_SDO_rechecks_original_epoch_before_physical_download) {
    NativeRig r(1); r.InitialDisabled();
    auto ticket = r.bindings[0]->Submit(r.Command()); KM3_REQUIRE(ticket);
    bool revoked = false;
    r.transport.after_read = [&](const CanFrame& f) {
        if (!revoked && f.data[1] == 0x7a && f.data[2] == 0x60 && f.data[0] != 0x60) {
            revoked = true;
            KM3_CHECK(r.bindings[0]->RequestStop({1, driver::StopReason::Emergency, MonotonicUs() + 100000}));
        }
    };
    r.Step(); r.Step();
    KM3_CHECK(revoked);
    unsigned after_anchor_writes = 0; bool anchor = false;
    for (const auto& f : r.transport.tx[0]) {
        if ((f.data[0] & 0xe0) == 0x20) {
            if (anchor) ++after_anchor_writes;
            if (f.data[1] == 0x7a && f.data[2] == 0x60) anchor = true;
        }
    }
    KM3_CHECK_EQ(after_anchor_writes, 0u);
    const auto events = r.Events();
    KM3_CHECK(std::none_of(events.begin(), events.end(), [](const auto& e) { return e.phase == driver::Phase::Confirmed; }));
    KM3_CHECK(std::any_of(events.begin(), events.end(), [](const auto& e) { return e.phase == driver::Phase::Unknown; }));
}
KM3_TEST(owner_A_expiry_at_final_physical_gate_never_counts_outer_attempt) {
    NativeRig r(1); r.InitialDisabled(); auto command = r.Command(0, 30000);
    KM3_REQUIRE(r.bindings[0]->Submit(command));
    struct Hook { NativeRig* rig; std::uint64_t deadline; bool paused = false; } hook{&r, command.deadline_mono_us};
    r.owner->SetTestHooks({nullptr, [](void* ptr) {
        auto& h = *static_cast<Hook*>(ptr);
        // Wait only once immediately before the first download, after native's
        // outer Send. Pure uploads before that do not trigger the pause.
        if (!h.paused) {
            h.paused = true;
            while (MonotonicUs() <= h.deadline) std::this_thread::yield();
        }
    }, &hook});
    r.Step();
    KM3_CHECK(hook.paused); KM3_CHECK_EQ(r.owner->PhysicalActionAttemptsForTesting(), 0u);
    const auto events = r.Events();
    KM3_CHECK(std::none_of(events.begin(), events.end(), [](const auto& e) { return e.phase == driver::Phase::Sent; }));
    KM3_CHECK(std::any_of(events.begin(), events.end(), [](const auto& e) { return e.phase == driver::Phase::Failed; }));
}
KM3_TEST(owner_A_bad_current_calibration_and_disabled_policy_zero_actions) {
    for (unsigned mode = 0; mode < 3; ++mode) {
        NativeRig r(1, 0, mode != 2); r.InitialDisabled();
        if (mode != 2) {
            KM3_REQUIRE(r.bindings[0]->Submit(r.Command()));
            r.transport.Set("encoder_increments", mode == 0 ? 0 : 0xffffffffu);
            r.Step();
        } else KM3_CHECK(!r.bindings[0]->Submit(r.Command()));
        KM3_CHECK_EQ(r.owner->PhysicalActionAttemptsForTesting(), 0u);
    }
}
KM3_TEST(owner_B_independent_staged_native_FC_common_HOLD_and_stable_arrival) {
    NativeRig r(0); r.InitialDisabled();
    for (unsigned i = 0; i < 4; ++i) KM3_REQUIRE(r.bindings[i]->Ready());
    for (unsigned i = 0; i < 4; ++i) {
        KM3_REQUIRE(r.bindings[i]->Submit(r.Command(i)));
        r.Step();
        if (i < 3) { KM3_CHECK(r.transport.tx[1].empty()); KM3_CHECK_EQ(r.transport.SpecialCount(0xfc), 0u); KM3_CHECK(!r.owner->TombstonedForTesting()); }
    }
    KM3_REQUIRE(r.transport.tx[1].size() == 1);
    KM3_CHECK_EQ(r.transport.SpecialCount(0xfc), 4u);
    const auto fc_time = MonotonicUs(); r.Step();
    KM3_REQUIRE(r.transport.tx[1].size() == 2);
    KM3_CHECK(MonotonicUs() - fc_time >= 10000);
    for (unsigned j = 1; j <= 4; ++j) KM3_CHECK(!NativeTransport::SpecialAt(r.transport.tx[1].back(), j, 0xfc));
    // Same objects, generation and real clock throughout; no prewarm/carry edits.
    for (unsigned n = 0; n < 48; ++n) {
        r.Step();
        for (unsigned i = 0; i < 4; ++i) {
            driver::DriverSnapshot sampled;
            KM3_REQUIRE(r.bindings[i]->ReadSnapshot(static_cast<driver::InstanceId>(i + 1), sampled));
        }
    }
    for (unsigned i = 0; i < 4; ++i) {
        const auto events = r.Events(i);
        KM3_CHECK(std::any_of(events.begin(), events.end(), [](const auto& e) { return e.phase == driver::Phase::Confirmed; }));
        driver::DriverSnapshot s; KM3_REQUIRE(r.bindings[i]->ReadSnapshot(static_cast<driver::InstanceId>(i + 1), s));
        KM3_CHECK(s.sample_seq > 40); KM3_CHECK(s.measured_fields & driver::FieldMask(driver::ValueField::PositionDeg));
        KM3_CHECK(!(s.measured_fields & driver::FieldMask(driver::ValueField::SpeedMps)));
        KM3_CHECK(!(s.measured_fields & driver::FieldMask(driver::ValueField::CurrentA)));
    }
    for (unsigned frame_index = 0; frame_index < 5; ++frame_index) {
        const auto& frame = r.transport.tx[1][frame_index]; std::printf("B paired_slot1 FD/BRS=%u bytes=", frame.bitrate_switch);
        for (unsigned b = 0; b < frame.dlc; ++b) { std::printf("%02x", frame.data[b]); }
        std::puts("");
    }
    KM3_CHECK_EQ(r.transport.SpecialCount(0xfd), 0u); KM3_CHECK_EQ(r.transport.SpecialCount(0xef), 0u);
    KM3_CHECK(r.transport.tx[0].empty()); (void)r.owner->TraceHealth();
    KM3_CHECK_EQ(r.transport.trace_calls[1], 1u); KM3_CHECK_EQ(r.transport.trace_calls[0], 0u);
    KM3_CHECK(r.transport.receive_calls[1] > 0); KM3_CHECK_EQ(r.transport.receive_calls[0], 0u);
}
KM3_TEST(owner_B_missing_fourth_expiry_and_Stop_zero_FC) {
    for (unsigned mode = 0; mode < 3; ++mode) {
        NativeRig r(0); r.InitialDisabled();
        for (unsigned i = 0; i < 3; ++i) { KM3_REQUIRE(r.bindings[i]->Submit(r.Command(i, mode == 0 ? 20000 : 1000000))); r.Step(); }
        if (mode == 1) KM3_REQUIRE(r.bindings[1]->RequestStop({2, driver::StopReason::Emergency, MonotonicUs() + 100000}));
        if (mode == 2) { r.transport.rx[1].push_back(NativeTransport::Reply(4, 0, 0, 2)); }
        r.Step(); KM3_CHECK(r.transport.tx[1].empty()); KM3_CHECK_EQ(r.transport.SpecialCount(0xfc), 0u);
    }
}
KM3_TEST(owner_B_post_queue_final_gate_tombstone_never_revives_old_FC) {
    NativeRig r(0); r.InitialDisabled();
    for (unsigned i = 0; i < 4; ++i) KM3_REQUIRE(r.bindings[i]->Submit(r.Command(i)));
    r.owner->SetTestHooks({[](void* p) { auto& rig = *static_cast<NativeRig*>(p);
        (void)rig.bindings[0]->RequestStop({1, driver::StopReason::Emergency, MonotonicUs() + 100000}); }, nullptr, &r});
    r.Step();
    KM3_CHECK(r.owner->TombstonedForTesting()); KM3_CHECK(r.transport.tx[1].empty());
    r.owner->SetTestHooks({});
    for (unsigned n = 0; n < 5; ++n) r.Step();
    KM3_CHECK(r.transport.tx[1].empty()); KM3_CHECK(!r.bindings[0]->Submit(r.Command()));
    for (unsigned i = 0; i < 4; ++i) {
        const auto events = r.Events(i);
        KM3_CHECK(std::any_of(events.begin(), events.end(), [](const auto& e) { return e.phase == driver::Phase::Failed; }));
        KM3_CHECK(std::none_of(events.begin(), events.end(), [](const auto& e) { return e.phase == driver::Phase::Sent; }));
    }
}
KM3_TEST(owner_B_failed_common_Send_same_Unknown_all_candidates) {
    NativeRig r(0); r.InitialDisabled(); r.transport.fail_b = true;
    for (unsigned i = 0; i < 4; ++i) KM3_REQUIRE(r.bindings[i]->Submit(r.Command(i)));
    r.Step();
    KM3_CHECK_EQ(r.transport.tx[1].size(), 1u);
    for (unsigned i = 0; i < 4; ++i) {
        const auto events = r.Events(i);
        KM3_REQUIRE(events.size() == 3); KM3_CHECK(events[1].phase == driver::Phase::Sent);
        KM3_CHECK(events[2].phase == driver::Phase::Unknown);
    }
}
KM3_TEST(owner_B_strict_instance_age_and_reader_envelope_cannot_relax_it) {
    NativeRig r(0, 1000); r.InitialDisabled();
    KM3_REQUIRE(r.bindings[0]->Ready());
    NativeRig::Period(); driver::DriverSnapshot s; KM3_REQUIRE(r.bindings[0]->ReadSnapshot(1, s));
    KM3_CHECK(s.validity == driver::Validity::Stale); KM3_CHECK(!r.bindings[0]->Ready());
    Rig mailbox; mailbox.Ready(); auto loose = mailbox.Sample(2); loose.max_age_ms = 10000;
    loose.sample_mono_us = loose.received_mono_us = MonotonicUs() - 400000;
    mailbox.Health(loose); KM3_REQUIRE(mailbox.binding->OwnerSnapshot(loose));
    KM3_REQUIRE(mailbox.binding->ReadSnapshot(7, s)); KM3_CHECK(s.validity == driver::Validity::Stale);
    KM3_CHECK_EQ(s.max_age_ms, 300u);
}
KM3_TEST(owner_final_drain_retains_all_successful_tickets_and_no_implicit_FD_EF) {
    NativeRig unstarted(0); // no thread, no InitialDisabled/native/transport Open
    KM3_REQUIRE(unstarted.bindings[0]->RequestStop({1, driver::StopReason::Shutdown, MonotonicUs()+100000}));
    unstarted.signals.Seal(); unstarted.signals.final_drain_requested.store(true);
    unstarted.owner->JoinOnManagement();
    const auto stop_events = unstarted.Events(); KM3_REQUIRE(stop_events.size() == 2);
    KM3_CHECK(stop_events[0].phase == driver::Phase::Accepted);
    KM3_CHECK(stop_events[1].phase == driver::Phase::Unknown);
    KM3_CHECK(unstarted.transport.tx[1].empty());
    NativeRig r(0); r.InitialDisabled();
    for (unsigned i = 0; i < 4; ++i) KM3_REQUIRE(r.bindings[i]->Submit(r.Command(i)));
    r.signals.Seal(); KM3_CHECK_EQ(r.signals.ActiveProducers(), 0u);
    r.signals.final_drain_requested.store(true); r.owner->JoinOnManagement();
    for (unsigned i = 0; i < 4; ++i) {
        const auto events = r.Events(i); KM3_REQUIRE(events.size() == 2);
        KM3_CHECK(events[1].phase == driver::Phase::Failed);
    }
    KM3_CHECK(r.transport.tx[1].empty());
    r.owner.reset(); KM3_CHECK_EQ(r.transport.SpecialCount(0xfd), 0u); KM3_CHECK_EQ(r.transport.SpecialCount(0xef), 0u);
}
KM3_TEST(owner_B_real_Host_one_command_per_Tick_with_counted_test_decoration) {
    NativeRig rig(0); rig.InitialDisabled();
    auto loaded = LoadConfigFile(std::string(KM3_REPO_ROOT) + "/device/config/examples/lift-runtime.json");
    KM3_REQUIRE(loaded); auto cfg = loaded.value(); const auto source = cfg.instances.back(); cfg.instances.clear();
    cfg.usb_can[0].lys.powered_joint_ids = {1, 2, 3, 4};
    for (unsigned i = 0; i < 4; ++i) {
        auto instance = source; instance.instance_id = static_cast<driver::InstanceId>(i + 1);
        instance.address = i + 1; instance.runtime_id = "lift.b" + std::to_string(i + 1);
        instance.inventory_id = "fake.b" + std::to_string(i + 1);
        instance.stop_policy_approved = true; instance.lift_options.runtime.enable_policy = LiftEnablePolicy::OnPosition;
        cfg.instances.push_back(instance);
    }
    struct Factory final : driver::HostTransportFactory {
        NativeRig& rig; unsigned filters = 0, receives = 0;
        explicit Factory(NativeRig& r) : rig(r) {}
        Result<std::unique_ptr<ICanDevice>> CreateCan(const BusEndpoint&) override {
            auto ep = std::make_unique<DecoratedEndpoint>(); ep->bindings = rig.bindings;
            ep->filters = &filters; ep->receives = &receives;
            return Result<std::unique_ptr<ICanDevice>>::Ok(std::move(ep));
        }
        Result<std::unique_ptr<IRs485Device>> CreateSerial(const BusEndpoint&) override {
            return Result<std::unique_ptr<IRs485Device>>::Err(ErrorCode::ECommandRejected);
        }
    } factory(rig);
    driver::DriverHost host; const auto registration = drivers::p65max_s::Registration();
    KM3_REQUIRE(host.Start(cfg, {&registration, 1}, driver::BootId{{1}}, &factory));
    // Keep one command per Tick, four native confirmations and zero FD/EF;
    // the delegated owner handles I/O, so Host must never call the decoration.
    std::printf("decorated Host after Start filters=%u receives=%u\n", factory.filters, factory.receives);
    KM3_CHECK_EQ(factory.filters, 0u);
    for (unsigned i = 0; i < 4; ++i) KM3_REQUIRE(host.Submit(rig.Command(i)));
    for (unsigned i = 0; i < 4; ++i) {
        host.Tick(MonotonicUs()); KM3_CHECK_EQ(host.Stats().dispatched, std::uint64_t(i + 1));
        rig.Step(); if (i < 3) KM3_CHECK(rig.transport.tx[1].empty());
    }
    KM3_CHECK_EQ(rig.transport.SpecialCount(0xfc), 4u);
    std::printf("decorated Host after 4 Tick filters=%u receives=%u\n", factory.filters, factory.receives);
    KM3_CHECK_EQ(factory.receives, 0u);
    for (unsigned i = 0; i < 52; ++i) { rig.Step(); host.Tick(MonotonicUs()); }
    std::printf("decorated Host after 52 more Tick filters=%u receives=%u\n", factory.filters, factory.receives);
    KM3_CHECK_EQ(factory.filters, 0u);
    KM3_CHECK_EQ(factory.receives, 0u);
    unsigned confirmed = 0;
    for (unsigned i = 0; i < 20; ++i) { auto event = host.PollResult(); if (!event) break; confirmed += event.value().phase == driver::Phase::Confirmed; }
    KM3_CHECK_EQ(confirmed, 4u); KM3_CHECK(!host.EmergencyClearBlockers().empty());
    KM3_CHECK_EQ(rig.transport.SpecialCount(0xfd), 0u); KM3_CHECK_EQ(rig.transport.SpecialCount(0xef), 0u);
}
KM3_TEST(owner_close_seals_paused_successful_producer_before_real_final_drain) {
    NativeRig rig(0); rig.InitialDisabled();
    Barrier barrier; rig.bindings[0]->SetTestHooks({Barrier::Pause, nullptr, nullptr, &barrier});
    Result<driver::CommandTicket> submitted = Result<driver::CommandTicket>::Err(ErrorCode::EInternal);
    const auto command = rig.Command();
    std::thread producer([&] { submitted = rig.bindings[0]->Submit(command); });
    barrier.Wait(); rig.signals.Seal();
    KM3_CHECK_EQ(rig.signals.ActiveProducers(), 1u);
    // Closing alone cannot exit/drain while this admitted producer may publish.
    rig.owner->StepForTesting(); KM3_CHECK(!rig.signals.final_drain_requested.load());
    barrier.state.store(2); producer.join(); KM3_CHECK_EQ(rig.signals.ActiveProducers(), 0u);
    rig.signals.final_drain_requested.store(true); rig.owner->StepForTesting();
    if (submitted) {
        const auto events = rig.Events();
        KM3_CHECK(std::any_of(events.begin(), events.end(), [](const auto& e) { return e.phase == driver::Phase::Failed; }));
    } else KM3_CHECK(rig.Events().empty());
    KM3_CHECK(rig.transport.tx[1].empty());
}
KM3_TEST(owner_channel_protocol_fault_is_local_shared_transport_failure_is_global) {
    // Two actual channel owners borrow the same independent module signals and
    // transport. B unknown working-set feedback must never poison A.
    NativeRig a(1); a.InitialDisabled();
    ChannelRuntimeConfig channel; channel.native.logical = "test.b"; channel.bitrate_switch = true;
    channel.powered_joint_ids = {1,2,3,4};
    NativeRig input(0);
    std::vector<std::shared_ptr<MailboxBinding>> b_bindings;
    std::vector<OwnerAxis> b_axes;
    for (auto axis : input.input) {
        b_bindings.push_back(std::make_shared<MailboxBinding>(MakeBindingConfiguration(axis.configuration, a.generation),
            std::shared_ptr<ModuleSignals>(&a.signals, [](ModuleSignals*) {})));
        axis.binding = b_bindings.back().get(); b_axes.push_back(axis);
    }
    ChannelOwner b(0, channel, b_axes, a.signals, a.transport);
    a.transport.rx[1].push_back(NativeTransport::Reply(6, 0, 0, 0)); b.StepForTesting();
    KM3_CHECK(b.TombstonedForTesting()); KM3_CHECK(a.bindings[0]->Ready());
    KM3_CHECK_EQ(a.signals.failure.load(), static_cast<int>(ErrorCode::Ok));
    KM3_REQUIRE(a.bindings[0]->Submit(a.Command())); a.Step();
    KM3_CHECK(a.owner->PhysicalActionAttemptsForTesting() > 0);
    a.transport.failure = ErrorCode::EDeviceOffline; a.Step(); b.StepForTesting();
    KM3_CHECK(!a.bindings[0]->Ready()); KM3_CHECK(!b_bindings[0]->Ready());
    KM3_CHECK_EQ(a.signals.failure.load(), static_cast<int>(ErrorCode::EDeviceOffline));
}
KM3_TEST(owner_four_entries_no_alloc_release_or_wait_while_transport_blocked_over5s) {
    NativeRig rig(1); rig.InitialDisabled();
    struct Hold {
        std::atomic<unsigned> state{0};
        static void Pause(void* p) { auto& self = *static_cast<Hold*>(p); self.state.store(1);
            while (self.state.load() != 2) std::this_thread::yield(); }
    } barrier;
    rig.owner->SetTestHooks({nullptr, Hold::Pause, &barrier});
    KM3_REQUIRE(rig.bindings[0]->Submit(rig.Command(0, 10000000)));
    rig.owner->StartOnManagement();
    const auto wait_deadline = MonotonicUs() + 2000000;
    while (barrier.state.load() != 1 && MonotonicUs() < wait_deadline) std::this_thread::yield();
    KM3_CHECK_EQ(barrier.state.load(), 1u);
    const auto started = MonotonicUs();
    const auto before_alloc = boundary_allocations.load(), before_release = boundary_releases.load();
    const auto before_syscalls = boundary_syscalls.load();
    std::uint64_t worst = 0; unsigned calls = 0;
    const auto command = rig.Command(0, 10000000);
    do {
        driver::DriverSnapshot sample;
        const auto before = MonotonicUs(); boundary_probe = true;
        (void)rig.bindings[0]->Submit(command);
        (void)rig.bindings[0]->RequestStop({1, driver::StopReason::Emergency, command.deadline_mono_us});
        (void)rig.bindings[0]->ReadSnapshot(1, sample);
        (void)rig.bindings[0]->PollResult();
        boundary_probe = false; worst = std::max(worst, MonotonicUs() - before); calls += 4;
        std::this_thread::yield();
    } while (MonotonicUs() - started <= 5050000);
    KM3_CHECK_EQ(boundary_allocations.load(), before_alloc);
    KM3_CHECK_EQ(boundary_releases.load(), before_release);
    KM3_CHECK_EQ(boundary_syscalls.load(), before_syscalls);
    KM3_CHECK(worst < 10000); KM3_CHECK(calls > 1000);
    // Release only after the >5s boundary probe; no production timeout changed.
    rig.signals.Seal(); KM3_CHECK_EQ(rig.signals.ActiveProducers(), 0u);
    rig.signals.final_drain_requested.store(true); barrier.state.store(2); rig.owner->JoinOnManagement();
    const auto events = rig.Events(); KM3_CHECK(!events.empty());
    std::printf("four-entry blocked_us=%llu calls=%u worst_us=%llu alloc=%u release=%u forbidden=%u\n",
        (unsigned long long)(MonotonicUs()-started), calls, (unsigned long long)worst,
        boundary_allocations.load()-before_alloc, boundary_releases.load()-before_release, boundary_syscalls.load()-before_syscalls);
}
KM3_TEST(owner_A_native_outer_Stop_Attempted_is_not_final_physical_attempt) {
    NativeRig rig(1); rig.InitialDisabled(); KM3_REQUIRE(rig.bindings[0]->Submit(rig.Command())); rig.Step();
    (void)rig.Events();
    const auto before = rig.owner->PhysicalActionAttemptsForTesting();
    KM3_REQUIRE(rig.bindings[0]->RequestStop({1, driver::StopReason::Emergency, MonotonicUs()+100000}));
    rig.owner->SetTestHooks({nullptr, [](void* p) { static_cast<NativeRig*>(p)->signals.Seal(); }, &rig});
    rig.Step();
    const auto advice = rig.owner->NativeStopAdviceForTesting();
    KM3_CHECK(advice.state == pmp4010::LinearStopActionState::Attempted);
    KM3_CHECK(advice.action_error != ErrorCode::Ok);
    KM3_CHECK_EQ(rig.owner->PhysicalActionAttemptsForTesting(), before);
    const auto events = rig.Events();
    KM3_CHECK(std::none_of(events.begin(), events.end(), [](const auto& e) { return e.phase == driver::Phase::Sent; }));
    KM3_CHECK(std::any_of(events.begin(), events.end(), [](const auto& e) { return e.phase == driver::Phase::Unknown; }));
}
KM3_TEST(owner_B_every_Stop_source_persistent_authorized_HOLD_zero_FD_EF) {
    for (unsigned source = 0; source < 4; ++source) {
        NativeRig rig(0); rig.InitialDisabled();
        for (unsigned i = 0; i < 4; ++i) KM3_REQUIRE(rig.bindings[i]->Submit(rig.Command(i)));
        rig.Step(); rig.Step(); // genuine FC reply and first common all-HOLD
        KM3_REQUIRE(rig.transport.tx[1].size() == 2);
        if (source == 3) {
            auto stop = rig.Command(); stop.operation = driver::Operation::StopLift; stop.payload = {};
            KM3_REQUIRE(rig.bindings[0]->Submit(stop));
        } else KM3_REQUIRE(rig.bindings[0]->RequestStop({1, static_cast<driver::StopReason>(source), MonotonicUs()-1}));
        for (unsigned i = 0; i < 5; ++i) rig.Step();
        KM3_CHECK(!rig.owner->TombstonedForTesting());
        KM3_CHECK(rig.transport.tx[1].size() >= 5);
        const auto events = rig.Events();
        KM3_CHECK(std::none_of(events.begin(), events.end(), [](const auto& e) { return e.phase == driver::Phase::Confirmed; }));
        KM3_CHECK(std::any_of(events.begin(), events.end(), [](const auto& e) { return e.phase == driver::Phase::Unknown; }));
        KM3_CHECK_EQ(rig.transport.SpecialCount(0xfd), 0u); KM3_CHECK_EQ(rig.transport.SpecialCount(0xef), 0u);
    }
}
KM3_TEST(owner_B_real_independent_thread_progresses_without_any_Host_Tick) {
    NativeRig rig(0); rig.InitialDisabled(); rig.owner->StartOnManagement();
    for (unsigned i = 0; i < 4; ++i) {
        const auto submitted = rig.bindings[i]->Submit(rig.Command(i));
        KM3_CHECK(submitted); NativeRig::Period();
        if (i < 3) KM3_CHECK_EQ(rig.owner->PhysicalActionAttemptsForTesting(), 0u);
    }
    const auto started = MonotonicUs();
    const auto end = started + 1000000;
    std::array<bool,4> confirmed{};
    do {
        for (unsigned i = 0; i < 4; ++i) for (const auto& e : rig.Events(i)) {
            if (e.phase == driver::Phase::Confirmed) {
                KM3_CHECK(e.event_mono_us >= started + 400000);
                confirmed[i] = true;
            }
        }
        if (std::all_of(confirmed.begin(), confirmed.end(), [](bool value) { return value; })) break;
        NativeRig::Period();
    } while (MonotonicUs() < end);
    rig.signals.Seal(); while (rig.signals.ActiveProducers()) std::this_thread::yield();
    rig.signals.final_drain_requested.store(true); rig.owner->JoinOnManagement();
    for (auto reached : confirmed) KM3_CHECK(reached);
    KM3_CHECK(rig.owner->PhysicalActionAttemptsForTesting() >= 3);
    KM3_CHECK(MonotonicUs() - started >= 400000);
    KM3_CHECK_EQ(rig.transport.SpecialCount(0xfc), 4u);
    KM3_CHECK_EQ(rig.transport.SpecialCount(0xfd), 0u); KM3_CHECK_EQ(rig.transport.SpecialCount(0xef), 0u);
}

// These regressions use real monotonic time and the existing C++ transport only.
// The fake plant remains away from the goal until a timed matched reply starts
// native's unmodified 400ms stable window. No Controller internals are written.
namespace {
void WaitUntil(std::uint64_t when) {
    timespec t{static_cast<time_t>(when / 1000000), static_cast<long>((when % 1000000) * 1000)};
    while (::clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, nullptr) == EINTR) {}
}
void DrainSnapshots(NativeRig& r) {
    for (unsigned i = 0; i < 4; ++i) {
        driver::DriverSnapshot snapshot;
        (void)r.bindings[i]->ReadSnapshot(static_cast<driver::InstanceId>(i + 1), snapshot);
    }
}
void CompletionAfterSuccessfulSend(bool strict_age) {
    NativeRig r(0, strict_age ? 25000 : 100000); r.InitialDisabled();
    r.transport.follow_b_target = false;
    const auto boundary = MonotonicUs() + 800000;
    for (unsigned i = 0; i < 4; ++i) {
        auto c = r.Command(i); c.deadline_mono_us = strict_age ? boundary + 1000000 : boundary;
        KM3_REQUIRE(r.bindings[i]->Submit(c));
    }
    // 12ms cadence fits both native30ms replies and the strict25ms instance.
    auto tick = MonotonicUs() + 12000;
    while (tick <= boundary - 432000) {
        WaitUntil(tick); r.owner->StepForTesting(); DrainSnapshots(r); tick += 12000;
    }
    r.transport.follow_b_target = true;
    WaitUntil(boundary - 420000); r.owner->StepForTesting(); DrainSnapshots(r);
    // The first matching goal reply is consumed here, at least404ms before the
    // last observation. The preceding tick is only384ms into that window.
    WaitUntil(boundary - 408000); r.owner->StepForTesting(); DrainSnapshots(r);
    for (tick = boundary - 396000; tick <= boundary - 24000; tick += 12000) {
        WaitUntil(tick); r.owner->StepForTesting(); DrainSnapshots(r);
    }
    for (unsigned i = 0; i < 4; ++i) {
        const auto prior = r.Events(i);
        KM3_REQUIRE(std::none_of(prior.begin(), prior.end(), [](const auto& e) {
            return e.phase == driver::Phase::Confirmed || e.phase == driver::Phase::Unknown;
        }));
    }
    struct Pause { NativeRig* rig; bool strict; std::uint64_t boundary, gate = 0, sample = 0; } pause{&r, strict_age, boundary};
    r.owner->SetTestHooks({[](void* p) {
        auto& h = *static_cast<Pause*>(p);
        driver::DriverSnapshot s;
        if (!h.rig->bindings[0]->ReadSnapshot(1, s)) std::abort();
        h.sample = s.sample_mono_us;
        if (h.strict) WaitUntil(h.sample + 22000);
        else WaitUntil(h.boundary - 3000);
        h.gate = MonotonicUs();
    }, nullptr, &pause});
    std::uint64_t send_started = 0, send_returned = 0;
    r.transport.before_b_return = [&] {
        send_started = MonotonicUs();
        WaitUntil(send_started + 6000);
        send_returned = MonotonicUs();
    };
    const auto sends = r.transport.tx[1].size();
    WaitUntil(boundary - 4000); r.owner->StepForTesting();
    KM3_CHECK_EQ(r.transport.tx[1].size(), sends + 1);
    KM3_CHECK(pause.gate > pause.sample);
    KM3_CHECK(send_returned >= send_started + 6000);
    if (strict_age) {
        KM3_CHECK(pause.gate - pause.sample < 25000);
        KM3_CHECK(send_returned - pause.sample > 25000);
        KM3_CHECK(send_returned < boundary + 1000000);
    } else {
        KM3_CHECK(pause.gate < boundary);
        KM3_CHECK(send_started < boundary);
        KM3_CHECK(send_returned > boundary);
        KM3_CHECK(send_returned - pause.sample < 100000);
    }
    for (unsigned i = 0; i < 4; ++i) {
        const auto events = r.Events(i);
        KM3_CHECK(std::none_of(events.begin(), events.end(), [](const auto& e) { return e.phase == driver::Phase::Confirmed; }));
        KM3_CHECK(std::any_of(events.begin(), events.end(), [](const auto& e) { return e.phase == driver::Phase::Unknown && e.error == ErrorCode::ECommandTimeout; }));
    }
    std::printf("post-Send %s sample=%llu gate=%llu send=%llu return=%llu boundary=%llu original_deadline=%llu sends=%zu->%zu\n", strict_age ? "strict-age" : "lease",
        (unsigned long long)pause.sample, (unsigned long long)pause.gate,
        (unsigned long long)send_started, (unsigned long long)send_returned, (unsigned long long)boundary,
        (unsigned long long)(strict_age ? boundary + 1000000 : boundary), sends, r.transport.tx[1].size());
}
}
KM3_TEST(owner_B_Send_success_crosses_original_deadline_is_Unknown) {
    CompletionAfterSuccessfulSend(false);
}
KM3_TEST(owner_B_Send_success_crosses_strict_instance_age_is_Unknown) {
    CompletionAfterSuccessfulSend(true);
}
KM3_TEST(owner_B_unadmitted_target_hidden_at_common_gate_and_after_cancel) {
    for (bool second : {false, true}) for (bool stop : {false, true}) {
        NativeRig r(0); r.InitialDisabled();
        std::uint64_t original_deadline = 0;
        for (unsigned i = 0; i < 4; ++i) {
            const auto command = r.Command(i, second ? 2000000 : 300000);
            if (!i) original_deadline = command.deadline_mono_us;
            KM3_REQUIRE(r.bindings[i]->Submit(command));
        }
        r.Step(); DrainSnapshots(r); r.Step(); DrainSnapshots(r);
        if (!second) { r.Step(); DrainSnapshots(r); }
        float previous = 0;
        if (second) {
            for (unsigned n = 0; n < 48; ++n) { r.Step(); DrainSnapshots(r); }
            driver::DriverSnapshot prior; KM3_REQUIRE(r.bindings[0]->ReadSnapshot(1, prior));
            KM3_REQUIRE(prior.target_fields & driver::FieldMask(driver::ValueField::PositionDeg));
            previous = prior.target.position_deg;
            for (unsigned i = 0; i < 4; ++i) {
                const auto events = r.Events(i);
                KM3_REQUIRE(std::any_of(events.begin(), events.end(), [](const auto& e) { return e.phase == driver::Phase::Confirmed; }));
                const auto command = r.Command(i, 200000, 2);
                if (!i) original_deadline = command.deadline_mono_us;
                KM3_REQUIRE(r.bindings[i]->Submit(command));
            }
        }
        struct Gate { NativeRig* rig; driver::DriverSnapshot observed{}; bool stop; bool entered = false; std::uint64_t expiry = 0; } gate{&r, {}, stop, false, original_deadline};
        // Wait past the original immutable lease; submit no replacement.
        r.owner->SetTestHooks({[](void* p) {
            auto& g = *static_cast<Gate*>(p); g.entered = true;
            if (!g.rig->bindings[0]->ReadSnapshot(1, g.observed)) std::abort();
            if (g.stop) (void)g.rig->bindings[0]->RequestStop({1, driver::StopReason::Emergency, MonotonicUs() + 100000});
            else WaitUntil(g.expiry + 1000);
        }, nullptr, &gate});
        const auto sends = r.transport.tx[1].size(); r.Step();
        KM3_REQUIRE(gate.entered); KM3_CHECK_EQ(r.transport.tx[1].size(), sends);
        const auto mask = driver::FieldMask(driver::ValueField::PositionDeg);
        KM3_CHECK_EQ(gate.observed.target_fields & mask, second ? mask : 0u);
        if (second) KM3_CHECK_EQ(gate.observed.target.position_deg, previous);
        r.owner->SetTestHooks({}); r.owner->StepForTesting();
        driver::DriverSnapshot canceled; KM3_REQUIRE(r.bindings[0]->ReadSnapshot(1, canceled));
        KM3_CHECK_EQ(canceled.target_fields & mask, second ? mask : 0u);
        if (second) KM3_CHECK_EQ(canceled.target.position_deg, previous);
        KM3_CHECK_EQ(canceled.sample_seq, gate.observed.sample_seq);
        KM3_CHECK_EQ(canceled.sample_mono_us, gate.observed.sample_mono_us);
        KM3_CHECK_EQ(canceled.received_mono_us, gate.observed.received_mono_us);
        std::printf("target second=%u stop=%u barrier_mask=%u target=%.6f canceled_mask=%u target=%.6f previous=%.6f sends=%zu->%zu\n",
            second, stop, gate.observed.target_fields, gate.observed.target.position_deg,
            canceled.target_fields, canceled.target.position_deg, previous, sends, r.transport.tx[1].size());
    }
}
KM3_TEST(owner_B_admitted_target_survives_Unknown_without_new_measurement) {
    NativeRig r(0); r.InitialDisabled();
    for (unsigned i = 0; i < 4; ++i) KM3_REQUIRE(r.bindings[i]->Submit(r.Command(i)));
    r.Step(); DrainSnapshots(r); r.Step(); DrainSnapshots(r);
    r.Step(); DrainSnapshots(r);
    driver::DriverSnapshot before;
    std::pair<NativeRig*, driver::DriverSnapshot*> context{&r, &before};
    r.owner->SetTestHooks({[](void* p) {
        auto& c = *static_cast<std::pair<NativeRig*, driver::DriverSnapshot*>*>(p);
        if (!c.first->bindings[0]->ReadSnapshot(1, *c.second)) std::abort();
    }, nullptr, &context});
    r.transport.fail_b = true; r.Step();
    driver::DriverSnapshot after; KM3_REQUIRE(r.bindings[0]->ReadSnapshot(1, after));
    KM3_CHECK_EQ(before.target_fields, 0u);
    KM3_CHECK(after.target_fields & driver::FieldMask(driver::ValueField::PositionDeg));
    KM3_CHECK(std::abs(after.target.position_deg - 1) < .1);
    KM3_CHECK_EQ(after.sample_seq, before.sample_seq);
    KM3_CHECK_EQ(after.sample_mono_us, before.sample_mono_us);
    KM3_CHECK_EQ(after.received_mono_us, before.received_mono_us);
    const auto events = r.Events();
    KM3_CHECK(std::any_of(events.begin(), events.end(), [](const auto& e) { return e.phase == driver::Phase::Sent; }));
    KM3_CHECK(std::any_of(events.begin(), events.end(), [](const auto& e) { return e.phase == driver::Phase::Unknown; }));
    KM3_CHECK(std::none_of(events.begin(), events.end(), [](const auto& e) { return e.phase == driver::Phase::Confirmed; }));
}
KM3_TEST(owner_A_startup_alarm_remains_observable_without_repeated_control) {
    for (bool fault : {false, true}) for (bool policy : {false, true}) {
        NativeRig r(1, 0, policy);
        r.transport.persistent_a_alarm = true;
        r.transport.sw = fault ? 0x08 : 0xa7;
        r.transport.Set("error_code_object", 0x2312);
        r.transport.Set("error_register", 0x11);
        r.InitialDisabled();
        driver::DriverSnapshot previous;
        KM3_REQUIRE(r.bindings[0]->ReadSnapshot(1, previous));
        KM3_CHECK(previous.sample_seq > 0);
        KM3_CHECK(!r.bindings[0]->Ready());
        for (unsigned epoch = 0; epoch < 2; ++epoch) {
            const auto begin = r.transport.tx[0].size();
            r.Step();
            unsigned sw = 0, error = 0, reg = 0;
            for (auto i = begin; i < r.transport.tx[0].size(); ++i) {
                const auto& f = r.transport.tx[0][i];
                if (f.data[0] != 0x40) continue;
                const unsigned index = unsigned(f.data[1]) | (unsigned(f.data[2]) << 8);
                sw += index == 0x6041; error += index == 0x603f; reg += index == 0x1001;
            }
            KM3_CHECK(sw > 0 && error > 0 && reg > 0);
            driver::DriverSnapshot current;
            KM3_REQUIRE(r.bindings[0]->ReadSnapshot(1, current));
            std::printf("startup fake fault=%u policy=%u epoch=%u status=%04x reads=%u/%u/%u seq=%llu->%llu time=%llu->%llu\n",
                fault, policy, epoch, r.transport.sw, sw, error, reg,
                static_cast<unsigned long long>(previous.sample_seq),
                static_cast<unsigned long long>(current.sample_seq),
                static_cast<unsigned long long>(previous.sample_mono_us),
                static_cast<unsigned long long>(current.sample_mono_us));
            KM3_CHECK(current.sample_seq > previous.sample_seq);
            KM3_CHECK(current.sample_mono_us > previous.sample_mono_us);
            KM3_CHECK(current.validity == driver::Validity::Fault);
            KM3_CHECK(!r.bindings[0]->Ready());
            previous = current;
        }
        unsigned writes = 0, quick_stops = 0, other = 0;
        for (const auto& f : r.transport.tx[0]) {
            if (f.data[0] == 0x40) continue;
            ++writes;
            const unsigned index = unsigned(f.data[1]) | (unsigned(f.data[2]) << 8);
            if ((f.data[0] & 0xe0) == 0x20 && index == 0x6040 && NativeTransport::Word(f) == 2)
                ++quick_stops;
            else ++other;
        }
        KM3_CHECK_EQ(quick_stops, policy ? 1u : 0u);
        KM3_CHECK_EQ(writes, quick_stops);
        KM3_CHECK_EQ(other, 0u);
    }
}
KM3_TEST(owner_A_failed_initial_read_remains_sealed) {
    NativeRig r(1);
    r.transport.silence_a = true;
    r.InitialDisabled();
    const auto sends = r.transport.tx[0].size();
    const auto receives = r.transport.receive_calls[0];
    KM3_CHECK(sends > 0);
    KM3_CHECK(!r.bindings[0]->Ready());
    r.Step(); r.Step();
    KM3_CHECK_EQ(r.transport.tx[0].size(), sends);
    KM3_CHECK_EQ(r.transport.receive_calls[0], receives);
    KM3_CHECK_EQ(r.owner->PhysicalActionAttemptsForTesting(), 0u);
}
KM3_TEST_MAIN()
