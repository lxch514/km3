#include "km3/clock.hpp"
#include "km3/security.hpp"
#include <openssl/sha.h>
#include "lift_p3g_fixture.hpp"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>
using namespace km3;
using namespace km3::lift;
using namespace km3::lift::p3g;
namespace pt = km3::lift::pipeline_test;
namespace {
using Json = nlohmann::json;
unsigned Index(const CanFrame& f) {
    return f.data[1] | (unsigned(f.data[2]) << 8);
}
std::uint32_t Word(const CanFrame& f) {
    return std::uint32_t(f.data[4]) | (std::uint32_t(f.data[5]) << 8) |
           (std::uint32_t(f.data[6]) << 16) | (std::uint32_t(f.data[7]) << 24);
}
void Check(bool value, const std::string& name) {
    ++km3test::CheckCount();
    if (!value)
        km3test::ReportFailure(__FILE__, __LINE__, name);
}
Options Four() {
    Options o;
    o.core = false;
    o.four_pmmp = true;
    o.observe_sdk = true;
    return o;
}
std::vector<ScriptEvent> Events(const Fixture& f, ScriptEventKind kind, unsigned node,
                                std::uint32_t script = 0) {
    std::vector<ScriptEvent> out;
    for (const auto& e : f.ScriptEvents())
        if (e.kind == kind && e.node == node && (!script || e.script_id == script))
            out.push_back(e);
    return out;
}
unsigned Downloads(const Fixture& f, unsigned node, std::uint64_t from = 0, unsigned index = 0,
                   std::uint32_t value = UINT32_MAX) {
    unsigned count = 0;
    for (const auto& m : f.Modules())
        if (m.at >= from && m.send && m.enter && !m.frame.fd && m.frame.id == 0x600 + node &&
            (m.frame.data[0] & 0xe0) == 0x20 && (!index || Index(m.frame) == index) &&
            (value == UINT32_MAX || Word(m.frame) == value))
            ++count;
    return count;
}
unsigned ActualTx(const Fixture& f, unsigned node, unsigned index, std::uint32_t value) {
    unsigned count = 0;
    for (const auto& e : f.Child())
        if (e.kind == pt::Kind::Tx && !e.packet.frame.fd && e.packet.frame.id == 0x600 + node &&
            Index(e.packet.frame) == index && (e.packet.frame.data[0] & 0xe0) == 0x20 &&
            Word(e.packet.frame) == value)
            ++count;
    return count;
}
const Observation* Submit(const Fixture& f, unsigned node, std::uint64_t from = 0) {
    for (const auto& o : f.Observations())
        if (o.kind == Observation::Submit && o.instance == node && o.at >= from && o.ticket)
            return &o;
    return nullptr;
}
const Observation* TerminalEvent(const Fixture& f, unsigned node, driver::CommandTicket ticket) {
    for (const auto& o : f.Observations())
        if (o.kind == Observation::Result && o.instance == node && o.result.ticket == ticket &&
            (o.result.phase == driver::Phase::Failed || o.result.phase == driver::Phase::Unknown ||
             o.result.phase == driver::Phase::Confirmed))
            return &o;
    return nullptr;
}
bool Confirmed(Fixture& f, unsigned node, const std::string& assertion) {
    const auto before = MonotonicUs();
    const bool sent = f.SendIpc(node, "1.0");
    const auto id = f.IpcId();
    const bool arrived = sent && f.Wait([&] { return f.Terminal(id) != nullptr; }, 1000000);
    const auto* result = f.Terminal(id);
    const auto* submitted = Submit(f, node, before);
    const auto* terminal = submitted ? TerminalEvent(f, node, submitted->ticket) : nullptr;
    const bool okay = arrived && f.Ack(id) && f.Ack(id)->accepted() && result &&
                      result->success() && result->data().count("completion_basis") &&
                      result->data().at("completion_basis") == "feedback_reached" && terminal &&
                      terminal->result.phase == driver::Phase::Confirmed &&
                      terminal->result.completion_basis == driver::CompletionBasis::FeedbackReached;
    Check(okay, assertion);
    std::ofstream(f.Output() + "/command-" + id + ".json") << Json{
        {"id", id},
        {"node", node},
        {"sent", sent},
        {"ticket", submitted ? submitted->ticket : 0},
        {"confirmed", okay},
        {"at", before},
        {"terminal", result ? result->ShortDebugString() : ""}}.dump(2);
    return okay;
}
void NoForbiddenTraffic(const Fixture& f) {
    for (const auto& e : f.Child())
        if (e.kind == pt::Kind::Tx) {
            const auto& frame = e.packet.frame;
            if (!frame.fd) {
                KM3_CHECK(frame.id >= 0x601 && frame.id <= 0x604);
                KM3_CHECK(!(Index(frame) == 0x6040 && (frame.data[0] & 0xe0) == 0x20 &&
                            (Word(frame) & 0x80)));
            } else {
                for (unsigned j = 1; j <= 6; ++j) {
                    const auto offset = 2 + 10 * (j - 1);
                    const bool special =
                        std::all_of(frame.data.begin() + offset, frame.data.begin() + offset + 9,
                                    [](auto x) { return x == 0xff; });
                    KM3_CHECK(!(special &&
                                (frame.data[offset + 9] == 0xfc || frame.data[offset + 9] == 0xfd ||
                                 frame.data[offset + 9] == 0xef)));
                }
            }
        }
}
void SharedProof(Fixture& f, bool expect_submit = true) {
    std::set<std::uint64_t> owners, helpers, modules;
    std::array<unsigned, 4> methods{};
    unsigned parent_tx = 0, parent_rx = 0;
    for (const auto& a : f.ApiSamples()) {
        if (a.method < 4)
            ++methods[a.method];
        KM3_CHECK(a.source == 0);
    }
    for (const auto& e : f.Child())
        if (e.kind == pt::Kind::Tx && !e.packet.frame.fd) {
            owners.insert(e.tid);
            helpers.insert(e.packet.generation.helper);
            modules.insert(e.packet.generation.module);
            KM3_CHECK(e.physical == 1 && e.packet.slot == 0);
        }
    for (const auto& m : f.Modules()) {
        if (m.send && m.enter)
            ++parent_tx;
        if (!m.send && !m.enter && m.has_frame)
            ++parent_rx;
    }
    KM3_CHECK(owners.size() == 1 && helpers.size() == 1 && modules.size() == 1);
    KM3_CHECK(parent_tx > 0 && parent_rx > 0);
    KM3_CHECK(!f.SdkEvents().empty());
    KM3_CHECK(methods[2] > 0 && methods[3] > 0);
    Check(expect_submit ? methods[0] > 0 : methods[0] == 0,
          expect_submit ? "REAL_ORDINARY_SUBMIT_POSITIVE_CONTROL"
                        : "NEGATIVE_FIXTURE_ZERO_ACTUAL_SUBMIT");
    for (unsigned node = 1; node <= 4; ++node) {
        const auto complete = Events(f, ScriptEventKind::Complete, node);
        KM3_CHECK(!complete.empty());
        for (const auto& e : complete) KM3_CHECK(e.mask == 1023 && e.reply.id == 0x580 + node);
    }
    NoForbiddenTraffic(f);
    std::ofstream(f.Output() + "/shared-proof.json") << Json{
        {"sdk_events", f.SdkEvents().size()},
        {"api_methods", methods},
        {"owner_tids", owners},
        {"helpers", helpers},
        {"modules", modules},
        {"parent_tx", parent_tx},
        {"parent_rx", parent_rx},
        {"ordinary_h", true},
        {"ordinary_submit_expected", expect_submit}}.dump(2);
}
void ExplicitUnapprovedStop(Fixture& f) {
    const auto prior_sequence = f.State().safety_event_seq();
    const auto prior_count = f.State().stop_request_count();
    KM3_CHECK(f.StopIpc());
    const auto id = f.IpcId();
    KM3_CHECK(f.Wait(
        [&] {
            return f.Ack(id) && f.Terminal(id) && f.State().safety_event_seq() > prior_sequence &&
                   f.State().stop_outcomes_size() == 5;
        },
        500000));
    const auto* result = f.Terminal(id);
    Check(result && !result->success() && result->error_code() == "ECOMMAND_REJECTED" &&
              result->data().count("execution_state") &&
              result->data().at("execution_state") == "unknown" &&
              result->data().count("completion_basis") &&
              result->data().at("completion_basis") == "unconfirmed",
          "UNAPPROVED_ESTOP_REAL_IPC_RESULT_UNKNOWN_UNCONFIRMED");
    std::set<unsigned> instances;
    for (const auto& outcome : f.State().stop_outcomes()) {
        KM3_CHECK_EQ(outcome.execution_state(), std::string("unknown"));
        KM3_CHECK_EQ(outcome.completion_basis(), std::string("unconfirmed"));
        KM3_CHECK_EQ(outcome.error_code(), std::string("ECOMMAND_REJECTED"));
        KM3_CHECK(outcome.event_seq() > 0);
        instances.insert(outcome.instance_id());
    }
    Check(instances == std::set<unsigned>{1, 2, 3, 4, 5},
          "UNAPPROVED_ESTOP_ALL_FIVE_REAL_STOP_OUTCOMES");
    bool blocker = false, stop_unknown = false;
    if (f.State().has_message() && f.State().message().has_status()) {
        const auto& status = f.State().message().status();
        KM3_CHECK(status.estop_latched());
        for (const auto& value : status.estop_clear_blockers())
            blocker |= value.find("no_stop_predicate") != std::string::npos;
        for (const auto& reason : status.estop_reasons()) stop_unknown |= reason == "stop_unknown";
    }
    KM3_CHECK(blocker && stop_unknown);
    KM3_CHECK_EQ(f.State().stop_request_count(), prior_count);
    KM3_CHECK_EQ(prior_count, std::uint64_t{0});
    unsigned actual_stop = 0, actions = 0;
    for (const auto& o : f.Observations())
        if (o.kind == Observation::Stop)
            ++actual_stop;
    for (unsigned node = 1; node <= 4; ++node) actions += Downloads(f, node);
    KM3_CHECK_EQ(actual_stop, 0U);
    KM3_CHECK_EQ(actions, 0U);
    std::ofstream(f.Output() + "/unapproved-estop-domain.json") << Json{
        {"id", id},
        {"scope", "real IPC safety result and pipeline outcomes; no Binding stop"},
        {"ack", f.Ack(id) ? f.Ack(id)->ShortDebugString() : "not observed"},
        {"result", result ? result->ShortDebugString() : "not observed"},
        {"state", f.State().ShortDebugString()},
        {"binding_stop_calls", actual_stop},
        {"parent_downloads", actions},
        {"stop_ticket", "N/A - policy rejected before Host/Binding"}}.dump(2);
}
void ShutdownStopProof(const Fixture& f, std::uint64_t close_at) {
    Json calls = Json::array();
    unsigned count = 0, terminals = 0;
    for (const auto& o : f.Observations())
        if (o.kind == Observation::Stop && o.at >= close_at) {
            ++count;
            Json call{
                {"at", o.at}, {"instance", o.instance}, {"ticket", o.ticket}, {"error", o.error}};
            const Observation* terminal =
                o.ticket ? TerminalEvent(f, o.instance, o.ticket) : nullptr;
            if (terminal) {
                ++terminals;
                KM3_CHECK(terminal->result.phase == driver::Phase::Unknown);
                KM3_CHECK(terminal->result.completion_basis ==
                          driver::CompletionBasis::Unconfirmed);
                KM3_CHECK(std::string(terminal->detail.message).find("no_stop_predicate") !=
                          std::string::npos);
                call["terminal"] = terminal->detail.message;
            } else
                call["terminal"] =
                    "not observed at boundary; asynchronous shutdown delivery not guaranteed";
            calls.push_back(call);
        }
    Check(count > 0, "APPROVED_SHUTDOWN_REAL_BINDING_REQUESTSTOP_POSITIVE");
    std::ofstream(f.Output() + "/shutdown-stop-domain.json") << Json{
        {"scope", "actual Shutdown calls after advisory/negative window; invocation only"},
        {"close_at", close_at},
        {"calls", calls},
        {"observed_terminals", terminals},
        {"mechanical_stop_proven", false}}.dump(2);
}
void CalFault(unsigned which, bool late, const std::string& helper, const std::string& evidence) {
    const unsigned node = which + 1, healthy = node % 4 + 1;
    const unsigned index = which < 2 ? 0x608f : 0x6091, sub = which % 2 + 1;
    const std::uint32_t v1[4] = {12000, 2, 3, 5};
    Fixture f("cal-" + std::to_string(node) + (late ? "-late" : "-drop"), helper, evidence, Four());
    KM3_REQUIRE(f.Wait([&] { return f.Ready(1) && f.Ready(2) && f.Ready(3) && f.Ready(4) && !Events(f, ScriptEventKind::Complete, node).empty(); }));
    KM3_REQUIRE(!Events(f, ScriptEventKind::Complete, node).empty());
    FaultRule rule;
    rule.script_id = 1;
    rule.node = node;
    rule.index = index;
    rule.sub = sub;
    rule.gate_epoch = true;
    rule.effect = late ? ReplyEffect::Late : ReplyEffect::Drop;
    rule.delay_us = late ? 75000 : 0;
    rule.update_index = index;
    rule.update_sub = sub;
    rule.update_value = 2 * v1[which];
    struct CalSubmitReleaseCleanup {
        Fixture& fixture;
        ~CalSubmitReleaseCleanup() { fixture.CancelSubmitRelease(1); }
    } release_cleanup{f};
    driver::DriverCommand expected{};
    expected.instance_id = node;
    expected.operation = driver::Operation::SetLiftPositionMm;
    expected.payload.kind = driver::PayloadKind::Position;
    expected.payload.value = 1.0F;
    KM3_REQUIRE(f.ScriptReleaseOnSubmit(rule, expected));
    KM3_REQUIRE(f.WaitSignals(
        [&] { return !Events(f, ScriptEventKind::GateEntered, node, 1).empty(); },
        MonotonicUs() + 200000));
    const auto gate = Events(f, ScriptEventKind::GateEntered, node, 1).front();
    const auto command_at = MonotonicUs();
    // Keep the 15ms admission allowance and the original child TX+20ms gate.
    // Only native Submit timestamps prove that admission occurred inside them.
    const auto admission_deadline = std::min(command_at + 15000, gate.tx_at + 20000);
    KM3_CHECK(f.SendIpc(node, "1.0", admission_deadline));
    const auto id = f.IpcId();
    (void)f.WaitSignals([&] { return Submit(f, node, command_at) != nullptr; },
                        admission_deadline);
    const auto* inside_submit = Submit(f, node, command_at);
    const auto admitted_ticket = inside_submit ? inside_submit->ticket : 0;
    const auto submit_entry = inside_submit ? inside_submit->at : 0;
    const auto submit_return = inside_submit ? inside_submit->exit_at : 0;
    const bool admitted = inside_submit && !inside_submit->error && admitted_ticket &&
                          submit_return < admission_deadline;
    Check(admitted, "PRE_ACTION_REAL_ORDINARY_TICKET_ADMITTED_INSIDE_GATE");
    // The existing boundary producer releases only after the genuine successful
    // Submit returns. Main observes its ACK within ReleaseReply's original 20ms.
    const bool released = f.WaitSignals([&] { return f.SubmitReleaseDone(1); },
                                        MonotonicUs() + 20000);
    KM3_CHECK(released);
    const auto releases = Events(f, ScriptEventKind::Release, node, 1);
    const auto expired = Events(f, ScriptEventKind::Expired, node, 1);
    unsigned triggered = 0, enqueued = 0, cleanup = 0, errors = 0;
    bool causal = false;
    for (const auto& e : f.SubmitReleaseCopies()) {
        if (e.script_id != 1) continue;
        triggered += e.kind == SubmitReleaseKind::SubmitReturned;
        enqueued += e.kind == SubmitReleaseKind::ReleaseEnqueued;
        cleanup += e.kind == SubmitReleaseKind::CleanupEnqueued;
        errors += e.kind == SubmitReleaseKind::Error;
        if (e.kind == SubmitReleaseKind::ReleaseEnqueued && releases.size() == 1)
            causal = e.outside_guard && e.ticket == admitted_ticket &&
                e.submit_entry == submit_entry && e.submit_return == submit_return &&
                e.instance == node && e.command.instance_id == node &&
                e.command.operation == expected.operation &&
                e.command.payload.kind == expected.payload.kind && e.command.payload.value == 1.0F &&
                e.generation == gate.packet.generation && e.gate.tx_at == gate.tx_at &&
                e.submit_return <= e.enqueue_at && e.enqueue_at <= releases.front().at &&
                e.release_sequence == e.arm_sequence + 1 &&
                releases.front().sequence == e.release_sequence;
    }
    Check(admitted && released && triggered == 1 && enqueued == 1 && !cleanup && !errors &&
              causal && releases.size() == 1 && releases.front().at < gate.tx_at + 20000 &&
              expired.empty(),
          "PRE_ACTION_REAL_SUBMIT_CAUSES_ONE_RELEASE_INSIDE_ORIGINAL_GATE");
    KM3_CHECK(f.Wait([&] { return f.Terminal(id) != nullptr; }, 500000));
    const auto* submitted = Submit(f, node, command_at);
    const auto ticket = submitted ? submitted->ticket : 0;
    const auto* terminal = TerminalEvent(f, node, ticket);
    Check(ticket && terminal && terminal->result.phase == driver::Phase::Failed &&
              terminal->result.completion_basis == driver::CompletionBasis::Unconfirmed &&
              Downloads(f, node, gate.at) == 0,
          "PRE_ACTION_FAILED_ZERO_ACTUAL_PARENT_ACTION");
    const auto failed_at = terminal ? terminal->at : 0;
    const auto matches = Events(f, ScriptEventKind::Match, node, 1);
    Check(matches.size() == 1 && matches.front().hits == 1, "ALL_SELECTED_BRANCHES_HIT_EXACTLY");
    Confirmed(f, healthy, "OTHER_NODE_REAL_GOAL_CONFIRMED_AFTER_FAULT");
    f.Poll(200);
    unsigned selected_rx = 0;
    bool overlap = false;
    std::uint64_t late_at = 0;
    if (!matches.empty()) {
        const auto& hit = matches.front();
        for (const auto& e : f.Child())
            if (e.kind == pt::Kind::Rx && e.at >= hit.tx_at && e.packet.frame.id == 0x580 + node &&
                Index(e.packet.frame) == index && e.packet.frame.data[3] == sub) {
                ++selected_rx;
                late_at = e.at;
                KM3_CHECK(Word(e.packet.frame) == 2 * v1[which]);
                KM3_CHECK(e.at >= hit.tx_at + 75000 && e.at > failed_at);
            }
        for (const auto& e : Events(f, ScriptEventKind::Delivered, node, 1)) {
            if (e.reply.id == 0x580 + node && Index(e.reply) == index && e.reply.data[3] == sub &&
                e.waiting.id >= 0x601 && e.waiting.id <= 0x604 && e.waiting.id != 0x600 + node &&
                e.waiting.data[0] == 0x40) {
                for (const auto& raw : f.Child())
                    if (raw.kind == pt::Kind::Rx && raw.at >= e.at &&
                        raw.packet.frame.id == e.reply.id && raw.packet.frame.data == e.reply.data)
                        overlap = true;
            }
        }
    }
    Check(selected_rx == (late ? 1u : 0u), "GENUINE_SELECTED_REPLY_DROP_OR_LATE_LEDGER");
    if (late)
        Check(overlap, "LATE_FAULT_NODE_FRAME_DURING_OTHER_NODE_UPLOAD_WAIT");
    Check(!f.Ready(node) && Downloads(f, node, gate.at) == 0,
          "QUARANTINE_NO_RETRY_ENABLE_GOAL_OR_REVIVAL");
    unsigned terminals = 0;
    for (const auto& o : f.Observations())
        if (o.kind == Observation::Result && o.result.ticket == ticket &&
            (o.result.phase == driver::Phase::Failed || o.result.phase == driver::Phase::Unknown ||
             o.result.phase == driver::Phase::Confirmed))
            ++terminals;
    KM3_CHECK_EQ(terminals, 1U);
    for (const auto& e : Events(f, ScriptEventKind::Complete, node))
        KM3_CHECK(e.epoch < gate.epoch);
    std::ofstream(f.Output() + "/fault-proof.json") << Json{
        {"node", node},
        {"healthy", healthy},
        {"index", index},
        {"sub", sub},
        {"late", late},
        {"gate_at", gate.at},
        {"epoch", gate.epoch},
        {"ticket", ticket},
        {"failed_at", failed_at},
        {"selected_hits", matches.size()},
        {"selected_rx", selected_rx},
        {"late_at", late_at},
        {"cross_node_wait_overlap", overlap},
        {"parent_actions", Downloads(f, node, gate.at)}}.dump(2);
    f.Close();
    SharedProof(f);
}
void CalV2(unsigned which, const std::string& helper, const std::string& evidence) {
    const unsigned node = which + 1, index = which < 2 ? 0x608f : 0x6091, sub = which % 2 + 1;
    const std::uint32_t v1[4] = {12000, 2, 3, 5};
    const std::uint32_t goal = which == 0 || which == 3 ? 2500 : 625;
    Fixture f("cal-" + std::to_string(node) + "-v2", helper, evidence, Four());
    // Snapshot readiness and child evidence cross independent copied queues.
    // Wait for both prerequisites before immediately inspecting Complete below.
    KM3_REQUIRE(f.Wait([&] {
        return f.Ready(1) && f.Ready(2) && f.Ready(3) && f.Ready(4) &&
               !Events(f, ScriptEventKind::Complete, node).empty();
    }));
    const auto first = Events(f, ScriptEventKind::Complete, node);
    KM3_CHECK(!first.empty());
    FaultRule rule;
    rule.script_id = 2;
    rule.node = node;
    rule.index = index;
    rule.sub = sub;
    rule.update_index = index;
    rule.update_sub = sub;
    rule.update_value = 2 * v1[which];
    rule.effect = ReplyEffect::Pass;
    KM3_CHECK(f.Script(rule));
    KM3_CHECK(f.Wait(
        [&] {
            const auto updates = Events(f, ScriptEventKind::Updated, node, 2);
            if (updates.empty())
                return false;
            unsigned n = 0;
            for (const auto& e : Events(f, ScriptEventKind::Complete, node))
                if (e.epoch >= updates.front().epoch)
                    ++n;
            return n >= 2;
        },
        500000));
    const auto updates = Events(f, ScriptEventKind::Updated, node, 2);
    const auto epoch = updates.empty() ? UINT64_MAX : updates.front().epoch;
    unsigned successful = 0;
    for (const auto& complete : Events(f, ScriptEventKind::Complete, node))
        if (complete.epoch >= epoch) {
            std::array<std::uint32_t, 4> values{};
            unsigned mask = 0;
            for (const auto& e : Events(f, ScriptEventKind::Delivered, node))
                if (e.epoch == complete.epoch && e.request.data[0] == 0x40) {
                    const auto od = Index(e.request);
                    int slot = -1;
                    if ((od == 0x608f || od == 0x6091) &&
                        (e.request.data[3] == 1 || e.request.data[3] == 2))
                        slot = (od == 0x6091 ? 2 : 0) + e.request.data[3] - 1;
                    if (slot >= 0) {
                        values[slot] = Word(e.reply);
                        mask |= 1u << slot;
                    }
                }
            bool exact = mask == 15;
            for (unsigned i = 0; i < 4; ++i) exact &= values[i] == v1[i] * (i == which ? 2 : 1);
            KM3_CHECK(exact);
            ++successful;
        }
    Check(successful >= 2, "SAME_OWNER_TWO_REAL_COMPLETE_V2_EPOCHS");
    Confirmed(f, node, "V2_REAL_GOAL_CONFIRMED_FEEDBACK_REACHED");
    const auto targets = ActualTx(f, node, 0x607a, goal);
    Check(targets == 1, "CAL_V2_GOAL_DOWNLOAD_COUNTS_EQ_" + std::to_string(goal));
    KM3_CHECK(std::abs(f.Latest(node).measured.position_mm - 1.0) < 0.01);
    KM3_CHECK_EQ(f.Latest(node).measured.position_counts, static_cast<std::int32_t>(goal));
    KM3_CHECK_EQ(ActualTx(f, node, 0x6081, goal * 2), 1U);
    KM3_CHECK_EQ(ActualTx(f, node, 0x6083, goal * 3), 1U);
    KM3_CHECK_EQ(ActualTx(f, node, 0x6084, goal * 4), 1U);
    KM3_CHECK_EQ(Events(f, ScriptEventKind::Match, node, 2).size(), std::size_t{1});
    // Explicit safety action supplies RequestStop positive coverage, after the
    // successful isolated goal window. It never clears no_stop_predicate.
    KM3_CHECK(f.StopIpc());
    KM3_CHECK(f.Wait([&] { return f.State().stop_request_count() > 0; }, 500000));
    f.Close();
    SharedProof(f);
}
void Calibration(unsigned which, const std::string& helper, const std::string& evidence) {
    CalFault(which, false, helper, evidence);
    CalFault(which, true, helper, evidence);
    CalV2(which, helper, evidence);
}
void StartupPolicy(const std::string& helper, const std::string& evidence) {
    for (unsigned hard = 0; hard < 2; ++hard)
        for (unsigned approved = 0; approved < 2; ++approved) {
            auto opts = Four();
            opts.stop_policy_approved = approved;
            opts.nodes[0].statusword = hard ? 0x0008 : 0x00a7;
            opts.nodes[0].history = 0x2312;
            opts.nodes[0].error_register = 0x11;
            Fixture f(std::string("startup-") + (hard ? "fault" : "warning") +
                          (approved ? "-approved" : "-unapproved"),
                      helper, evidence, opts);
            const bool initial =
                f.Wait([&] { return !Events(f, ScriptEventKind::Complete, 1).empty(); }, 1000000);
            Check(initial, "STARTUP_ALARM_HAS_ACTUAL_INITIAL_COMPLETE_OBSERVATION");
            const auto first = Events(f, ScriptEventKind::Complete, 1);
            if (!first.empty()) {
                KM3_CHECK_EQ(first.front().statusword, hard ? 0x0008U : 0x00a7U);
                KM3_CHECK_EQ(first.front().history, 0x2312U);
                KM3_CHECK_EQ(first.front().error_register, 0x11U);
            }
            // OwnerScheduled does not authorize native implicit actions. Advice is
            // handled by the real owner; approved advice emits exactly one QS.
            f.Poll(200);
            KM3_CHECK(!f.Ready(1));
            Check(ActualTx(f, 1, 0x6040, 2) == approved,
                  "APPROVED_ADVICE_HAS_EXACTLY_ONE_ACTUAL_QUICKSTOP");
            const auto complete = Events(f, ScriptEventKind::Complete, 1);
            unsigned repeated = 0;
            for (const auto& e : complete)
                if (!first.empty() && e.epoch > first.front().epoch)
                    ++repeated;
            Check(repeated >= 2, "STARTUP_ALARM_REPEATED_REAL_COMPLETE_OBSERVATIONS");
            // Both raw CiA402 cases remain distinct; Fault(0x0008) is never Enabled.
            bool initial_native = false;
            for (const auto& o : f.Observations())
                if (o.kind == Observation::Snapshot && o.instance == 1 && o.snapshot.sample_seq &&
                    o.snapshot.manufacturer_error == 0x2312 && o.snapshot.measured.enabled == !hard)
                    initial_native = true;
            if (!approved)
                Check(initial_native, "RAW_WARNING_ENABLED_VS_RAW_FAULT_NATIVE_DISABLED");
            if (hard)
                KM3_CHECK(!f.Latest(1).measured.enabled);
            const auto request_at = MonotonicUs();
            KM3_CHECK(f.SendIpc(1, "1.0"));
            const auto id = f.IpcId();
            KM3_CHECK(f.Wait([&] { return f.Ack(id) != nullptr; }, 500000));
            KM3_CHECK(f.Ack(id) && !f.Ack(id)->accepted());
            KM3_CHECK(Submit(f, 1, request_at) == nullptr);  // No fabricated ordinary ticket.
            f.Poll(20);
            KM3_CHECK_EQ(ActualTx(f, 1, 0x6040, 2), approved);
            KM3_CHECK_EQ(Downloads(f, 1), approved);
            KM3_CHECK_EQ(ActualTx(f, 1, 0x607a, 0), 0U);
            if (!hard && !approved)
                ExplicitUnapprovedStop(f);
            std::ofstream(f.Output() + "/startup-policy-proof.json") << Json{
                {"raw_statusword", opts.nodes[0].statusword},
                {"hard_fault", bool(hard)},
                {"native_enabled_expected", !hard},
                {"policy", bool(approved)},
                {"initial_complete", initial},
                {"complete_epochs", complete.size()},
                {"subsequent_complete_epochs", repeated},
                {"actual_quickstop", ActualTx(f, 1, 0x6040, 2)},
                {"actual_parent_downloads", Downloads(f, 1)},
                {"initial_native_snapshot_copied", initial_native},
                {"ordinary_ticket", "N/A - public admission rejected"},
                {"stop_ticket",
                 approved ? "N/A - owner advice" : "explicit unapproved only in first variant"},
                {"retained_stop_predicate", "no_stop_predicate"}}.dump(2);
            const bool healthy_control = !hard && approved;
            if (healthy_control) {
                // D22: the node1 negative window above is saved before this
                // genuine ordinary H positive control on healthy node2.
                const auto node1_actions = Downloads(f, 1);
                Confirmed(f, 2, "W02_HEALTHY_NODE2_REAL_H_POSITIVE_CONTROL");
                Check(!f.Ready(1), "W02_ALARM_NODE_UNAVAILABLE_AFTER_HEALTHY_CONTROL");
                KM3_CHECK_EQ(ActualTx(f, 1, 0x6040, 2), 1U);
                KM3_CHECK_EQ(Downloads(f, 1), node1_actions);
                KM3_CHECK_EQ(ActualTx(f, 1, 0x607a, 0), 0U);
                KM3_CHECK_EQ(ActualTx(f, 1, 0x607a, 1250), 0U);
                std::ofstream(f.Output() + "/D22-healthy-control.json") << Json{
                    {"scope", "healthy node2 after saved node1 negative window"},
                    {"actual_node2_goal_tx", ActualTx(f, 2, 0x607a, 1250)},
                    {"alarm_node1_downloads", Downloads(f, 1)},
                    {"alarm_node1_quickstop", ActualTx(f, 1, 0x6040, 2)},
                    {"alarm_node1_ready", f.Ready(1)},
                    {"budget_amendment",
                     "28+1=29s; case25s/CTest30s unchanged"}}.dump(2);
            }
            const auto close_at = MonotonicUs();
            f.Close();
            if (approved)
                ShutdownStopProof(f, close_at);
            SharedProof(f, healthy_control);
        }
}
void WarningHistory(const std::string& helper, const std::string& evidence) {
    {
        auto opts = Four();
        opts.nodes[0].history = 0x2312;
        opts.nodes[0].error_register = 0x11;
        Fixture f("history-only", helper, evidence, opts);
        const bool ready = f.Wait([&] { return f.Ready(1); }, 500000);
        const bool confirmed =
            Confirmed(f, 1, "HISTORY_ONLY_2312_IS_READY_AND_REAL_GOAL_CONFIRMED");
        Check(ready && confirmed, "HISTORY_ONLY_2312_IS_READY_AND_REAL_GOAL_CONFIRMED");
        KM3_CHECK(f.Latest(1).has_manufacturer_error && f.Latest(1).manufacturer_error == 0x2312);
        KM3_CHECK(f.StopIpc());
        KM3_CHECK(f.Wait([&] { return f.State().stop_request_count() > 0; }, 500000));
        f.Close();
        SharedProof(f);
    }
    {
        auto opts = Four();
        opts.stop_policy_approved = false;
        opts.nodes[0].statusword = 0xa7;
        opts.nodes[0].history = 0x2312;
        opts.nodes[0].error_register = 0x11;
        Fixture f("startup-warning", helper, evidence, opts);
        KM3_CHECK(f.Wait([&] { return !Events(f, ScriptEventKind::Complete, 1).empty(); }, 500000));
        KM3_CHECK(!f.Ready(1));
        KM3_CHECK(f.SendIpc(1, "1.0"));
        const auto id = f.IpcId();
        KM3_CHECK(f.Wait([&] { return f.Ack(id) != nullptr; }, 500000));
        KM3_CHECK(f.Ack(id) && !f.Ack(id)->accepted());
        KM3_CHECK_EQ(Downloads(f, 1), 0U);
        KM3_CHECK(!Submit(f, 1));
        f.Close();
        SharedProof(f, false);
    }
    {
        Fixture f("running-warning", helper, evidence, Four());
        KM3_REQUIRE(f.Wait([&] { return f.Ready(1); }));
        FaultRule rule;
        rule.script_id = 3;
        rule.node = 1;
        rule.phase = SdoPhase::MoveToGoal;
        rule.index = 0x607a;
        rule.sub = 0;
        rule.upload = false;
        rule.value_mask = UINT32_MAX;
        rule.value = 1250;
        rule.effect = ReplyEffect::WarningOverlay;
        KM3_CHECK(f.Script(rule));
        const auto request_at = MonotonicUs();
        KM3_CHECK(f.SendIpc(1, "1.0"));
        const auto id = f.IpcId();
        KM3_CHECK(f.Wait([&] { return f.Terminal(id) != nullptr; }, 1000000));
        const auto* submitted = Submit(f, 1, request_at);
        const auto* terminal = submitted ? TerminalEvent(f, 1, submitted->ticket) : nullptr;
        Check(terminal && terminal->result.phase == driver::Phase::Unknown &&
                  Downloads(f, 1, request_at) > 0,
              "RUNNING_WARNING_AFTER_ACTUAL_GOAL_TERMINAL_UNKNOWN");
        Check(Events(f, ScriptEventKind::Match, 1, 3).size() == 1,
              "ALL_SELECTED_BRANCHES_HIT_EXACTLY");
        KM3_CHECK_EQ(ActualTx(f, 1, 0x607a, 1250), 1U);
        KM3_CHECK(!f.Ready(1));
        f.Poll(200);
        KM3_CHECK(ActualTx(f, 1, 0x6040, 2) <= 1);
        bool overlay = false;
        for (const auto& e : Events(f, ScriptEventKind::Delivered, 1))
            if (e.reply.id == 0x581 && Index(e.reply) == 0x6041 && (Word(e.reply) & 0x80))
                overlay = true;
        KM3_CHECK(overlay);
        f.Close();
        SharedProof(f);
    }
}
// B1 remaining cases share the actual four-node plant and reply engine. These
// helpers only inspect copied boundary records; they never submit to a Binding.
bool SameFrame(const CanFrame& a, const CanFrame& b) {
    return a.id == b.id && a.fd == b.fd && a.dlc == b.dlc && a.data == b.data;
}
bool AllReady(const Fixture& f) {
    return f.Ready(1) && f.Ready(2) && f.Ready(3) && f.Ready(4);
}
const Observation* StopCall(const Fixture& f, unsigned node, std::uint64_t from) {
    for (const auto& o : f.Observations())
        if (o.kind == Observation::Stop && o.instance == node && o.at >= from && o.ticket &&
            !o.error) return &o;
    return nullptr;
}
bool TicketPhase(const Fixture& f, unsigned node, driver::CommandTicket ticket,
                 driver::Phase phase, bool attempted, const std::string& assertion) {
    unsigned accepted = 0, sent = 0, terminals = 0;
    const auto* result = TerminalEvent(f, node, ticket);
    for (const auto& o : f.Observations())
        if (o.kind == Observation::Result && o.instance == node && o.result.ticket == ticket) {
            accepted += o.result.phase == driver::Phase::Accepted;
            sent += o.result.phase == driver::Phase::Sent;
            terminals += o.result.phase == driver::Phase::Confirmed ||
                         o.result.phase == driver::Phase::Unknown ||
                         o.result.phase == driver::Phase::Failed;
        }
    const bool okay = ticket && accepted == 1 && sent == unsigned(attempted) && terminals == 1 &&
                      result && result->result.phase == phase &&
                      result->result.completion_basis == driver::CompletionBasis::Unconfirmed;
    Check(okay, assertion);
    return okay;
}
void FaultLedger(Fixture& f, const FaultRule& rule, std::uint64_t terminal_at, bool late,
                 bool quarantined = true) {
    const auto matches = Events(f, ScriptEventKind::Match, rule.node, rule.script_id);
    Check(matches.size() == 1 && matches.front().hits == 1,
          "ALL_SELECTED_BRANCHES_HIT_EXACTLY");
    if (matches.empty()) return;
    const auto hit = matches.front();
    KM3_CHECK(hit.phase == rule.phase && Index(hit.request) == rule.index &&
              hit.request.data[3] == rule.sub && hit.request.id == 0x600 + rule.node);
    KM3_CHECK((hit.request.data[0] == 0x40) == rule.upload);
    KM3_CHECK(hit.reply.id == 0x580 + rule.node && Index(hit.reply) == rule.index &&
              hit.reply.data[3] == rule.sub && hit.reply.data[0] != 0x80);
    unsigned tx = 0, parent = 0, sdk = 0, received = 0;
    ModuleEvent parent_enter{}, parent_return{};
    std::uint64_t selected_tx = 0, selected_rx = 0, other_tx = 0, other_rx = 0;
    for (const auto& e : f.Child()) {
        if (e.kind == pt::Kind::Tx && e.packet.request_seq == hit.packet.request_seq &&
            SameFrame(e.packet.frame, hit.request)) { ++tx; selected_tx = e.at; }
        if (e.kind == pt::Kind::Rx && e.at >= hit.tx_at &&
            SameFrame(e.packet.frame, hit.reply)) { ++received; selected_rx = e.at; }
    }
    const auto& modules = f.Modules();
    for (std::size_t i = 0; i < modules.size(); ++i) {
        const auto& enter = modules[i];
        if (!enter.send || !enter.enter || !enter.has_frame || enter.slot != 0 ||
            !SameFrame(enter.frame,hit.request)) continue;
        // Pair the next Send record on the same owner/slot. No normal Enable
        // poll outside the selected child TX's actual call interval can count.
        for (std::size_t j = i + 1; j < modules.size(); ++j) {
            const auto& leave = modules[j];
            if (!leave.send || leave.tid != enter.tid || leave.slot != enter.slot) continue;
            if (!leave.enter && leave.has_frame && SameFrame(leave.frame,enter.frame) &&
                enter.at <= selected_tx && selected_tx <= leave.at) {
                ++parent; parent_enter = enter; parent_return = leave;
            }
            break;
        }
    }
    for (const auto& e : f.SdkEvents())
        if (e.call == SdkCall::Transmit && e.phase == SdkPhase::Return && e.result == 1 &&
            e.packet.request_seq == hit.packet.request_seq && SameFrame(e.frame, hit.request))
            ++sdk;
    Check(tx == 1 && parent == 1 && sdk == 1 && parent_enter.tid &&
              parent_return.error == 0, "REAL_NODE_INDEX_SUB_FRAME_LEDGER");
    Check(received == unsigned(late), "GENUINE_SELECTED_REPLY_DROP_OR_LATE_LEDGER");
    if (late) {
        KM3_CHECK(selected_rx >= hit.tx_at + 75000 && selected_rx > terminal_at);
        // Prove actual traffic order. A remembered waiting label alone is not
        // sufficient: no matching normal RX may occur between other TX and late RX.
        for (const auto& a : f.Child()) {
            const auto& request = a.packet.frame;
            if (a.kind != pt::Kind::Tx || request.fd || request.id < 0x601 ||
                request.id > 0x604 || request.id == hit.request.id ||
                request.data[0] != 0x40 || a.at > selected_rx || a.at < hit.tx_at) continue;
            bool intervening = false; std::uint64_t normal = 0;
            for (const auto& b : f.Child()) {
                const auto& reply = b.packet.frame;
                if (b.kind != pt::Kind::Rx || reply.fd || b.at < a.at ||
                    reply.id + 0x80 != request.id || Index(reply) != Index(request) ||
                    reply.data[3] != request.data[3]) continue;
                if (b.at <= selected_rx) intervening = true;
                else if (!normal) normal = b.at;
            }
            if (!intervening && normal) { other_tx = a.at; other_rx = normal; break; }
        }
        Check(other_tx && other_tx <= selected_rx && other_rx > selected_rx,
              "LATE_FAULT_NODE_FRAME_DURING_OTHER_NODE_UPLOAD_WAIT");
    }
    unsigned retries = 0;
    for (const auto& e : f.Child())
        if (e.kind == pt::Kind::Tx && e.at > hit.tx_at &&
            SameFrame(e.packet.frame, hit.request)) ++retries;
    Check(retries == 0, "NO_RETRY_RESET_NMT");
    if (quarantined) Check(!f.Ready(rule.node), "QUARANTINE_NO_RETRY_ENABLE_GOAL_OR_REVIVAL");
    for (const auto& e : f.ScriptEvents())
        if (e.script_id == rule.script_id) KM3_CHECK(e.kind != ScriptEventKind::Expired);
    std::ofstream(f.Output() + "/fault-" + std::to_string(rule.script_id) + ".json") << Json{
        {"script",rule.script_id},{"node",rule.node},{"index",rule.index},{"sub",rule.sub},
        {"phase",unsigned(rule.phase)},{"upload",rule.upload},{"late",late},
        {"packet_seq",hit.packet.request_seq},{"selected_tx",selected_tx},{"hit_tx_at",hit.tx_at},
        {"terminal_at",terminal_at},{"selected_rx",selected_rx},{"other_actual_tx",other_tx},
        {"other_matching_normal_rx",other_rx},{"sdk_success",sdk},{"parent_calls",parent},
        {"parent_send_enter",parent_enter.at},{"parent_send_return",parent_return.at},
        {"parent_send_tid",parent_enter.tid},{"parent_send_slot",parent_enter.slot},
        {"parent_return_tid",parent_return.tid},{"parent_return_slot",parent_return.slot},
        {"parent_return_error",parent_return.error},
        {"actual_tx_count",tx},{"reply_count",received},{"retries",retries},
        {"bank_controlword",hit.controlword},{"bank_target",hit.target},
        {"bank_position",hit.position},{"bank_staged",hit.staged},{"bank_consumed",hit.consumed}
    }.dump(2);
}
struct OrdinarySubmitReleaseCleanup {
    Fixture& fixture;
    std::uint32_t id;
    bool active;
    ~OrdinarySubmitReleaseCleanup() { if (active) fixture.CancelSubmitRelease(id); }
};
struct CommandCopy {
    std::string id;
    driver::CommandTicket ticket = 0;
    std::uint64_t at = 0, terminal_at = 0;
};
CommandCopy IpcOrdinary(Fixture& f, unsigned node, const ScriptEvent* gate) {
    CommandCopy command; command.at = MonotonicUs();
    const auto admission_deadline = gate ? std::min(command.at + 15000, gate->tx_at + 20000) : 0;
    // Preserve the ordinary two-argument SendIpc path outside a child gate.
    KM3_CHECK(gate ? f.SendIpc(node, "1.0", admission_deadline) : f.SendIpc(node, "1.0"));
    command.id = f.IpcId();
    if (gate) {
        (void)f.WaitSignals([&] { return Submit(f, node, command.at) != nullptr; },
                            admission_deadline);
        const auto* submitted = Submit(f, node, command.at);
        const auto ticket = submitted ? submitted->ticket : 0;
        const auto entry = submitted ? submitted->at : 0;
        const auto returned = submitted ? submitted->exit_at : 0;
        const bool accepted = submitted && !submitted->error && ticket &&
                              returned < admission_deadline;
        Check(accepted, "PRE_ACTION_REAL_ORDINARY_TICKET_ADMITTED_INSIDE_GATE");
        // The existing boundary releases after the genuine successful Submit.
        // Main only observes its ACK within ReleaseReply's original 20ms allowance.
        const bool released = f.WaitSignals([&] { return f.SubmitReleaseDone(1); },
                                            MonotonicUs() + 20000);
        KM3_CHECK(released);
        const auto releases = Events(f, ScriptEventKind::Release, node, 1);
        const auto expired = Events(f, ScriptEventKind::Expired, node, 1);
        unsigned triggered = 0, enqueued = 0, cleanup = 0, errors = 0;
        bool causal = false;
        for (const auto& e : f.SubmitReleaseCopies()) {
            if (e.script_id != 1) continue;
            triggered += e.kind == SubmitReleaseKind::SubmitReturned;
            enqueued += e.kind == SubmitReleaseKind::ReleaseEnqueued;
            cleanup += e.kind == SubmitReleaseKind::CleanupEnqueued;
            errors += e.kind == SubmitReleaseKind::Error;
            if (e.kind == SubmitReleaseKind::ReleaseEnqueued && releases.size() == 1)
                causal = e.outside_guard && e.ticket == ticket && e.submit_entry == entry &&
                    e.submit_return == returned && e.instance == node &&
                    e.command.instance_id == node &&
                    e.command.operation == driver::Operation::SetLiftPositionMm &&
                    e.command.payload.kind == driver::PayloadKind::Position &&
                    e.command.payload.value == 1.0F && e.generation == gate->packet.generation &&
                    e.gate.tx_at == gate->tx_at && e.submit_return <= e.enqueue_at &&
                    e.enqueue_at <= releases.front().at &&
                    e.release_sequence == e.arm_sequence + 1 &&
                    releases.front().sequence == e.release_sequence;
        }
        Check(accepted && released && triggered == 1 && enqueued == 1 && !cleanup && !errors &&
                  causal && releases.size() == 1 && releases.front().at < gate->tx_at + 20000 &&
                  expired.empty(),
              "PRE_ACTION_REAL_SUBMIT_CAUSES_ONE_RELEASE_INSIDE_ORIGINAL_GATE");
        std::ofstream(f.Output() + "/pre-action-submit-release.json") << Json{
            {"node", node}, {"ticket", ticket}, {"command_at", command.at},
            {"admission_deadline", admission_deadline}, {"gate_tx_at", gate->tx_at},
            {"gate_deadline", gate->tx_at + 20000}, {"submit_entry", entry},
            {"submit_return", returned}, {"accepted", accepted}, {"released", released},
            {"causal", causal}, {"submit_triggers", triggered}, {"release_enqueues", enqueued},
            {"cleanup_enqueues", cleanup}, {"errors", errors},
            {"child_releases", releases.size()}, {"child_expired", expired.size()},
            {"child_release_at", releases.empty() ? 0 : releases.front().at}}.dump(2);
    }
    KM3_CHECK(f.Wait([&] { return f.Terminal(command.id); }, 1000000));
    const auto* submit = Submit(f, node, command.at);
    command.ticket = submit ? submit->ticket : 0;
    const auto* terminal = TerminalEvent(f, node, command.ticket);
    command.terminal_at = terminal ? terminal->at : 0;
    KM3_CHECK(f.Ack(command.id) && f.Ack(command.id)->accepted());
    return command;
}
Json SampleCopy(const driver::DriverSnapshot& s) {
    return Json{{"sample_seq",s.sample_seq},{"sample_mono_us",s.sample_mono_us},
        {"received_mono_us",s.received_mono_us},{"measured_fields",s.measured_fields},
        {"position_counts",s.measured.position_counts},{"position_mm",s.measured.position_mm},
        {"enabled",s.measured.enabled},{"speed_mps",s.measured.speed_mps},
        {"has_manufacturer_error",s.has_manufacturer_error},
        {"manufacturer_error",s.manufacturer_error}};
}
struct SuccessfulSampleCopy {
    driver::DriverSnapshot sample{};
    ScriptEvent complete{}, start{};
    std::uint64_t observation_at = 0, observation_exit = 0;
};
SuccessfulSampleCopy LastCompleteSample(const Fixture& f, unsigned node, const ScriptEvent& hit) {
    SuccessfulSampleCopy saved;
    // Enable may publish another complete sample after initial readiness. Select
    // the actual last completed epoch before the fault, not the constructor sample.
    for (const auto& e : f.ScriptEvents())
        if (e.kind == ScriptEventKind::Complete && e.node == node && e.at < hit.tx_at &&
            e.at > saved.complete.at) saved.complete = e;
    for (const auto& e : f.ScriptEvents())
        if (e.kind == ScriptEventKind::EpochStart && e.node == node &&
            e.epoch == saved.complete.epoch) saved.start = e;
    for (const auto& o : f.Observations()) {
        const auto& s = o.snapshot;
        if (o.kind == Observation::Snapshot && o.instance == node && s.sample_seq &&
            s.sample_mono_us >= saved.start.at && s.sample_mono_us <= saved.complete.at &&
            s.received_mono_us >= saved.complete.at && s.received_mono_us < hit.tx_at &&
            s.sample_seq >= saved.sample.sample_seq) {
            saved.sample = s; saved.observation_at = o.at; saved.observation_exit = o.exit_at;
        }
    }
    Check(saved.complete.at && saved.complete.mask == 1023 && saved.start.at &&
              saved.sample.sample_seq && saved.complete.epoch < hit.epoch &&
              saved.complete.reply.id == 0x580 + node &&
              saved.sample.measured.position_counts == std::int32_t(saved.complete.position),
          "LAST_ACTUAL_COMPLETE_EPOCH_AND_COPIED_SUCCESSFUL_SAMPLE_CORRELATED");
    return saved;
}
void RetainedReadSample(Fixture& f, unsigned which, unsigned node,
                        const SuccessfulSampleCopy& saved, const ScriptEvent& hit,
                        const CommandCopy& command, const std::string& checkpoint) {
    const auto current = f.Latest(node);
    const auto expected = SampleCopy(saved.sample);
    unsigned snapshots = 0, confirmed = 0, new_complete = 0;
    bool unchanged = saved.sample.sample_seq && SampleCopy(current) == expected;
    for (const auto& o : f.Observations()) {
        if (o.instance != node) continue;
        if (o.kind == Observation::Snapshot && o.at >= command.terminal_at) {
            ++snapshots; unchanged &= SampleCopy(o.snapshot) == expected;
        }
        if (o.kind == Observation::Result && o.at >= hit.tx_at &&
            (o.result.phase == driver::Phase::Confirmed ||
             o.result.completion_basis == driver::CompletionBasis::FeedbackReached)) ++confirmed;
    }
    for (const auto& e : Events(f,ScriptEventKind::Complete,node)) new_complete += e.at >= hit.tx_at;
    Check(unchanged && (snapshots || checkpoint == "after-failure") &&
              !new_complete && !confirmed && !f.Ready(node) &&
              (current.validity == driver::Validity::Fault ||
               current.validity == driver::Validity::Stale),
          which == 6 ? "FAILED_6064_AND_LATE_RETAIN_SUCCESSFUL_POSITION_SAMPLE_AND_TIMES" :
                       "FAILED_603F_AND_LATE_RETAIN_SUCCESSFUL_HISTORY_SAMPLE_AND_TIMES");
    if (which == 7) {
        // There is no activeFault field in DriverSnapshot. Raw 6041 and the real
        // snapshot/result errors distinguish history-only data from an active alarm.
        const auto* terminal = TerminalEvent(f,node,command.ticket);
        Check(saved.sample.has_manufacturer_error && saved.sample.manufacturer_error == 0x2312 &&
                  current.has_manufacturer_error && current.manufacturer_error == 0x2312 &&
                  saved.complete.history == 0x2312 && hit.history == 0x2312 &&
                  !(saved.complete.statusword & (0x80 | 8)) && !(hit.statusword & (0x80 | 8)) &&
                  current.error != ErrorCode::EDeviceError && terminal &&
                  terminal->result.error != ErrorCode::EDeviceError,
              "HISTORY_2312_VALID_VALUE_RETAINED_WITHOUT_FALSE_RAW_FAULT_WARNING_OR_ACTIVE_ALARM");
    }
    std::ofstream(f.Output()+"/retained-read-"+checkpoint+".json") << Json{
        {"checkpoint",checkpoint},{"node",node},{"ticket",command.ticket},
        {"selected_tx",hit.tx_at},{"selected_epoch",hit.epoch},
        {"last_complete_epoch",saved.complete.epoch},{"last_complete_at",saved.complete.at},
        {"actual_epoch_start_at",saved.start.at},{"copied_observation_at",saved.observation_at},
        {"copied_observation_exit",saved.observation_exit},{"last_success",expected},
        {"current",SampleCopy(current)},{"current_validity",unsigned(current.validity)},
        {"current_error",int(current.error)},{"post_terminal_snapshot_count",snapshots},
        {"post_fault_complete_epochs",new_complete},{"post_fault_feedback_confirmations",confirmed},
        {"raw_statusword_before",saved.complete.statusword},{"raw_statusword_selected",hit.statusword},
        {"limit","Copied DriverSnapshot plus actual complete epochs/raw frames; no public active-alarm field"}}
        .dump(2);
}
void ReadWriteFault(unsigned which, bool pre, bool late, const std::string& helper,
                    const std::string& evidence) {
    const unsigned node = which == 5 || which == 8 ? 2 : which == 6 || which == 9 ? 3 : 4;
    const unsigned index = which == 5 ? 0x6041 : which == 6 ? 0x6064 :
                           which == 7 ? 0x603f : which == 10 ? 0x6040 : 0x607a;
    auto options = Four();
    if (which == 7) options.nodes[node - 1].history = 0x2312;
    Fixture f("S" + std::to_string(which) + (pre ? "-pre" : "-action") +
                  (late ? "-late" : "-drop"), helper, evidence, options);
    // Ready snapshots do not imply that the independent Complete copy is drained.
    // Keep the original wait budget and require both before the initial assertions.
    KM3_REQUIRE(f.Wait([&] {
        return AllReady(f) && !Events(f, ScriptEventKind::Complete, node).empty();
    }));
    const auto initial = f.Latest(node);
    if (which == 7) {
        KM3_CHECK(initial.has_manufacturer_error && initial.manufacturer_error == 0x2312);
        KM3_CHECK(!Events(f, ScriptEventKind::Complete, node).empty());
    }
    FaultRule rule; rule.script_id = 1; rule.node = node; rule.index = index; rule.sub = 0;
    rule.upload = which <= 7; rule.gate_epoch = pre;
    rule.phase = pre ? SdoPhase::PreActionObservation : which <= 7 ? SdoPhase::ReviewPoll1 :
                 which == 8 ? SdoPhase::EnableAnchor : which == 9 ? SdoPhase::MoveToGoal :
                 SdoPhase::MoveToRisingEdge;
    if (which == 10) { rule.value_mask = 0xffff; rule.value = 31; rule.prior_bit4 = 0; }
    rule.effect = late ? ReplyEffect::Late : ReplyEffect::Drop;
    rule.delay_us = late ? 75000 : 0;
    OrdinarySubmitReleaseCleanup release_cleanup{f, 1, pre};
    if (pre) {
        driver::DriverCommand expected{};
        expected.instance_id = node;
        expected.operation = driver::Operation::SetLiftPositionMm;
        expected.payload.kind = driver::PayloadKind::Position;
        expected.payload.value = 1.0F;
        KM3_REQUIRE(f.ScriptReleaseOnSubmit(rule, expected));
    } else {
        KM3_REQUIRE(f.Script(rule));
    }
    std::uint64_t from = MonotonicUs();
    ScriptEvent gate{};
    if (pre) {
        KM3_REQUIRE(f.WaitSignals(
            [&] { return !Events(f, ScriptEventKind::GateEntered, node, 1).empty(); },
            MonotonicUs() + 200000));
        gate = Events(f, ScriptEventKind::GateEntered, node, 1).front();
        from = gate.at;
    }
    const auto command = IpcOrdinary(f, node, pre ? &gate : nullptr);
    const auto actions = Downloads(f, node, from);
    const auto assertion = which == 5 ? "PRE_ACTION_FAILED_AND_REVIEW_UNKNOWN_WITH_ACTUAL_LEDGER" :
        which <= 7 ? "POST_ENABLE_READ_ERROR_TERMINAL_UNKNOWN" :
        which <= 9 ? "ATTEMPTED_WRITE_ERROR_TERMINAL_UNKNOWN" :
        "ACTUAL_NEW_SETPOINT_EDGE_ERROR_TERMINAL_UNKNOWN";
    const bool classified = TicketPhase(f,node,command.ticket,
                                       pre ? driver::Phase::Failed : driver::Phase::Unknown,
                                       !pre,assertion);
    Check(classified && (pre ? actions == 0 : actions > 0), assertion);
    const auto matches = Events(f,ScriptEventKind::Match,node,1);
    SuccessfulSampleCopy last_success;
    if (!matches.empty()) {
        const auto hit = matches.front();
        if (which == 6 || which == 7) {
            last_success = LastCompleteSample(f,node,hit);
            RetainedReadSample(f,which,node,last_success,hit,command,"after-failure");
        }
        if (!pre && which <= 7) {
            KM3_CHECK_EQ(ActualTx(f,node,0x607a,0),1U);
            KM3_CHECK_EQ(ActualTx(f,node,0x6040,6),1U);
            KM3_CHECK_EQ(ActualTx(f,node,0x6040,7),1U);
            KM3_CHECK_EQ(ActualTx(f,node,0x6040,15),1U);
            KM3_CHECK_EQ(ActualTx(f,node,0x607a,1250),0U);
        }
        if (which == 7) {
            KM3_CHECK_EQ(hit.history,0x2312U);
            KM3_CHECK(!(hit.statusword & (0x80 | 8)));
        }
        if (which == 8) {
            KM3_CHECK_EQ(hit.target,0U);
            KM3_CHECK_EQ(ActualTx(f,node,0x607a,0),1U);
            KM3_CHECK_EQ(Downloads(f,node,from,0x6040),0U);
            KM3_CHECK_EQ(ActualTx(f,node,0x607a,1250),0U);
        }
        if (which >= 9) {
            KM3_CHECK_EQ(hit.target,1250U);
            KM3_CHECK_EQ(ActualTx(f,node,0x607a,0),1U);
            KM3_CHECK_EQ(ActualTx(f,node,0x607a,1250),1U);
            KM3_CHECK_EQ(ActualTx(f,node,0x6040,6),1U);
            KM3_CHECK_EQ(ActualTx(f,node,0x6040,7),1U);
        }
        if (which == 9) KM3_CHECK_EQ(ActualTx(f,node,0x6040,31),0U);
        if (which == 10) {
            KM3_CHECK_EQ(hit.controlword,31U); KM3_CHECK_EQ(hit.staged,std::uint64_t{1});
            KM3_CHECK_EQ(hit.consumed,std::uint64_t{0});
            KM3_CHECK_EQ(ActualTx(f,node,0x6040,31),1U);
            KM3_CHECK_EQ(Downloads(f,node,hit.tx_at,0x6040,15),0U);
        }
    }
    // The healthy command starts only after the selected member's real terminal.
    Confirmed(f,node % 4 + 1,"OTHER_NODE_REAL_GOAL_CONFIRMED_AFTER_FAULT");
    f.Poll(200);
    KM3_CHECK_EQ(Downloads(f,node,from),actions);
    FaultLedger(f,rule,command.terminal_at,late);
    if ((which == 6 || which == 7) && !matches.empty())
        RetainedReadSample(f,which,node,last_success,matches.front(),command,"after-final-200ms");
    TicketPhase(f,node,command.ticket,pre ? driver::Phase::Failed : driver::Phase::Unknown,
                !pre,assertion);
    std::ofstream(f.Output()+"/command-window.json") << Json{{"id",command.id},
        {"ticket",command.ticket},{"from",from},{"terminal_at",command.terminal_at},
        {"parent_actions",actions},{"initial_sample_seq",initial.sample_seq},
        {"initial_sample_mono_us",initial.sample_mono_us},
        {"final_sample_seq",f.Latest(node).sample_seq},
        {"final_sample_mono_us",f.Latest(node).sample_mono_us}}.dump(2);
    f.Close(); SharedProof(f);
}
void SetpointPositive(const std::string& helper, const std::string& evidence) {
    Fixture f("S10-positive",helper,evidence,Four());
    KM3_REQUIRE(f.Wait([&] { return AllReady(f); }));
    Confirmed(f,4,"NORMAL_SETPOINT_EDGE_REAL_FEEDBACK_CONFIRMED");
    KM3_CHECK_EQ(ActualTx(f,4,0x607a,1250),1U);
    KM3_CHECK_EQ(ActualTx(f,4,0x6040,31),1U);
    std::uint64_t goal = 0, rising = 0, falling = 0;
    for (const auto& e : f.Child()) {
        if (e.kind != pt::Kind::Tx || e.packet.frame.id != 0x604 ||
            (e.packet.frame.data[0] & 0xe0) != 0x20) continue;
        const auto& frame = e.packet.frame;
        if (Index(frame)==0x607a && Word(frame)==1250) goal=e.at;
        if (Index(frame)==0x6040 && Word(frame)==31) rising=e.at;
        if (rising && e.at>rising && Index(frame)==0x6040 && Word(frame)==15) falling=e.at;
    }
    std::uint64_t staged = 0, consumed = 0;
    for (const auto& e : f.ScriptEvents()) if (e.node==4) {
        staged=std::max(staged,e.staged); consumed=std::max(consumed,e.consumed);
    }
    Check(goal && goal<rising && rising<falling && staged==1 && consumed==1 &&
              f.Latest(4).measured.position_counts==1250,
          "NORMAL_GOAL_RISING_FALLING_STAGE_AND_CONSUME_EXACTLY_ONCE");
    std::ofstream(f.Output()+"/setpoint-positive.json") << Json{{"goal",goal},{"rising",rising},
        {"falling",falling},{"staged",staged},{"consumed",consumed}}.dump(2);
    f.Close(); SharedProof(f);
}
void StopWrite(bool late, const std::string& helper, const std::string& evidence) {
    Fixture f(late?"S11-late":"S11-drop",helper,evidence,Four());
    KM3_REQUIRE(f.Wait([&] { return AllReady(f); }));
    const auto ordinary_at = MonotonicUs();
    Confirmed(f,1,"PRIOR_ORDINARY_REAL_CONFIRMED_FEEDBACK_REACHED");
    const auto ordinary_id = f.IpcId();
    const auto* ordinary = Submit(f,1,ordinary_at);
    const auto ordinary_ticket = ordinary ? ordinary->ticket : 0;
    const auto saved = f.Terminal(ordinary_id) ? f.Terminal(ordinary_id)->SerializeAsString() : "";
    FaultRule rule; rule.script_id=1; rule.node=1; rule.index=0x6040; rule.sub=0;
    rule.upload=false; rule.phase=SdoPhase::ExplicitQuickStop;
    rule.value_mask=0xffff; rule.value=2;
    rule.effect=late?ReplyEffect::Late:ReplyEffect::Drop; rule.delay_us=late?75000:0;
    KM3_REQUIRE(f.Script(rule));
    const auto stop_at=MonotonicUs(); KM3_CHECK(f.StopTargetIpc(1)); const auto stop_id=f.IpcId();
    KM3_CHECK(f.Wait([&] { return f.Terminal(stop_id); },1000000));
    const auto* stop=StopCall(f,1,stop_at); const auto ticket=stop?stop->ticket:0;
    KM3_CHECK(ticket && ticket!=ordinary_ticket);
    Check(stop && stop->mailbox_epoch_observed &&
              stop->boundary_epoch_after>stop->boundary_epoch_before,
          "REAL_TARGETED_STOP_MAILBOX_EPOCH_CHANGED");
    TicketPhase(f,1,ticket,driver::Phase::Unknown,true,
                "STOP_TICKET_TERMINAL_UNKNOWN_UNCONFIRMED");
    const auto* terminal=TerminalEvent(f,1,ticket); const auto terminal_at=terminal?terminal->at:0;
    KM3_CHECK(terminal && std::string(terminal->detail.message).find("no_stop_predicate")!=
                              std::string::npos);
    const auto hits=Events(f,ScriptEventKind::Match,1,1);
    KM3_CHECK(hits.size()==1 && hits.front().controlword==2 &&
              hits.front().reply.data[0]==0x60);
    KM3_CHECK_EQ(ActualTx(f,1,0x6040,2),1U);
    Confirmed(f,2,"OTHER_NODE_REAL_GOAL_CONFIRMED_AFTER_FAULT"); f.Poll(200);
    FaultLedger(f,rule,terminal_at,late);
    const auto* prior=TerminalEvent(f,1,ordinary_ticket);
    Check(prior && prior->result.phase==driver::Phase::Confirmed &&
              prior->result.completion_basis==driver::CompletionBasis::FeedbackReached &&
              f.Terminal(ordinary_id) && f.Terminal(ordinary_id)->SerializeAsString()==saved,
          "PRIOR_ORDINARY_CONFIRMED_TERMINAL_IMMUTABLE");
    KM3_CHECK_EQ(ActualTx(f,1,0x6040,2),1U);
    f.Close(); SharedProof(f);
}
void SdoRemaining(unsigned which, const std::string& helper, const std::string& evidence) {
    if (which==10) SetpointPositive(helper,evidence);
    if (which==11) { StopWrite(false,helper,evidence); StopWrite(true,helper,evidence); return; }
    if (which==5) {
        ReadWriteFault(which,true,false,helper,evidence);
        ReadWriteFault(which,true,true,helper,evidence);
    }
    ReadWriteFault(which,false,false,helper,evidence);
    ReadWriteFault(which,false,true,helper,evidence);
}
std::string EntryHash(const Json& entry) {
    const auto bytes=entry.dump(); unsigned char hash[SHA256_DIGEST_LENGTH]{};
    SHA256(reinterpret_cast<const unsigned char*>(bytes.data()),bytes.size(),hash);
    std::string out; char pair[3];
    for (auto b:hash) { std::snprintf(pair,sizeof(pair),"%02x",b); out+=pair; }
    return out;
}
Json Entry(Fixture& f, const std::string& id) {
    const auto disk=Json::parse(f.Disk());
    return disk.at("commands").contains(id)?disk.at("commands").at(id):Json();
}
bool EntryTerminal(Fixture& f, const std::string& id) {
    const auto e=Entry(f,id); return e.is_object() && e.value("phase","")=="terminal";
}
void DurableCommand(Fixture& f,const std::string& id) {
    KM3_CHECK(f.Wait([&] { return f.Terminal(id) && EntryTerminal(f,id); },1500000));
    const auto e=Entry(f,id);
    const auto encoded=e.is_object()?e.value("result",""):"";
    const auto bytes=security::DecodeBase64(encoded); protocol::CommandResult saved;
    bool same=bytes && saved.ParseFromArray(bytes.value().data(),static_cast<int>(bytes.value().size()));
    const auto* result=f.Terminal(id);
    same=same && result && saved.command_id()==id && saved.success()==result->success() &&
         saved.error_code()==result->error_code() && saved.message()==result->message() &&
         saved.data_size()==result->data_size();
    if (same) for (const auto& item:saved.data()) {
        const auto found=result->data().find(item.first);
        same=same && found!=result->data().end() && found->second==item.second;
    }
    Check(same,"ACTUAL_FILESTORE_SAVED_TERMINAL_MATCHES_NETWORK_RESULT");
    std::ofstream(f.Output()+"/entry-"+id+".json")<<e.dump(2);
}
bool NodeOneQuickStop(const CanFrame& frame) {
    // Exclude only the actual classic expedited two-byte 6040:0 safety write.
    // Every goal, anchor, enable and other controlword still counts as a resend.
    return !frame.fd && !frame.extended && !frame.remote && frame.id == 0x601 && frame.dlc == 8 &&
           frame.data[0] == 0x2b && Index(frame) == 0x6040 && frame.data[3] == 0 &&
           (Word(frame) & 0xffffU) == 2;
}
unsigned NodeOneOrdinaryDownloads(const Fixture& f) {
    unsigned count = 0;
    for (const auto& m : f.Modules())
        if (m.send && m.enter && !m.frame.fd && m.frame.id == 0x601 &&
            (m.frame.data[0] & 0xe0) == 0x20 && !NodeOneQuickStop(m.frame))
            ++count;
    return count;
}
void NodeOneInvariant(Fixture& f, const std::string& id, const Json& saved, const std::string& hash,
                      unsigned downloads, const std::string& checkpoint) {
    const auto current = Entry(f, id);
    unsigned terminals = 0;
    for (const auto& m : f.For(id)) terminals += m.has_command_result();
    const auto* terminal = f.Terminal(id);
    Check(current == saved && EntryHash(current) == hash && terminal && terminal->success() &&
              terminal->data().count("completion_basis") &&
              terminal->data().at("completion_basis") == "feedback_reached" && terminals == 1 &&
              NodeOneOrdinaryDownloads(f) == downloads,
          "NODE1_DURABLE_CONFIRMED_ENTRY_HASH_AND_SINGLE_TERMINAL_IMMUTABLE");
    Json quick = Json::array();
    unsigned quick_count = 0;
    for (const auto& m : f.Modules())
        if (m.send && NodeOneQuickStop(m.frame)) {
            quick_count += m.enter;
            quick.push_back({{"at", m.at},
                             {"enter", m.enter},
                             {"id", m.frame.id},
                             {"dlc", m.frame.dlc},
                             {"data", m.frame.data}});
        }
    std::ofstream(f.Output() + "/node1-safety-" + checkpoint + ".json") << Json{
        {"checkpoint", checkpoint},
        {"ordinary_downloads", NodeOneOrdinaryDownloads(f)},
        {"ordinary_downloads_baseline", downloads},
        {"all_downloads", Downloads(f, 1)},
        {"quickstop_enter_count", quick_count},
        {"quickstop_module_records", quick}}.dump(2);
}
Json ExactTicketTerminal(const Observation* o) {
    if (!o) return Json();
    const auto& r=o->result;
    Json boot=Json::array(); for (auto byte:r.boot_id.bytes) boot.push_back(byte);
    return Json{{"observed_at",o->at},{"observed_exit",o->exit_at},{"ticket",r.ticket},
        {"instance",r.instance_id},{"boot",boot},{"phase",unsigned(r.phase)},
        {"basis",unsigned(r.completion_basis)},{"error",int(r.error)},
        {"has_manufacturer_error",r.has_manufacturer_error},
        {"manufacturer_error",r.manufacturer_error},{"event_mono_us",r.event_mono_us},
        {"detail_ticket",o->detail.ticket},{"detail_instance",o->detail.instance_id},
        {"detail",o->detail.message}};
}
Json NetworkTerminalCopy(const protocol::CommandResult* result) {
    if (!result) return Json();
    Json data=Json::object(); for (const auto& item:result->data()) data[item.first]=item.second;
    return Json{{"command_id",result->command_id()},{"success",result->success()},
        {"error_code",result->error_code()},{"message",result->message()},{"data",data}};
}
Json ActualRtTerminal(Fixture& f, const std::string& id) {
    const ReplyObservation* terminal = nullptr;
    unsigned terminals = 0, acks = 0;
    bool correlated = true;
    for (const auto& r : f.Replies())
        if (!r.error && r.reply.has_message() && r.reply.message().has_command_result() &&
            r.reply.message().command_result().command_id() == id) {
            ++terminals;
            if (!terminal)
                terminal = &r;
        }
    if (terminal)
        for (const auto& r : f.Replies())
            if (!r.error && r.reply.has_message() && r.reply.message().has_command_ack() &&
                r.reply.message().command_ack().command_id() == id) {
                ++acks;
                correlated = correlated && r.reply.message().command_ack().accepted() &&
                             r.reply.request_id() == terminal->reply.request_id() &&
                             r.route == terminal->route &&
                             r.reply.message().id() == r.reply.request_id() && r.at <= terminal->at;
            }
    Check(terminals == 1 && acks == 1 && correlated && terminal &&
              !terminal->reply.request_id().empty() && !terminal->route.empty() &&
              terminal->reply.message().id() == terminal->reply.request_id(),
          "ACTUAL_SUCCESSFUL_RT_ACK_AND_SINGLE_TERMINAL_REQUEST_CORRELATED");
    if (!terminal)
        return Json();
    return Json{{"at", terminal->at},
                {"tid", terminal->tid},
                {"request_id", terminal->reply.request_id()},
                {"routing_id_base64", security::EncodeBase64(std::vector<std::uint8_t>(
                                          terminal->route.begin(), terminal->route.end()))},
                {"message_id", terminal->reply.message().id()},
                {"result", NetworkTerminalCopy(&terminal->reply.message().command_result())}};
}
void PublicClassification(const Json& result, unsigned node, const std::string& phase,
                          const std::string& basis, const std::string& assertion) {
    const bool okay = result.is_object() && result.contains("data") &&
                      result.at("data").value("execution_state", "") == phase &&
                      result.at("data").value("completion_basis", "") == basis &&
                      result.at("data").value("target_id", "") == "lift.a" + std::to_string(node) &&
                      result.value("success", false) == (phase == "confirmed");
    // Nonfatal by design: the shared Finish mutant must exercise all four and STOP.
    Check(okay, assertion);
}
struct DurableTerminalCopy {
    std::string id, hash;
    unsigned node=0;
    driver::CommandTicket ticket=0;
    Json entry, network, exact_ticket, actual_rt;
};
DurableTerminalCopy CaptureDurableTerminal(Fixture& f, const std::string& id, unsigned node,
                                           driver::CommandTicket ticket, const std::string& phase,
                                           const std::string& basis) {
    DurableTerminalCopy saved;
    saved.id = id;
    saved.node = node;
    saved.ticket = ticket;
    saved.entry = Entry(f, id);
    saved.hash = EntryHash(saved.entry);
    saved.network = NetworkTerminalCopy(f.Terminal(id));
    saved.exact_ticket = ExactTicketTerminal(TerminalEvent(f, node, ticket));
    saved.actual_rt = ActualRtTerminal(f, id);
    const auto bytes =
        security::DecodeBase64(saved.entry.is_object() ? saved.entry.value("result", "") : "");
    protocol::CommandResult durable;
    const bool decoded = bytes && durable.ParseFromArray(bytes.value().data(),
                                                         static_cast<int>(bytes.value().size()));
    const auto durable_result = decoded ? NetworkTerminalCopy(&durable) : Json();
    Check(saved.actual_rt.is_object() && saved.actual_rt.at("result") == saved.network &&
              durable_result == saved.network,
          "ACTUAL_RT_SAVED_AND_NETWORK_SCALARS_AND_MAP_EQUAL");
    const auto assertion = node == 1 ? "NODE1_REAL_CORE_MM_CONFIRMED_FEEDBACK_REACHED"
                                     : "NODE2_FAILED_ZERO_ACTION_AND_NODE3_NODE4_UNKNOWN";
    PublicClassification(durable_result, node, phase, basis, assertion);
    PublicClassification(saved.network, node, phase, basis, assertion);
    PublicClassification(saved.actual_rt.is_object() ? saved.actual_rt.at("result") : Json(), node,
                         phase, basis, assertion);
    // Values are copied from the real completed command; no expected journal
    // result is constructed, including when the classification mutant is active.
    Check(ticket && saved.entry.is_object() && saved.entry.value("phase", "") == "terminal" &&
              saved.network.is_object() && saved.exact_ticket.is_object() &&
              saved.exact_ticket.value("ticket", std::uint64_t{0}) == ticket &&
              saved.exact_ticket.value("detail_ticket", std::uint64_t{0}) == ticket &&
              saved.exact_ticket.value("instance", 0U) == node &&
              saved.exact_ticket.value("detail_instance", 0U) == node,
          "ACTUAL_DURABLE_ENTRY_NETWORK_AND_EXACT_TICKET_TERMINAL_CAPTURED");
    std::ofstream(f.Output() + "/terminal-initial-" + id + ".json") << Json{
        {"id", id},
        {"node", node},
        {"ticket", ticket},
        {"entry", saved.entry},
        {"sha256", saved.hash},
        {"network", saved.network},
        {"actual_rt", saved.actual_rt},
        {"saved_result", durable_result},
        {"exact_ticket", saved.exact_ticket}}.dump(2);
    return saved;
}
void DurableTerminalInvariant(Fixture& f,const DurableTerminalCopy& saved,
                               const std::string& checkpoint) {
    const auto current=Entry(f,saved.id);
    unsigned network_count=0,ticket_count=0;
    for (const auto& m:f.For(saved.id)) network_count+=m.has_command_result();
    for (const auto& o:f.Observations())
        if (o.kind==Observation::Result && o.instance==saved.node &&
            o.result.ticket==saved.ticket &&
            (o.result.phase==driver::Phase::Confirmed || o.result.phase==driver::Phase::Failed ||
             o.result.phase==driver::Phase::Unknown)) ++ticket_count;
    const auto network=NetworkTerminalCopy(f.Terminal(saved.id));
    const auto exact_ticket=ExactTicketTerminal(TerminalEvent(f,saved.node,saved.ticket));
    const auto actual_rt=ActualRtTerminal(f,saved.id);
    Check(saved.ticket && current==saved.entry && EntryHash(current)==saved.hash &&
              network_count==1 && ticket_count==1 && network==saved.network &&
              exact_ticket==saved.exact_ticket && actual_rt==saved.actual_rt,
          "MEMBER_DURABLE_ENTRY_HASH_NETWORK_AND_EXACT_TICKET_SINGLE_TERMINAL_IMMUTABLE");
    std::ofstream(f.Output()+"/terminal-"+checkpoint+"-"+saved.id+".json")<<Json{
        {"checkpoint",checkpoint},{"id",saved.id},{"node",saved.node},{"ticket",saved.ticket},
        {"entry",current},{"sha256",EntryHash(current)},{"initial_sha256",saved.hash},
        {"network_terminal_count",network_count},{"exact_ticket_terminal_count",ticket_count},
        {"network",network},{"actual_rt",actual_rt},{"exact_ticket",exact_ticket}}.dump(2);
}
struct VolatileTerminalCopy {
    std::string id;
    unsigned node = 0;
    driver::CommandTicket ticket = 0;
    Json network, actual_rt, exact_ticket;
};
void VolatileTerminalInvariant(Fixture& f, const VolatileTerminalCopy& saved,
                               const std::string& checkpoint) {
    unsigned terminals = 0, tickets = 0;
    for (const auto& m : f.For(saved.id)) terminals += m.has_command_result();
    for (const auto& o : f.Observations())
        if (o.kind == Observation::Result && o.instance == saved.node &&
            o.result.ticket == saved.ticket &&
            (o.result.phase == driver::Phase::Confirmed ||
             o.result.phase == driver::Phase::Failed || o.result.phase == driver::Phase::Unknown))
            ++tickets;
    const auto network = NetworkTerminalCopy(f.Terminal(saved.id));
    const auto actual_rt = ActualRtTerminal(f, saved.id);
    const auto exact_ticket = ExactTicketTerminal(TerminalEvent(f, saved.node, saved.ticket));
    Check(saved.ticket && terminals == 1 && tickets == 1 && network == saved.network &&
              actual_rt == saved.actual_rt && exact_ticket == saved.exact_ticket,
          "VOLATILE_STOP_RT_NETWORK_AND_EXACT_TICKET_SINGLE_TERMINAL_IMMUTABLE");
    std::ofstream(f.Output() + "/stop-terminal-" + checkpoint + ".json") << Json{
        {"id", saved.id},
        {"ticket", saved.ticket},
        {"network", network},
        {"actual_rt", actual_rt},
        {"exact_ticket", exact_ticket},
        {"network_terminal_count", terminals},
        {"exact_ticket_terminal_count", tickets},
        {"observed_journal_entry", Entry(f, saved.id)}}.dump(2);
}
VolatileTerminalCopy CaptureVolatileStop(Fixture& f, const std::string& id, unsigned node,
                                         driver::CommandTicket ticket) {
    // STOP bypasses ordinary business journaling. Observe its real responses,
    // never wait for or require a terminal commands[] entry on the fast path.
    KM3_CHECK(f.Wait([&] { return f.Terminal(id) && TerminalEvent(f, node, ticket); }, 1500000));
    VolatileTerminalCopy saved{id,
                               node,
                               ticket,
                               NetworkTerminalCopy(f.Terminal(id)),
                               ActualRtTerminal(f, id),
                               ExactTicketTerminal(TerminalEvent(f, node, ticket))};
    Check(saved.actual_rt.is_object() && saved.actual_rt.at("result") == saved.network,
          "VOLATILE_STOP_ACTUAL_RT_AND_NETWORK_SCALARS_AND_MAP_EQUAL");
    PublicClassification(saved.network, node, "unknown", "unconfirmed",
                         "SEPARATE_QUICKSTOP_UNKNOWN_UNCONFIRMED");
    PublicClassification(saved.actual_rt.is_object() ? saved.actual_rt.at("result") : Json(), node,
                         "unknown", "unconfirmed", "SEPARATE_QUICKSTOP_UNKNOWN_UNCONFIRMED");
    Check(saved.network.is_object() &&
              saved.network.value("message", "").find("no_stop_predicate") != std::string::npos &&
              saved.exact_ticket.is_object() &&
              saved.exact_ticket.value("detail", "").find("no_stop_predicate") !=
                  std::string::npos &&
              saved.exact_ticket.value("ticket", std::uint64_t{0}) == ticket &&
              saved.exact_ticket.value("detail_ticket", std::uint64_t{0}) == ticket &&
              saved.exact_ticket.value("instance", 0U) == node &&
              saved.exact_ticket.value("detail_instance", 0U) == node,
          "VOLATILE_STOP_REAL_NO_STOP_PREDICATE_AND_EXACT_TICKET_IDENTITY");
    VolatileTerminalInvariant(f, saved, "initial");
    return saved;
}
void Members(const std::string& helper,const std::string& evidence) {
    auto options=Four(); options.core=true;
    Fixture f("M01",helper,evidence,options);
    KM3_REQUIRE(f.Wait([&] { return AllReady(f) && f.NetworkReady("lift.a1") &&
        f.NetworkReady("lift.a2") && f.NetworkReady("lift.a3") && f.NetworkReady("lift.a4"); }));
    // Keep the future node3 rule ACK/drain outside the active Direct lease.
    FaultRule goal; goal.script_id=2; goal.node=3; goal.index=0x607a; goal.sub=0;
    goal.upload=false; goal.phase=SdoPhase::MoveToGoal; goal.effect=ReplyEffect::Drop;
    KM3_REQUIRE(f.Script(goal));
    // The four commands travel independently through P256/framed TCP, real
    // Core admission/persistence and real IPC. Classification checks are nonfatal
    // so the accepted classification mutant still executes all four and STOP.
    auto one=f.Signed(1,"1.0"); const auto one_id=one.command().command_id();
    const auto one_at=MonotonicUs(); f.Send(one); DurableCommand(f,one_id);
    const auto* one_submit=Submit(f,1,one_at); const auto one_ticket=one_submit?one_submit->ticket:0;
    const auto* one_terminal=TerminalEvent(f,1,one_ticket);
    Check(one_terminal && one_terminal->result.phase==driver::Phase::Confirmed &&
              one_terminal->result.completion_basis==driver::CompletionBasis::FeedbackReached,
          "NODE1_REAL_CORE_MM_CONFIRMED_FEEDBACK_REACHED");
    const auto saved=Entry(f,one_id); const auto hash=EntryHash(saved);
    const auto one_downloads=NodeOneOrdinaryDownloads(f);
    const auto one_saved=CaptureDurableTerminal(f,one_id,1,one_ticket,"confirmed","feedback_reached");
    std::ofstream(f.Output()+"/node1-invariant.json")<<Json{{"command_id",one_id},
        {"ticket",one_ticket},{"entry",saved},{"sha256",hash},{"downloads",one_downloads}}.dump(2);

    auto two=f.Signed(2,"1.0"); const auto two_id=two.command().command_id();
    f.Gate(two_id,"pending",true); const auto two_at=MonotonicUs(); f.Send(two);
    KM3_REQUIRE(f.Wait([&] { return f.Gated(false) || f.Terminal(two_id); },1000000));
    KM3_REQUIRE(f.Gated(false));
    KM3_CHECK(!Submit(f,2,two_at) && !f.Terminal(two_id));
    f.Release(false);
    KM3_REQUIRE(f.Wait([&] { return f.Gated(true) || f.Terminal(two_id); },1000000));
    KM3_REQUIRE(f.Gated(true));
    KM3_CHECK(!Submit(f,2,two_at) && !f.Terminal(two_id));
    const auto pending_disk=Json::parse(f.Disk());
    const auto pending_read_at=MonotonicUs();
    KM3_REQUIRE(pending_disk.at("commands").contains(two_id));
    KM3_REQUIRE(pending_disk.at("commands").at(two_id).value("phase","")=="pending");
    KM3_CHECK(!Submit(f,2,two_at) && !f.Terminal(two_id));
    FaultRule read; read.script_id=1; read.node=2; read.index=0x6041; read.sub=0;
    read.phase=SdoPhase::PreActionObservation; read.gate_epoch=true; read.effect=ReplyEffect::Drop;
    struct SubmitReleaseCleanup {
        Fixture& fixture;
        ~SubmitReleaseCleanup() { fixture.CancelSubmitRelease(1); }
    } release_two{f};
    driver::DriverCommand expected_two{}; expected_two.instance_id=2;
    expected_two.operation=driver::Operation::SetLiftPositionMm;
    expected_two.payload.kind=driver::PayloadKind::Position; expected_two.payload.value=1.0F;
    KM3_REQUIRE(f.ScriptReleaseOnSubmit(read,expected_two));
    KM3_REQUIRE(f.WaitSignals([&] { return !Events(f,ScriptEventKind::GateEntered,2,1).empty(); },
                              MonotonicUs()+200000));
    const auto gate_two=Events(f,ScriptEventKind::GateEntered,2,1).front();
    const auto save_release=MonotonicUs(); f.Release(true);
    const auto gate_two_deadline=gate_two.tx_at+20000;
    (void)f.WaitSignals([&] { return Submit(f,2,two_at); },gate_two_deadline);
    // This retains ReleaseReply's original 20ms bounded observation wait. The
    // original child clock decides success even when main observes its copy late.
    const bool released_two=f.WaitSignals([&]{return f.SubmitReleaseDone(1);},MonotonicUs()+20000);
    const auto* two_submit=Submit(f,2,two_at); const auto two_ticket=two_submit?two_submit->ticket:0;
    const auto submit_two_at=two_submit?two_submit->at:0;
    const auto actual_releases=Events(f,ScriptEventKind::Release,2,1);
    const auto expired_two=Events(f,ScriptEventKind::Expired,2,1);
    unsigned triggered=0,enqueued=0,cleanup=0,errors=0,armed=0,gate_copies=0,acks=0;
    const SubmitReleaseCopy* trigger=nullptr;
    const SubmitReleaseCopy* enqueue=nullptr;
    for(const auto& e:f.SubmitReleaseCopies()) if(e.script_id==1) {
        armed+=e.kind==SubmitReleaseKind::BoundaryArm;
        gate_copies+=e.kind==SubmitReleaseKind::GateEntered;
        if(e.kind==SubmitReleaseKind::SubmitReturned) { ++triggered; trigger=&e; }
        if(e.kind==SubmitReleaseKind::ReleaseEnqueued) { ++enqueued; enqueue=&e; }
        cleanup+=e.kind==SubmitReleaseKind::CleanupEnqueued;
        errors+=e.kind==SubmitReleaseKind::Error;
        acks+=e.kind==SubmitReleaseKind::ReleaseAck;
    }
    const bool submitted_two=two_submit && !two_submit->error && two_ticket &&
        two_submit->exit_at<gate_two_deadline;
    const bool causal_two=released_two && submitted_two && actual_releases.size()==1 &&
        actual_releases.front().at<gate_two_deadline && expired_two.empty() &&
        armed==1 && gate_copies==1 && triggered==1 && enqueued==1 && acks==1 && !cleanup && !errors &&
        trigger && enqueue && trigger->outside_guard && trigger->ticket==two_ticket &&
        trigger->command.instance_id==2 && trigger->command.operation==expected_two.operation &&
        trigger->command.payload.kind==expected_two.payload.kind && trigger->command.payload.value==1.0F &&
        trigger->generation==gate_two.packet.generation && trigger->gate.tx_at==gate_two.tx_at &&
        trigger->tid==enqueue->tid && trigger->tid!=gate_two.tid &&
        trigger->submit_entry==submit_two_at && trigger->submit_return==two_submit->exit_at &&
        pending_read_at<=trigger->armed_at && trigger->armed_at<gate_two.tx_at && save_release>=gate_two.at &&
        trigger->submit_return<=enqueue->enqueue_at && enqueue->enqueue_at<=actual_releases.front().at &&
        enqueue->release_sequence==enqueue->arm_sequence+1 &&
        actual_releases.front().sequence==enqueue->release_sequence;
    std::ofstream(f.Output()+"/node2-save-gate.json")<<Json{{"command_id",two_id},
        {"pending_record",pending_disk.at("commands").at(two_id)},{"pending_read_at",pending_read_at},
        {"child_tx",gate_two.tx_at},{"gate_observed",gate_two.at},{"save_release",save_release},
        {"actual_submit",submit_two_at},{"actual_submit_return",two_submit?two_submit->exit_at:0},
        {"ticket",two_ticket},{"inside_original_20ms",submitted_two},{"causal_one_shot",causal_two},
        {"actual_child_release",actual_releases.empty()?0:actual_releases.front().at},
        {"arm_count",armed},{"gate_copy_count",gate_copies},{"submit_return_count",triggered},
        {"enqueue_count",enqueued},{"ack_count",acks},{"cleanup_count",cleanup},{"errors",errors},
        {"expired_count",expired_two.size()}}.dump(2);
    Check(causal_two,"CORE_REAL_SAVE_SUBMIT_CLOSED_ORIGINAL_20MS_GATE");
    // This timing miss is the explicit non-retry STOP boundary in the source GO.
    if (!causal_two)
        throw std::runtime_error("M01 original Core/FileStore 20ms gate did not close");
    DurableCommand(f,two_id);
    TicketPhase(f,2,two_ticket,driver::Phase::Failed,false,
                "NODE2_FAILED_ZERO_ACTION_AND_NODE3_NODE4_UNKNOWN");
    KM3_CHECK_EQ(Downloads(f,2,gate_two.at),0U);
    const auto* two_terminal=TerminalEvent(f,2,two_ticket);
    const auto two_terminal_at=two_terminal?two_terminal->at:0;
    const auto two_saved=CaptureDurableTerminal(f,two_id,2,two_ticket,"failed","unconfirmed");
    DurableTerminalInvariant(f,one_saved,"after-node2");
    DurableTerminalInvariant(f,two_saved,"after-node2");
    NodeOneInvariant(f,one_id,saved,hash,one_downloads,"after-node2");

    auto three=f.Signed(3,"1.0"); const auto three_id=three.command().command_id();
    const auto three_at=MonotonicUs(); f.Send(three); DurableCommand(f,three_id);
    const auto* three_submit=Submit(f,3,three_at);
    const auto three_ticket=three_submit?three_submit->ticket:0;
    TicketPhase(f,3,three_ticket,driver::Phase::Unknown,true,
                "NODE2_FAILED_ZERO_ACTION_AND_NODE3_NODE4_UNKNOWN");
    KM3_CHECK(Downloads(f,3,three_at)>0);
    const auto* three_terminal=TerminalEvent(f,3,three_ticket);
    const auto three_terminal_at=three_terminal?three_terminal->at:0;
    KM3_CHECK_EQ(ActualTx(f,3,0x607a,1250),1U);
    const auto three_saved=CaptureDurableTerminal(f,three_id,3,three_ticket,"unknown","unconfirmed");
    DurableTerminalInvariant(f,one_saved,"after-node3");
    DurableTerminalInvariant(f,two_saved,"after-node3");
    DurableTerminalInvariant(f,three_saved,"after-node3");
    NodeOneInvariant(f,one_id,saved,hash,one_downloads,"after-node3");

    FaultRule falling; falling.script_id=3; falling.node=4; falling.index=0x6040; falling.sub=0;
    falling.upload=false; falling.phase=SdoPhase::FinalFallingEdge;
    falling.value_mask=0xffff; falling.value=15; falling.prior_bit4=1; falling.effect=ReplyEffect::Gate;
    FaultRule quick=falling; quick.script_id=4; quick.phase=SdoPhase::ExplicitQuickStop;
    quick.value=2; quick.prior_bit4=-1; quick.effect=ReplyEffect::Drop;
    // Both original rules are ACKed before the ordinary command. Arm quick first
    // so the boundary one-shot can reserve falling Arm/Release adjacent sequences.
    KM3_REQUIRE(f.Script(quick));
    struct StopReleaseCleanup {
        Fixture& fixture;
        ~StopReleaseCleanup() { fixture.CancelSubmitRelease(3); }
    } release_four{f};
    KM3_REQUIRE(f.ScriptReleaseOnStop(falling,4,driver::StopReason::Emergency));
    auto four=f.Signed(4,"1.0"); const auto four_id=four.command().command_id();
    // Fresh independent signature is ready before the 20ms ACK window begins.
    auto stop=f.Signed(4,"0",3000,{},"motion.stop"); const auto stop_id=stop.command().command_id();
    const auto four_at=MonotonicUs(); f.Send(four);
    KM3_REQUIRE(f.WaitSignals([&] { return !Events(f,ScriptEventKind::GateEntered,4,3).empty() ||
                                     f.Terminal(four_id); },MonotonicUs()+1000000));
    KM3_REQUIRE(!Events(f,ScriptEventKind::GateEntered,4,3).empty());
    const auto gate_four=Events(f,ScriptEventKind::GateEntered,4,3).front();
    const auto stop_at=MonotonicUs(); f.Send(stop);
    const auto remaining_four=gate_four.tx_at+20000>MonotonicUs()?
                              gate_four.tx_at+20000-MonotonicUs():0;
    const bool stopped=remaining_four && f.WaitSignals([&] { return StopCall(f,4,stop_at); },gate_four.tx_at+20000);
    const auto* stop_call=StopCall(f,4,stop_at); const auto stop_ticket=stop_call?stop_call->ticket:0;
    // WaitSignals drains observations into a vector; retain values before that
    // later drain can reallocate and invalidate stop_call.
    const auto stop_copy=stop_call?*stop_call:Observation{};
    const auto epoch_before=stop_call?stop_call->boundary_epoch_before:0;
    const auto epoch_after=stop_call?stop_call->boundary_epoch_after:0;
    const bool epoch=stop_call && stop_call->mailbox_epoch_observed && epoch_after>epoch_before;
    const auto stop_call_at=stop_call?stop_call->exit_at:0;
    // Retain the original 20ms Release ACK observation allowance. The real
    // RequestStop return now publishes once on the same boundary thread, before
    // main observation or its next boundary wakeup can consume the native budget.
    const bool released_after_stop=f.WaitSignals([&]{return f.SubmitReleaseDone(3);},MonotonicUs()+20000);
    KM3_CHECK(released_after_stop);
    // The original child clock, not this later main observation, decides success.
    // ScriptLog copies the current packet, so correlate the retained request,
    // epoch and TX clock rather than inventing a network command ID in it.
    const auto actual_releases_four=Events(f,ScriptEventKind::Release,4,3);
    const auto expired_four=Events(f,ScriptEventKind::Expired,4,3);
    const bool released_four=actual_releases_four.size()==1 && expired_four.empty() &&
        gate_four.tx_at>=four_at && gate_four.phase==SdoPhase::FinalFallingEdge &&
        gate_four.request.id==0x604 && Index(gate_four.request)==0x6040 &&
        gate_four.request.data[3]==0 && Word(gate_four.request)==15 &&
        SameFrame(gate_four.packet.frame,gate_four.request) &&
        actual_releases_four.front().at>=stop_call_at &&
        actual_releases_four.front().at<gate_four.tx_at+20000 &&
        actual_releases_four.front().tx_at==gate_four.tx_at &&
        actual_releases_four.front().epoch==gate_four.epoch &&
        SameFrame(actual_releases_four.front().request,gate_four.request) &&
        actual_releases_four.front().sequence>gate_four.sequence;
    unsigned armed_four=0,gates_four=0,triggers_four=0,enqueued_four=0,acks_four=0;
    unsigned cleanup_four=0,errors_four=0,child_releases_four=0,child_expired_four=0;
    const SubmitReleaseCopy* trigger_four=nullptr;
    const SubmitReleaseCopy* enqueue_four=nullptr;
    for(const auto& e:f.SubmitReleaseCopies()) if(e.script_id==3) {
        armed_four+=e.kind==SubmitReleaseKind::BoundaryArm;
        gates_four+=e.kind==SubmitReleaseKind::GateEntered;
        if(e.kind==SubmitReleaseKind::StopReturned) { ++triggers_four; trigger_four=&e; }
        if(e.kind==SubmitReleaseKind::ReleaseEnqueued) { ++enqueued_four; enqueue_four=&e; }
        acks_four+=e.kind==SubmitReleaseKind::ReleaseAck;
        cleanup_four+=e.kind==SubmitReleaseKind::CleanupEnqueued;
        errors_four+=e.kind==SubmitReleaseKind::Error;
        child_releases_four+=e.kind==SubmitReleaseKind::ChildRelease;
        child_expired_four+=e.kind==SubmitReleaseKind::ChildExpired;
    }
    const bool causal_four=released_after_stop && stopped && epoch && released_four &&
        armed_four==1 && gates_four==1 && triggers_four==1 && enqueued_four==1 && acks_four==1 &&
        child_releases_four==1 && !child_expired_four && !cleanup_four && !errors_four &&
        trigger_four && enqueue_four && trigger_four->trigger==SubmitReleaseTrigger::Stop &&
        trigger_four->outside_guard && trigger_four->api_source==0 &&
        !trigger_four->stop_error && trigger_four->ticket==stop_ticket && trigger_four->stop.instance_id==4 &&
        trigger_four->stop.reason==driver::StopReason::Emergency &&
        trigger_four->stop.deadline_mono_us==stop_copy.stop.deadline_mono_us &&
        trigger_four->stop.deadline_mono_us>stop_call_at &&
        trigger_four->mailbox_epoch_observed && trigger_four->boundary_epoch_before==epoch_before &&
        trigger_four->boundary_epoch_after==epoch_after &&
        trigger_four->generation==gate_four.packet.generation &&
        trigger_four->stop_generation==gate_four.packet.generation &&
        trigger_four->gate.tx_at==gate_four.tx_at && trigger_four->gate.epoch==gate_four.epoch &&
        trigger_four->gate.packet.request_seq==gate_four.packet.request_seq &&
        SameFrame(trigger_four->gate.request,gate_four.request) &&
        trigger_four->armed_at<four_at && trigger_four->stop_entry==stop_copy.at &&
        trigger_four->stop_entry>=stop_at && trigger_four->stop_return==stop_call_at &&
        trigger_four->tid==enqueue_four->tid && trigger_four->tid!=gate_four.tid &&
        trigger_four->stop_return<=enqueue_four->enqueue_at &&
        enqueue_four->enqueue_at<=actual_releases_four.front().at &&
        enqueue_four->release_sequence==enqueue_four->arm_sequence+1 &&
        actual_releases_four.front().sequence==enqueue_four->release_sequence;
    std::ofstream(f.Output()+"/node4-stop-gate.json")<<Json{{"ordinary",four_id},
        {"stop",stop_id},{"gate_tx",gate_four.tx_at},{"stop_sent",stop_at},
        {"actual_stop_return",stop_call_at},{"stop_ticket",stop_ticket},
        {"boundary_epoch_before",epoch_before},{"boundary_epoch_after",epoch_after},
        {"actual_falling_bank_position",gate_four.position},{"consumed",gate_four.consumed},
        {"inside_original_20ms",stopped},{"actual_child_release_count",actual_releases_four.size()},
        {"actual_child_release",actual_releases_four.empty()?0:actual_releases_four.front().at},
        {"actual_child_release_sequence",actual_releases_four.empty()?0:actual_releases_four.front().sequence},
        {"gate_sequence",gate_four.sequence},{"gate_epoch",gate_four.epoch},
        {"gate_packet_request_seq",gate_four.packet.request_seq},{"ordinary_sent",four_at},
        {"expired_count",expired_four.size()},{"child_release_inside_original_20ms",released_four},
        {"causal_one_shot",causal_four},{"arm_count",armed_four},{"gate_copy_count",gates_four},
        {"stop_return_count",triggers_four},{"enqueue_count",enqueued_four},{"ack_count",acks_four},
        {"cleanup_count",cleanup_four},{"errors",errors_four},
        {"actual_release_copy_count",child_releases_four},{"actual_expired_copy_count",child_expired_four}}.dump(2);
    Check(stopped && epoch && stop_call_at<gate_four.tx_at+20000,
          "REAL_SIGNED_TARGETED_STOP_AND_MAILBOX_EPOCH_INSIDE_20MS_GATE");
    Check(released_four,"REAL_CHILD_RELEASE_NO_EXPIRED_INSIDE_ORIGINAL_20MS_GATE");
    Check(causal_four,"REAL_TARGETED_STOP_RETURN_CAUSES_ONE_RELEASE_OUTSIDE_GUARD");
    if (!stopped || !epoch || stop_call_at>=gate_four.tx_at+20000 || !released_four || !causal_four)
        throw std::runtime_error("M01 original signed targeted stop 20ms gate did not close");
    DurableCommand(f,four_id);
    const auto* four_submit=Submit(f,4,four_at); const auto four_ticket=four_submit?four_submit->ticket:0;
    const auto four_saved=CaptureDurableTerminal(f,four_id,4,four_ticket,"unknown","unconfirmed");
    DurableTerminalInvariant(f,one_saved,"after-node4");
    DurableTerminalInvariant(f,two_saved,"after-node4");
    DurableTerminalInvariant(f,three_saved,"after-node4");
    DurableTerminalInvariant(f,four_saved,"after-node4");
    NodeOneInvariant(f,one_id,saved,hash,one_downloads,"after-node4");
    const auto stop_saved=CaptureVolatileStop(f,stop_id,4,stop_ticket);
    for (const auto* copy:{&one_saved,&two_saved,&three_saved,&four_saved})
        DurableTerminalInvariant(f,*copy,"after-independent-stop");
    VolatileTerminalInvariant(f,stop_saved,"after-independent-stop");
    Check(four_saved.actual_rt.is_object() && stop_saved.actual_rt.is_object() &&
              four_saved.actual_rt.at("request_id")!=stop_saved.actual_rt.at("request_id"),
          "INDEPENDENT_STOP_HAS_DISTINCT_REAL_RT_REQUEST_CORRELATION");
    NodeOneInvariant(f,one_id,saved,hash,one_downloads,"after-independent-stop");
    KM3_CHECK(stop_ticket && four_ticket && stop_ticket!=four_ticket);
    TicketPhase(f,4,four_ticket,driver::Phase::Unknown,true,
                "NODE2_FAILED_ZERO_ACTION_AND_NODE3_NODE4_UNKNOWN");
    TicketPhase(f,4,stop_ticket,driver::Phase::Unknown,true,
                "SEPARATE_QUICKSTOP_UNKNOWN_UNCONFIRMED");
    KM3_CHECK(gate_four.controlword==15 && gate_four.position==1250 &&
              gate_four.staged==1 && gate_four.consumed==1);
    KM3_CHECK_EQ(ActualTx(f,4,0x6040,31),1U); KM3_CHECK_EQ(ActualTx(f,4,0x6040,2),1U);
    const auto* stop_terminal=TerminalEvent(f,4,stop_ticket);
    const auto stop_terminal_at=stop_terminal?stop_terminal->at:0;
    f.Poll(200);
    FaultLedger(f,read,two_terminal_at,false);
    FaultLedger(f,goal,three_terminal_at,false);
    FaultLedger(f,quick,stop_terminal_at,false);
    const auto fall_hits=Events(f,ScriptEventKind::Match,4,3);
    Check(fall_hits.size()==1 && fall_hits.front().hits==1,"ALL_SELECTED_BRANCHES_HIT_EXACTLY");
    for (const auto* copy:{&one_saved,&two_saved,&three_saved,&four_saved})
        DurableTerminalInvariant(f,*copy,"after-final-200ms");
    VolatileTerminalInvariant(f,stop_saved,"after-final-200ms");
    TicketPhase(f,2,two_ticket,driver::Phase::Failed,false,
                "NODE2_FAILED_ZERO_ACTION_AND_NODE3_NODE4_UNKNOWN");
    TicketPhase(f,3,three_ticket,driver::Phase::Unknown,true,
                "NODE2_FAILED_ZERO_ACTION_AND_NODE3_NODE4_UNKNOWN");
    TicketPhase(f,4,four_ticket,driver::Phase::Unknown,true,
                "NODE2_FAILED_ZERO_ACTION_AND_NODE3_NODE4_UNKNOWN");
    TicketPhase(f,4,stop_ticket,driver::Phase::Unknown,true,
                "SEPARATE_QUICKSTOP_UNKNOWN_UNCONFIRMED");
    NodeOneInvariant(f,one_id,saved,hash,one_downloads,"after-final-200ms");
    std::ofstream(f.Output()+"/members.json")<<Json{{"one",one_id},{"one_ticket",one_ticket},
        {"two",two_id},{"two_ticket",two_ticket},{"three",three_id},{"three_ticket",three_ticket},
        {"four",four_id},{"four_ticket",four_ticket},{"stop",stop_id},{"stop_ticket",stop_ticket},
        {"node1_entry_sha256",hash},{"node1_final_sha256",EntryHash(Entry(f,one_id))},
        {"real_core",true},{"signed_direct",true},{"sdo_timeout_ms",50},
        {"direct_guard_ms",500},{"reply_gate_us",20000}}.dump(2);
    f.Close(); SharedProof(f);
}

}  // namespace
int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    std::string test, helper, evidence;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string option = argv[i];
        if (option == "--case")
            test = argv[i + 1];
        else if (option == "--helper")
            helper = argv[i + 1];
        else if (option == "--evidence")
            evidence = argv[i + 1];
        else
            return 2;
    }
    if (argc != 7 || helper.empty() || evidence.empty() ||
        (test != "S01" && test != "S02" && test != "S03" && test != "S04" && test != "W01" &&
         test != "W02" && test != "S05" && test != "S06" && test != "S07" &&
         test != "S08" && test != "S09" && test != "S10" && test != "S11" && test != "M01")) {
        std::fprintf(stderr, "invalid or unimplemented SDO case selector\n");
        return 2;
    }
    std::filesystem::create_directories(evidence);
    const auto run = std::filesystem::path(evidence) / (test + "-" + std::to_string(::getpid()) +
                                                        "-" + std::to_string(MonotonicUs()));
    if (!std::filesystem::create_directory(run))
        return 2;
    SetCaseDeadline(MonotonicUs() + 25000000);
    std::printf("evidence run directory=%s\nrunning 1 test case=%s skips=0 pid=%ld\n", run.c_str(),
                test.c_str(), long(::getpid()));
    AllocationPositive();
    try {
        if (test[0] == 'S' && test <= "S04")
            Calibration(unsigned(test[2] - '1'), helper, run.string());
        else if (test[0] == 'S')
            SdoRemaining(unsigned(std::stoi(test.substr(1))), helper, run.string());
        else if (test == "M01")
            Members(helper, run.string());
        else if (test == "W01")
            WarningHistory(helper, run.string());
        else
            StartupPolicy(helper, run.string());
    } catch (const std::exception& e) {
        KM3_CHECK(false);
        std::fprintf(stderr, "fixture exception: %s\n", e.what());
    }
    ProbeSummary(run.string());
    std::printf("1 case, %d checks, %d failures, 0 skips\n", km3test::CheckCount(),
                km3test::FailureCount());
    return km3test::FailureCount() ? 1 : 0;
}
