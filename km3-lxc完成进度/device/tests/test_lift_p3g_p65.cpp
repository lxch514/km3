#include "lift_p3g_fixture.hpp"
#include "km3/clock.hpp"
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>
#include <unistd.h>
using namespace km3;
using namespace km3::lift;
using namespace km3::lift::p3g;
namespace pt = km3::lift::pipeline_test;
namespace {
using Json = nlohmann::json;
std::uint64_t functional_end = 0;
void Require(bool condition, const std::string& name) {
    ++km3test::CheckCount();
    if (!condition) {
        km3test::ReportFailure(__FILE__, __LINE__, name);
        throw std::runtime_error(name);
    }
}
void Budget() { if(km3test::FailureCount())throw std::runtime_error("previous subfixture failed; stop remaining variants"); Require(MonotonicUs() < functional_end, "case.absolute_functional_budget"); }
Options Single(P65Scenario scenario = P65Scenario::Pass) {
    Options o; o.p65.enabled = true; o.observe_sdk = true; o.p65.scenario = scenario; return o;
}
unsigned Mid(const CanFrame& f) { return unsigned(f.data[0]) | (unsigned(f.data[1]) << 8); }
bool Special(const CanFrame& f, unsigned joint, unsigned byte) {
    const auto o = 2 + 10 * (joint - 1);
    return f.fd && f.dlc == 64 &&
        std::all_of(f.data.begin()+o, f.data.begin()+o+9, [](auto b) { return b == 255; }) &&
        f.data[o+9] == byte;
}
bool SameRaw(const driver::DriverSnapshot& a, const driver::DriverSnapshot& b) {
    return a.sample_seq == b.sample_seq && a.sample_mono_us == b.sample_mono_us &&
        a.received_mono_us == b.received_mono_us;
}
std::vector<ModuleEvent> Sends(const Fixture& f, std::uint64_t after = 0) {
    std::vector<ModuleEvent> out;
    for (const auto& e : f.Modules()) if (e.send && e.phase == 0 && e.enter && e.at >= after && e.slot == 1) out.push_back(e);
    return out;
}
std::vector<P65Event> Events(const Fixture& f, P65EventKind kind) {
    std::vector<P65Event> out;
    for (const auto& e : f.P65Events()) if (e.kind == kind) out.push_back(e);
    return out;
}
const Observation* Submitted(const Fixture& f, unsigned instance, std::uint64_t after = 0) {
    for (const auto& e : f.Observations())
        if (e.kind == Observation::Submit && e.instance == instance && e.at >= after && e.ticket && !e.error) return &e;
    return nullptr;
}
const Observation* Result(const Fixture& f, driver::CommandTicket ticket) {
    for (const auto& e : f.Observations())
        if (e.kind == Observation::Result && e.result.ticket == ticket &&
            (e.result.phase == driver::Phase::Unknown || e.result.phase == driver::Phase::Failed || e.result.phase == driver::Phase::Confirmed)) return &e;
    return nullptr;
}
void Trace(const Fixture& f, const std::string& name, Json value) {
    value["observed_at"] = MonotonicUs();
    std::ofstream(f.Output()+"/"+name+".json") << value.dump(2);
}
std::string Send(Fixture& f, unsigned instance, const std::string& goal, const std::string& type = "lift.set_position") {
    const auto message = f.Signed(instance, goal, 3000, {}, type);
    const auto id = type == "estop" ? message.estop().command().command_id() : message.command().command_id();
    f.Send(message); return id;
}
void Ready(Fixture& f, unsigned count = 1) {
    Require(f.Wait([&] { for (unsigned i=1;i<=count;++i) if (!f.Ready(i) || !f.NetworkReady("lift.b"+std::to_string(i))) return false; return true; },1000000), "C.genuine_fresh_disabled_ready");
    for (unsigned i=1;i<=count;++i) Require(!f.Latest(i).measured.enabled && f.Latest(i).sample_seq &&
        f.Latest(i).timestamp_source == driver::TimestampSource::HostReceive, "C.initial_real_disabled_host_receive");
    Require(Sends(f).empty(), "C.startup_zero_automatic_FC_HOLD_target");
}
void TerminalProof(Fixture& f, const std::string& id, unsigned instance, driver::Phase expected, const std::string& assertion, std::uint64_t after = 0) {
    Require(f.Wait([&] { return f.Terminal(id) && Submitted(f,instance,after) && Result(f,Submitted(f,instance,after)->ticket); },1000000), assertion+".real_terminal_route");
    const auto submitted = *Submitted(f,instance,after);
    const auto event = *Result(f,submitted.ticket);
    const auto* result = f.Terminal(id);
    Require(f.Ack(id) && f.Ack(id)->accepted(), assertion+".actual_ACK_accepted");
    Require(event.result.phase == expected && event.result.completion_basis == driver::CompletionBasis::Unconfirmed,
            assertion);
    Require(result && !result->success() && result->data().count("completion_basis") &&
        result->data().at("completion_basis") == "unconfirmed", assertion+".network_unconfirmed");
    if (expected == driver::Phase::Unknown)
        Require(result->data().count("execution_state") && result->data().at("execution_state") == "unknown", assertion+".network_unknown");
    bool actual_ipc = false;
    for (const auto& r : f.Replies()) if (!r.error && r.reply.has_message() && r.reply.message().has_command_result() &&
        r.reply.message().command_result().command_id() == id) actual_ipc = true;
    Require(actual_ipc, assertion+".actual_outbound_RTIPC");
    Require(f.Wait([&] { return f.CheckDurable(id); },500000), assertion+".disk_equal_network");
    unsigned terminals=0;
    for (const auto& e:f.Observations()) if(e.kind==Observation::Result && e.result.ticket==submitted.ticket &&
        (e.result.phase==driver::Phase::Failed || e.result.phase==driver::Phase::Unknown || e.result.phase==driver::Phase::Confirmed)) ++terminals;
    Require(terminals==1, assertion+".one_original_ticket_terminal");
    Trace(f,"terminal-"+id,{{"command_id",id},{"instance",instance},{"ticket",submitted.ticket},
        {"submit_entry",submitted.at},{"submit_return",submitted.exit_at},{"deadline",submitted.command.deadline_mono_us},
        {"terminal_at",event.at},{"phase",unsigned(event.result.phase)},{"detail",event.detail.message},
        {"network",result->ShortDebugString()},{"level","C"}});
}
void PositiveStop(Fixture& f) {
    const auto id=Send(f,1,"0","estop");
    Require(f.Wait([&] { return f.Ack(id) != nullptr; },1000000), "C.signed_estop_ACK");
    Require(f.Ack(id)->accepted(),"C.signed_estop_accepted");
    Require(f.Wait([&] { for(const auto& e:f.Observations()) if(e.kind==Observation::Stop && e.ticket) return true; return false; },500000),"C.actual_RequestStop_positive");
}
void NoForbidden(const Fixture& f) {
    for (const auto& e:f.Child()) if(e.kind==pt::Kind::Tx && e.packet.frame.fd)
        for(unsigned joint=1;joint<=6;++joint)
            Require(!Special(e.packet.frame,joint,0xfd) && !Special(e.packet.frame,joint,0xef),"all_phases.zero_FD_EF");
    Require(!f.SdkEvents().empty(),"real_original_fake_SDK_callbacks");
    for(const auto& e:f.Modules()) if(e.slot==1) Require(e.module_identity && e.call_id && e.generation.module &&
        e.generation.helper && e.generation.HasBoot(),"actual_module_identity_generation_call_id");
}
// Independently reconstruct FC -> its actual matching parent RX -> first HOLD
// -> its actual matching parent RX. Child classification alone is not acceptance.
void Prelude(const Fixture& f, const P65Event& selected, unsigned joint=1) {
    const auto sends=Sends(f); const ModuleEvent* fc=nullptr; const ModuleEvent* hold=nullptr;
    for(const auto& e:sends) if(e.at<selected.tx_at) {
        if(Special(e.frame,joint,0xfc) && !fc) fc=&e;
        else if(fc && !Special(e.frame,joint,0xfc) && !hold) hold=&e;
    }
    Require(fc && hold && fc->at<hold->at && hold->at<selected.tx_at,"actual_FC_then_first_common_HOLD_before_fault");
    auto matched=[&](const ModuleEvent& tx,std::uint64_t until) {
        for(const auto& e:f.Modules()) if(!e.send && e.phase==1 && e.has_frame && e.slot==1 &&
            e.frame.id==joint && Mid(e.frame)==Mid(tx.frame) && e.at>tx.at && e.at<until && (e.frame.data[9]&1))return true;
        return false;
    };
    Require(matched(*fc,hold->at) && matched(*hold,selected.tx_at),"actual_FC_enabled_and_HOLD_matching_RX");
}
// Boundary snapshots are asynchronous copies, so the last copy before TX can
// lag a genuine accepted RX. Reconstruct complete physical drains independently:
// native accepts every valid MID0 and matching pre-fault reply, increments once
// per frame, and the owner preserves the FIRST raw receive time of each drain.
struct RawBefore {
    struct Drain {
        std::uint64_t seq = 0, first_exit = 0, next_entry = 0;
        driver::DriverSnapshot copy{};
    };
    std::vector<Drain> drains;
    std::uint64_t tx_entry = 0, copied_floor = 0;
    driver::DriverSnapshot raw{};
    bool Accept(const driver::DriverSnapshot& value) {
        for (auto& drain : drains) if (value.sample_seq == drain.seq) {
            if (value.sample_seq < copied_floor ||
                value.timestamp_source != driver::TimestampSource::HostReceive ||
                value.sample_mono_us != value.received_mono_us ||
                value.sample_mono_us < drain.first_exit ||
                value.sample_mono_us > drain.next_entry || value.sample_mono_us >= tx_entry)
                return false;
            // The interval proves origin; once copied, all THREE raw fields
            // must remain byte-for-byte equal for this sequence thereafter.
            if (drain.copy.sample_seq && !SameRaw(value, drain.copy)) return false;
            drain.copy = value;
            if (drain.seq == drains.back().seq) raw = value;
            return true;
        }
        return false; // Includes any rejected-reply increment, even before first latest copy.
    }
};
RawBefore LastBefore(Fixture& f,const P65Event& selected) {
    RawBefore value;
    // Wait only for collection of the actual selected parent Send return. This
    // cannot wait for a desired raw value or turn an old-MID mutation into an
    // unrelated "baseline absent" failure. The original 30ms window is absolute.
    const auto now=MonotonicUs();
    const auto remaining=now<selected.tx_at+30000 ? std::min<std::uint64_t>(20000,selected.tx_at+30000-now) : 0;
    Require(f.Wait([&]{for(const auto& e:f.Modules()) if(e.send && e.slot==1 && e.phase==1 &&
        Mid(e.frame)==selected.mid && e.at>=selected.tx_at && e.at<selected.tx_at+30000) return true;return false;},remaining) &&
        MonotonicUs()<selected.tx_at+30000,
        "actual_fault_parent_send_return_collected_inside30");
    unsigned selected_entries=0,selected_returns=0;
    for(const auto& e:f.Modules()) if(e.send && e.slot==1 && Mid(e.frame)==selected.mid) {
        if(e.phase==0) {value.tx_entry=e.at;++selected_entries;}
        if(e.phase==1 && e.at>=selected.tx_at && !e.error) ++selected_returns;
    }
    Require(selected_entries==1 && selected_returns==1 && value.tx_entry<=selected.tx_at,
        "actual_selected_parent_TX_identity_before_child_fault");
    std::uint64_t seq=0,first_exit=0,next_entry=0;
    unsigned group_count=0;bool real_replies=true,complete_drains=true;
    const auto& modules=f.Modules();
    for(std::size_t i=0;i<modules.size();++i) {
        const auto& e=modules[i];
        if(e.send || e.slot!=1 || e.phase!=1 || e.at>=value.tx_entry) continue;
        if(!e.has_frame) {
            complete_drains &= e.error==int(ErrorCode::ECommandTimeout);
            if(group_count) {value.drains.push_back({seq,first_exit,next_entry,{}});group_count=0;}
            continue;
        }
        // These single-joint fixtures have no pre-fault injected replies. Check
        // real parent frames and matching TX/window, not helper classification.
        bool matched=Mid(e.frame)==0;
        for(const auto& tx:modules) if(tx.send && tx.slot==1 && tx.phase==0 &&
            Mid(tx.frame)==Mid(e.frame) && tx.at<e.at && e.at<tx.at+30000) matched=true;
        real_replies &= !e.error && e.frame.id==1 && e.frame.fd && !e.frame.extended &&
            !e.frame.remote && e.frame.dlc==12 && matched;
        ++seq;++group_count;
        if(group_count==1) {
            unsigned exits=0;first_exit=0;next_entry=0;
            for(std::size_t j=i+1;j<modules.size();++j) {
                const auto& after=modules[j];
                if(after.slot!=1) continue;
                if(!after.send && after.call_id==e.call_id && after.phase==2) {first_exit=after.at;++exits;}
                if(after.phase==0) {next_entry=after.at;break;}
            }
            // ReceivePhysical captures raw MonotonicUs AFTER wrapper exit and
            // BEFORE the next real owner call. Microsecond clock ties are valid.
            complete_drains &= exits==1 && first_exit>=e.at && next_entry>=first_exit &&
                next_entry<value.tx_entry;
        }
    }
    Require(real_replies && seq>0,"actual_pre_fault_parent_RX_all_valid_MID0_or_matching");
    Require(complete_drains && !group_count && !value.drains.empty() && value.drains.back().seq==seq,
        "actual_complete_pre_fault_drains_preserve_oldest_raw_intervals");
    std::uint64_t latest=0;
    for(const auto& e:f.Observations()) if(e.kind==Observation::Snapshot && e.instance==1 &&
        e.exit_at<value.tx_entry && e.snapshot.sample_seq && e.exit_at>=latest) {
        value.copied_floor=e.snapshot.sample_seq;latest=e.exit_at;
    }
    Require(value.copied_floor>0 && value.copied_floor<=seq,"actual_last_accepted_snapshot_before_fault");
    // Establish exact already-copied prefixes without demanding that the final
    // accepted drain has crossed the owner/boundary/main copy chain yet.
    bool anchor=false;
    for(const auto& e:f.Observations()) if(e.kind==Observation::Snapshot && e.instance==1 &&
        e.exit_at<value.tx_entry && e.snapshot.sample_seq==value.copied_floor) {
        anchor=true;Require(value.Accept(e.snapshot),"actual_pre_fault_copied_anchor_matches_real_RX_interval_and_seq");
    }
    Require(anchor,"actual_pre_fault_copied_anchor_positive");
    return value;
}
// An old copied prefix is allowed only with the independent pre-TX drain proof.
// Copies may advance toward that last accepted drain once; they never regress or
// advance beyond it, and same-sequence raw times cannot change.
bool UnchangedRaw(RawBefore& before,const driver::DriverSnapshot& snapshot,std::uint64_t& seen) {
    if(snapshot.sample_seq<seen || !before.Accept(snapshot)) return false;
    seen=snapshot.sample_seq;return true;
}

void NoRevival(Fixture& f,const std::string& id,std::uint64_t fault_at) {
    const auto terminal=f.Terminal(id)->SerializeAsString();
    const auto before=Sends(f).size();
    const auto restore_begin=MonotonicUs();
    Require(f.P65ControlSync(P65ControlKind::Resume),"restore_genuine_MID0_control_ACK");
    P65Event ack{};unsigned ack_count=0;
    for(const auto& e:Events(f,P65EventKind::ControlAck)) if(e.at>=restore_begin) {ack=e;++ack_count;}
    Require(ack_count==1 && ack.sequence && ack.pid && ack.tid && !ack.call_id &&
        !ack.packet.request_seq && !ack.packet.generation.module && !ack.packet.generation.helper,
        "restore_actual_control_ACK_without_fabricated_SDK_or_Packet");
    Json queued=Json::array();unsigned queued_mask=0;std::uint64_t queued_at=0;
    for(const auto& e:Events(f,P65EventKind::Generated)) if(e.sequence==ack.sequence) {
        const auto& frame=e.rx;
        Require(e.pid==ack.pid && e.tid==ack.tid && e.at>=restore_begin && e.at<=ack.at &&
            !e.call_id && !e.sdk_result && !e.packet.request_seq &&
            !e.packet.generation.module && !e.packet.generation.helper,
            "restore_original_encoder_queue_on_actual_control_dispatch_thread");
        Require(frame.id==1 && e.joint==frame.id && !e.mid && !Mid(frame) &&
            frame.fd && !frame.extended && !frame.remote &&
            frame.dlc==12 && !(frame.data[9]&2) && !queued_mask &&
            e.due==e.tx_at+1 && e.occurrence<=e.tx_at,
            "restore_actual_new_healthy_MID0_queue_bytes_all_powered_joints");
        queued_mask|=1u<<(frame.id-1);queued_at=e.at;
        queued.push_back({{"at",e.at},{"sequence",e.sequence},{"pid",e.pid},{"tid",e.tid},
            {"queue_head_before",e.tx_at},{"queue_head_after",e.due},{"queue_tail",e.occurrence},
            {"joint",frame.id},{"MID",Mid(frame)},{"fd",frame.fd},{"bitrate_switch",frame.bitrate_switch},
            {"dlc",frame.dlc},{"extended",frame.extended},{"remote",frame.remote},{"data",frame.data}});
    }
    Require(queued_mask==1 && queued.size()==1,"restore_positive_original_encoder_queued_input_proof");
    bool dispatch_sdk=false;
    for(const auto& e:f.SdkEvents()) if(e.pid==ack.pid && e.tid==ack.tid) dispatch_sdk=true;
    Require(dispatch_sdk,"restore_control_dispatch_TID_matches_actual_helper_SDK_dispatch");
    const auto resumed=MonotonicUs();f.Poll(110);
    // Retain the original assertion name; the positive proof is queued bus input,
    // while this permanent fence intentionally accepts zero subsequent parent RX.
    Require(MonotonicUs()-resumed>=100000,"healthy_RX_restored_100ms_observation");
    unsigned parent_rx=0;
    for(const auto& e:f.Modules()) if(!e.send && e.slot==1 && e.phase==1 && e.has_frame && e.at>=queued_at) ++parent_rx;
    Require(parent_rx==0,"same_generation.permanent_fence_zero_parent_RX_after_queued_healthy_input");
    Trace(f,"no-revival-queued-input",{{"proof_domain","original_encoder_bus_input_stimulus_queued"},
        {"generation_permanently_fenced",true},{"parent_accepted_healthy_RX",false},{"parent_RX",parent_rx},
        {"source_contract","fenced owner skips PrepareTick and further Receive calls"},
        {"restore_begin",restore_begin},{"ACK_at",ack.at},{"ACK_sequence",ack.sequence},
        {"observation_us",MonotonicUs()-resumed},{"queued_input",queued}});
    Require(Sends(f).size()==before,"same_generation.zero_FC_oldtarget_HOLD_resurrection");
    Require(f.Terminal(id) && f.Terminal(id)->SerializeAsString()==terminal,"old_ticket_terminal_immutable");
    for(const auto& e:f.Observations()) if(e.kind==Observation::Result && e.at>=fault_at)
        Require(e.result.phase!=driver::Phase::Confirmed,"old_ticket_never_Confirmed");
}
void ReplyFault(const std::string& helper,const std::string& evidence,P65Scenario scenario,const std::string& variant) {
    Budget();auto o=Single(scenario);Fixture f("P01-"+variant,helper,evidence,o);Ready(f);
    if(scenario==P65Scenario::LateTarget) f.ArmP65PostSend(3);
    const auto sent=MonotonicUs();const auto id=Send(f,1,"0.5");
    Require(f.Wait([&]{return !Events(f,P65EventKind::Withheld).empty();},400000),"P01.first_target_fault_reached_before_stable400");
    auto selected=Events(f,P65EventKind::Withheld).front();
    Require(selected.tx.fd && selected.tx.dlc==64 && selected.mid && selected.occurrence==1 && selected.tx_at-sent<400000,
        "P01.selected_first_final_target_not_FC_or_carry");
    Prelude(f,selected);auto before=LastBefore(f,selected);
    if(scenario==P65Scenario::OldMid) {
        Require(f.Wait([&]{return !Events(f,P65EventKind::OldDelivered).empty();},20000),"P01.actual_old_nonzero_delivery_inside30");
        const auto old=Events(f,P65EventKind::OldDelivered).front();
        Require(old.old_mid && old.old_mid!=selected.mid && old.at>selected.tx_at && old.at<selected.tx_at+30000,"P01.old_nonzero_genuine_current_window");
        std::uint64_t parent_rx=0;
        Require(f.Wait([&]{for(const auto& e:f.Modules())if(!e.send && e.phase==1 && e.has_frame && e.frame.id==1 && Mid(e.frame)==old.old_mid && e.at>selected.tx_at)parent_rx=e.at;
            for(const auto& e:f.Observations())if(parent_rx && e.kind==Observation::Snapshot && e.instance==1 && e.exit_at>parent_rx && e.exit_at<selected.tx_at+30000) return true;return false;},20000),"P01.completed_owner_observation_before_30ms");
        Require(parent_rx>selected.tx_at && parent_rx<selected.tx_at+30000,"P01.actual_parent_old_RX_inside_window");
        bool observed=false;
        for(const auto& e:f.Observations())if(e.kind==Observation::Snapshot && e.instance==1 && e.exit_at>parent_rx && e.exit_at<selected.tx_at+30000) {
            observed=true;Require(before.Accept(e.snapshot),"P01.old_mid_does_not_advance_sample");
        }
        Require(observed,"P01.old_mid_completed_iteration_positive");
        Trace(f,"old-mid-window",{{"TX",selected.tx_at},{"parent_RX",parent_rx},{"MID",selected.mid},{"old_MID",old.old_mid},{"sample",before.raw.sample_mono_us},{"seq",before.raw.sample_seq},
            {"baseline_copy_observed",before.raw.sample_seq!=0},{"expected_preTX_seq",before.drains.back().seq}});
    }
    if(scenario==P65Scenario::LateTarget) {
        std::uint64_t parent_rx=0;bool due=false;P65Event due_event{};
        // P65 events and module RX cross separate observer queues. Collect both
        // actual records in the SAME original wait; parent RX alone cannot prove
        // that its earlier Due record has already reached this observer.
        const bool gathered=f.Wait([&]{
            for(const auto& e:f.Modules())if(!e.send && e.phase==1 && e.has_frame && e.frame.id==1 && Mid(e.frame)==selected.mid && e.at>=selected.tx_at+30000)parent_rx=e.at;
            for(const auto& e:Events(f,P65EventKind::Due))if(e.mid==selected.mid && e.tx_at==selected.tx_at && e.due>=selected.tx_at+35000) {due=true;due_event=e;}
            return parent_rx!=0 && due;
        },120000);
        Require(parent_rx!=0,"P01.late_reply_actually_read_by_parent");
        Require(parent_rx>=selected.tx_at+30000 && parent_rx<selected.tx_at+100000,"P01.actual_late_RX_30_to_100ms");
        Require(gathered && due,"P01.original_reply_due_at_least35ms");
        Trace(f,"late-window",{{"TX",selected.tx_at},{"parent_RX",parent_rx},{"MID",selected.mid},
            {"actual_Due",due_event.due},{"Due_logged_at",due_event.at},{"wrapper_post_real_send_ordinal",3}});
    }
    TerminalProof(f,id,1,driver::Phase::Unknown,"P01.reply30_unknown");
    const auto terminal=*Result(f,Submitted(f,1)->ticket);
    Require(terminal.at>=selected.tx_at+30000 && terminal.at<selected.tx_at+100000,"P01.pending30_first_failure_before100");
    auto seen=before.copied_floor;
    for(const auto& e:f.Observations())if(e.kind==Observation::Snapshot && e.instance==1 && e.exit_at>=before.tx_entry)
        Require(UnchangedRaw(before,e.snapshot,seen),"P01.rejected_reply_does_not_refresh_raw_sample");
    Require(before.raw.sample_seq==before.drains.back().seq && seen==before.raw.sample_seq,
        "P01.rejected_reply_does_not_refresh_raw_sample");
    Require(before.raw.sample_mono_us<before.tx_entry && before.raw.received_mono_us==before.raw.sample_mono_us,
        "P01.latest_preTX_real_RX_seq_and_raw_tuple_eventually_copied");
    Trace(f,"pre-fault-raw",{{"parent_TX",before.tx_entry},{"child_TX",selected.tx_at},
        {"copied_before_TX_seq",before.copied_floor},{"real_preTX_RX",before.drains.back().seq},
        {"oldest_raw_exit",before.drains.back().first_exit},{"next_real_RX_entry",before.drains.back().next_entry},
        {"seq",before.raw.sample_seq},{"sample",before.raw.sample_mono_us},{"received",before.raw.received_mono_us}});
    NoRevival(f,id,selected.tx_at);PositiveStop(f);f.Close();NoForbidden(f);
}
void P01(const std::string& helper,const std::string& evidence) {
    ReplyFault(helper,evidence,P65Scenario::DropTarget,"drop");
    ReplyFault(helper,evidence,P65Scenario::OldMid,"oldmid");
    ReplyFault(helper,evidence,P65Scenario::LateTarget,"late");
}
void Idle100(const std::string& helper,const std::string& evidence) {
    Budget();Fixture f("P02-idle100-C",helper,evidence,Single());Ready(f);
    Require(f.P65ControlSync(P65ControlKind::Silence),"P02.idle_actual_silence_ACK");f.Poll(5);
    const auto raw=f.Latest(1);Require(raw.sample_seq && f.Submitted(1)==0,"P02.idle_no_pending_no_authority");
    Require(MonotonicUs()<raw.sample_mono_us+100000 && f.Ready(1),"P02.native_effective100_still_valid_before100");
    Require(f.Wait([&]{return MonotonicUs()>raw.sample_mono_us+100000 && f.Latest(1).validity==driver::Validity::Stale;},150000),"P02.first_completed_observation_after100_stale");
    Require(SameRaw(f.Latest(1),raw),"P02.idle_no_RX_does_not_refresh_raw");
    const auto submissions=f.Submitted(1);const auto before=Sends(f).size();const auto id=Send(f,1,"0.5");
    Require(f.Wait([&]{return f.Ack(id)!=nullptr;},1000000),"P02.idle_stale_signed_ACK");
    Require(!f.Ack(id)->accepted() && f.Submitted(1)==submissions && Sends(f).size()==before,"P02.idle100_signed_refusal_zero_Submit_dispatch_FC_target");
    Require(!Submitted(f,1),"P02.idle100_DriverResult_NA");
    for(const auto& e:f.Observations())Require(e.kind!=Observation::Result,"P02.idle100_no_fabricated_driver_terminal");
    Trace(f,"idle100",{{"level","C"},{"sample",raw.sample_mono_us},{"received",raw.received_mono_us},{"seq",raw.sample_seq},{"observed_age",MonotonicUs()-raw.sample_mono_us},{"ACK",f.Ack(id)->ShortDebugString()}});
    PositiveStop(f);f.Close();NoForbidden(f);
}
void Strict25Oldest(const std::string& helper,const std::string& evidence) {
    Budget();auto o=Single();o.core=false;o.max_age_b=25;Fixture f("P02-strict25-oldest-H",helper,evidence,o);
    Require(f.Wait([&]{return f.Ready(1);},1000000),"P02.H_real_Host_fresh_disabled");
    Require(f.P65ControlSync(P65ControlKind::Silence),"P02.H_silence_ACK");f.Poll(5);
    f.ParkP65Rx();Require(f.Wait([&]{return f.P65RxParked();},50000),"P02.H_idle_pre_RX_park");
    const auto raw=f.Latest(1);f.ArmP65Pair();
    // Enqueue only: helper cannot ACK until this owner makes the next real RX.
    const auto sequence=f.P65ControlEnqueue(P65ControlKind::PulsePair);
    f.ReleaseP65Rx();
    Require(f.Wait([&]{return f.P65ControlAcked(sequence) && f.P65PairTimes()[2] && f.Latest(1).sample_seq>=raw.sample_seq+2;},50000),"P02.two_actual_accepted_MID0_one_drain");
    const auto times=f.P65PairTimes();const auto pair=f.Latest(1);
    Require(pair.sample_seq==raw.sample_seq+2,"P02.exactly_two_accepted_samejoint_MID0");
    Require(times[0] && times[0]<=times[1] && times[1]+8000<=times[2],"P02.real_second_receive_delayed_before_call_8ms");
    Require(times[0]<=pair.sample_mono_us && pair.sample_mono_us<=times[1] &&
        times[0]<=pair.received_mono_us && pair.received_mono_us<=times[1] && times[1]<times[2],"P02.oldest_raw_interval_preserved");
    unsigned actual=0;
    for(const auto& e:f.Modules())if(!e.send && e.phase==1 && e.has_frame && e.frame.id==1 && Mid(e.frame)==0 && e.at>=times[0]-1000 && e.at<=times[2]) ++actual;
    Require(actual==2,"P02.two_actual_parent_returns_not_generated_only");
    Require(f.Wait([&]{return MonotonicUs()>pair.sample_mono_us+26000 && f.Latest(1).validity!=driver::Validity::Valid;},50000),"P02.H_strict25_invalid_before_native100");
    Require(SameRaw(f.Latest(1),pair),"P02.H_no_RX_old_raw_fields_fixed");
    const auto submitted=f.Submitted(1);const auto before=Sends(f).size();
    Require(f.SendIpc(1,"0.5"),"P02.H_real_directIPC_send");const auto id=f.IpcId();
    Require(f.Wait([&]{return f.Ack(id)!=nullptr;},40000),"P02.H_actual_refusal_ACK_window");
    const auto refused=MonotonicUs();
    Require(refused>pair.sample_mono_us+25000 && refused<pair.sample_mono_us+100000,"P02.H_actual25_to100_refusal_window");
    Require(!f.Ack(id)->accepted() && f.Submitted(1)==submitted && Sends(f).size()==before,"P02.H_strict25_refusal_zero_Submit_dispatch");
    Trace(f,"strict25-oldest",{{"level","H"},{"Core_cache_claim",false},{"r1",times[0]},{"e2",times[1]},{"r2",times[2]},
        {"sample",pair.sample_mono_us},{"received",pair.received_mono_us},{"seq_before",raw.sample_seq},{"seq_after",pair.sample_seq},{"refusal",refused},{"ACK",f.Ack(id)->ShortDebugString()}});
    f.Close();NoForbidden(f);
}
void CarryLoss(const std::string& helper,const std::string& evidence) {
    Budget();Fixture f("P02-carryloss-C",helper,evidence,Single(P65Scenario::CarryLoss));Ready(f);const auto id=Send(f,1,"0.5");
    Require(f.Wait([&]{return !Events(f,P65EventKind::Withheld).empty();},400000),"P02.carryloss_actual_firsttarget");
    const auto selected=Events(f,P65EventKind::Withheld).front();Prelude(f,selected);auto before=LastBefore(f,selected);
    TerminalProof(f,id,1,driver::Phase::Unknown,"P02.carry_pending30_unknown");
    const auto terminal=*Result(f,Submitted(f,1)->ticket);
    auto seen=before.copied_floor;
    for(const auto& e:f.Observations())if(e.kind==Observation::Snapshot && e.instance==1 && e.exit_at>=before.tx_entry)
        Require(UnchangedRaw(before,e.snapshot,seen),"P02.carry_unanswered_no_raw_refresh");
    Require(before.raw.sample_seq==before.drains.back().seq && seen==before.raw.sample_seq,
        "P02.carry_unanswered_no_raw_refresh");
    const auto raw=before.raw;
    Require(raw.sample_mono_us<before.tx_entry && raw.received_mono_us==raw.sample_mono_us,
        "P02.carry_latest_preTX_real_RX_seq_and_raw_tuple_eventually_copied");
    Require(terminal.at>=selected.tx_at+30000 && terminal.at<raw.sample_mono_us+100000,"P02.carry_firstcause30_not100");
    Require(f.Wait([&]{return MonotonicUs()>raw.sample_mono_us+100000;},150000),"P02.carry_cross_old_sample100");
    Require(SameRaw(f.Latest(1),raw),"P02.carry_unanswered_no_raw_refresh");
    NoRevival(f,id,selected.tx_at);PositiveStop(f);f.Close();NoForbidden(f);
}
void P02(const std::string& helper,const std::string& evidence) {
    Idle100(helper,evidence);Strict25Oldest(helper,evidence);CarryLoss(helper,evidence);
}
// Direct factory checks run after the C fixture has fully joined: the global
// module observers therefore still have exactly one owner producer per slot.
void MappingChecks(const std::string&,const std::string&,unsigned);
void Estop(const std::string& helper,const std::string& evidence,bool physical) {
    DeviceConfig mapping_config;
    for(const unsigned ordinal:{1U,3U}) {
        Budget();auto o=Single();o.p65.install_hooks=true;o.p65.physical_hook=physical;o.p65.hook_ordinal=ordinal;
        Fixture f(std::string(physical?"E02":"E01")+"-"+std::to_string(ordinal),helper,evidence,o);Ready(f);
        const auto id=Send(f,1,"0.5");
        Require(f.Wait([&]{return f.P65Hook().hit_at!=0;},200000),"E.actual_selected_owner_hook");
        const auto frozen=f.P65Hook();const auto prior=Sends(f);
        Require(!frozen.timed_out && frozen.module_index==0 && frozen.physical_channel==0,"E.copied_module0_physical0_hook_context");
        Require(prior.size()==ordinal-1,"E.selected_batch_actual_parent_ordinal");
        if(ordinal==1) Require(prior.empty(),"E.FC_batch_no_prior_attempts");
        else {
            Require(Special(prior[0].frame,1,0xfc) && !Special(prior[1].frame,1,0xfc),"E.actual_FC_HOLD_before_target_gate");
            P65Event selected{};selected.tx_at=frozen.hit_at;Prelude(f,selected);
        }
        const auto* submit=Submitted(f,1);Require(submit!=nullptr,"E.original_ordinary_ticket");const auto deadline=submit->command.deadline_mono_us;
        const auto stopid=Send(f,1,"0","estop");
        Require(f.Wait([&]{
            if(!f.Ack(stopid) || !f.Ack(stopid)->accepted())return false;
            for(const auto& e:f.Observations())if(e.kind==Observation::Stop && e.instance==1 && e.ticket &&
                e.at>frozen.hit_at && e.mailbox_epoch_observed && e.boundary_epoch_after!=e.boundary_epoch_before)return true;
            return false;
        },100000),"E.signed_EST0P_ACK_actual_RequestStop_epoch_linearized_before_release");
        Observation stop{};
        for(const auto& e:f.Observations())if(e.kind==Observation::Stop && e.instance==1 && e.at>frozen.hit_at &&
            e.mailbox_epoch_observed && e.boundary_epoch_after!=e.boundary_epoch_before)stop=e;
        Require(stop.exit_at<MonotonicUs() && MonotonicUs()<deadline,"E.epoch_changed_while_original_lease_live");
        f.ReleaseP65Barriers();const auto released=f.P65Hook().release_at;
        Require(stop.exit_at<released,"E.real_stop_exit_before_physical_or_common_release");
        TerminalProof(f,id,1,(physical || ordinal==3)?driver::Phase::Unknown:driver::Phase::Failed,
            physical?"E02.post_return_unknown":"E01.cumulative_attempt_classification");
        f.Poll(20);const auto after=Sends(f,released);
        if(!physical) {
            Require(after.empty(),"E01.revoked_frozen_batch_zero_parent_send");
        } else {
            Require(!after.empty() && after.front().at>=released,"E02.exact_frozen_batch_parent_entry_after_release");
            const auto selected=after.front();unsigned returns=0,entries=0;int parent_error=0;
            for(const auto& e:f.Modules())if(e.call_id==selected.call_id && e.module_identity==selected.module_identity && e.send) {
                entries+=e.phase==0;returns+=e.phase==1;if(e.phase==1)parent_error=e.error;
            }
            Require(entries==1 && returns==1,"E02.one_actual_parent_call_and_real_return");
            unsigned sdk_calls=0;Json sdk=Json::array();
            for(const auto& e:f.SdkEvents())if(e.call==SdkCall::TransmitFd && e.phase==SdkPhase::Return &&
                Mid(e.frame)==Mid(selected.frame) && e.at>=released) {
                ++sdk_calls;Require(e.result==0 || e.result==1,"E02.actual_SDK0or1_separately_classified");
                sdk.push_back({{"call_id",e.call_id},{"result",e.result},{"at",e.at}});
            }
            Require(sdk_calls<=1,"E02.no_duplicate_SDK_selected_batch");
            Trace(f,"physical-batch",{{"release",released},{"parent_entry",selected.at},{"parent_call",selected.call_id},
                {"MID",Mid(selected.frame)},{"parent_error",parent_error},{"SDK_calls",sdk},{"native_Admit_precedes_physical_by_unchanged_owner_contract",true}});
            if(ordinal==1) {
                Require(after.size()==1 && Special(after.front().frame,1,0xfc),"E02.no_anchor_zero_independent_HOLD_or_extra_FC");
            } else {
                // One actual Emergency RequestStop transaction may establish a
                // periodic native HOLD stream, independently of DriverHost::Tick.
                // Count that transaction, then classify every observed frame; a
                // fresh anchor stream is never a retry of the revoked target.
                const auto observed_until=MonotonicUs();
                unsigned emergency_stops=0,original_stop_matches=0,ordinary_submits=0;
                Json stop_transactions=Json::array(),stream=Json::array();
                for(const auto& e:f.Observations())if(e.instance==1) {
                    if(e.kind==Observation::Stop && e.stop.reason==driver::StopReason::Emergency) {
                        ++emergency_stops;
                        const bool original=e.ticket==stop.ticket && e.ticket && !e.error &&
                            e.at==stop.at && e.exit_at==stop.exit_at && e.at>frozen.hit_at &&
                            e.exit_at<released && e.mailbox_epoch_observed &&
                            e.boundary_epoch_before==stop.boundary_epoch_before &&
                            e.boundary_epoch_after==stop.boundary_epoch_after &&
                            e.boundary_epoch_after!=e.boundary_epoch_before;
                        original_stop_matches+=original;
                        stop_transactions.push_back({{"ticket",e.ticket},{"reason",unsigned(e.stop.reason)},
                            {"entry",e.at},{"exit",e.exit_at},{"epoch_before",e.boundary_epoch_before},
                            {"epoch_after",e.boundary_epoch_after},{"original",original}});
                    }
                    if(e.kind==Observation::Submit && e.at>=released)++ordinary_submits;
                }
                Require(emergency_stops==1 && original_stop_matches==1,
                    "E02.anchor_at_most_one_independent_stop_HOLD");
                Require(ordinary_submits==0,"E02.anchor_stream_no_new_ordinary_Submit");
                const auto& anchor=prior[1].frame;
                const auto same_slot=[](const CanFrame& a,const CanFrame& b,unsigned joint) {
                    const auto offset=2U+10U*(joint-1U);
                    return std::equal(a.data.begin()+offset,a.data.begin()+offset+10,b.data.begin()+offset);
                };
                Require(!same_slot(anchor,selected.frame,1),"E02.anchor_distinct_from_revoked_target_full_slot");
                unsigned selected_entries=0,old_target_payloads=0;
                for(const auto& e:Sends(f)) {
                    selected_entries+=Mid(e.frame)==Mid(selected.frame);
                    if(e.at>=released && same_slot(e.frame,selected.frame,1))++old_target_payloads;
                }
                // Legacy assertion name: payload equality alone is not an ordinary retry.
                Require(selected_entries==1 && ordinary_submits==0,
                    "E02.original_target_exactly_one_physical_entry_no_payload_retry");
                const CanFrame* hold_anchor=after.size()>1 ? &after[1].frame : nullptr;
                Json anchor_proofs=Json::array();
                const auto* original_stop_terminal=Result(f,stop.ticket);
                if(hold_anchor) {
                    const auto first_hold=after[1].at;
                    // Stop/Anchor's internal invocation and exact input are not
                    // observed. Bound the candidate to genuinely accepted fresh
                    // pre-HOLD measurements, rather than assuming the prior goal.
                    // Reconstruct complete physical drains: owner timestamps the
                    // OLDEST RX, while native sample_seq counts accepted frames.
                    struct AnchorDrain {
                        std::uint64_t seq=0,first_exit=0,next_entry=0;
                        ModuleEvent last{};
                    };
                    std::vector<AnchorDrain> drains;
                    AnchorDrain drain{};std::uint64_t accepted_seq=0;
                    unsigned in_drain=0;std::set<unsigned> matched_replies;
                    const auto& modules=f.Modules();
                    for(std::size_t i=0;i<modules.size();++i) {
                        const auto& rx=modules[i];
                        if(rx.send || rx.slot!=1 || rx.phase!=1 || rx.at>=first_hold)continue;
                        Require(rx.module_identity==selected.module_identity && rx.generation==selected.generation,
                            "E02.anchor_RX_same_current_module_and_generation");
                        if(!rx.has_frame) {
                            Require(rx.error==int(ErrorCode::ECommandTimeout),"E02.anchor_complete_physical_drain_timeout");
                            if(in_drain) {drain.seq=accepted_seq;drains.push_back(drain);in_drain=0;drain={};}
                            continue;
                        }
                        const auto& raw=rx.frame;
                        Require(!rx.error && raw.id==1 && raw.fd && !raw.extended && !raw.remote && raw.dlc==12,
                            "E02.anchor_actual_successful_joint1_parent_RX");
                        const ModuleEvent* latest_tx=nullptr;
                        for(const auto& tx:modules)if(tx.send && tx.slot==1 && tx.phase==0 && tx.at<rx.at &&
                            (!latest_tx || tx.at>latest_tx->at))latest_tx=&tx;
                        const bool accepted=Mid(raw)==0 || (latest_tx && Mid(raw)==Mid(latest_tx->frame) &&
                            rx.at<latest_tx->at+30000 && matched_replies.insert(Mid(raw)).second);
                        // This Pass fixture has only MID0 or the sole matching
                        // current pending reply; do not count a rejected old MID.
                        Require(accepted,"E02.anchor_accepted_MID0_or_current_matching_reply_counter");
                        ++accepted_seq;++in_drain;drain.last=rx;
                        if(in_drain==1) {
                            unsigned exits=0;
                            for(std::size_t j=i+1;j<modules.size();++j) {
                                const auto& next=modules[j];if(next.slot!=1)continue;
                                if(!next.send && next.call_id==rx.call_id && next.phase==2) {drain.first_exit=next.at;++exits;}
                                if(next.phase==0) {drain.next_entry=next.at;break;}
                            }
                            Require(exits==1 && drain.first_exit>=rx.at && drain.next_entry>=drain.first_exit &&
                                drain.next_entry<first_hold,"E02.anchor_oldest_RX_raw_timestamp_real_interval");
                        }
                    }
                    Require(!in_drain && !drains.empty(),"E02.anchor_complete_preHOLD_parent_RX_drains");
                    for(const auto& d:drains) {
                        const auto& raw=d.last.frame;
                        const unsigned word=unsigned(raw.data[2])|(unsigned(raw.data[3])<<8);
                        // Exact native SignedDecode -> Encode round trip. This
                        // fixture has direction1 and no software-zero command.
                        const double rad=(double(word)-32768)/(word<32768?32768:32767)*12.5;
                        const auto encoded=unsigned(std::lround(32768.0+rad/12.5*(rad<0?32768:32767)));
                        if(encoded!=word || hold_anchor->data[2]!=(encoded&255) ||
                            hold_anchor->data[3]!=(encoded>>8))continue;
                        const auto degrees=static_cast<float>(rad*180/3.14159265358979323846);
                        for(const auto& ob:f.Observations())if(ob.kind==Observation::Snapshot && ob.instance==1 && !ob.error) {
                            const auto& snap=ob.snapshot;
                            const bool boot=std::equal(std::begin(snap.boot_id.bytes),std::end(snap.boot_id.bytes),selected.generation.boot.begin());
                            // binding.cpp's stop_pending presentation changes
                            // Valid to Stale/ECommandRejected without changing
                            // accepted raw data. Admit that presentation only in
                            // this actually observed Stop transaction's interval.
                            const bool pending_presentation=snap.validity==driver::Validity::Stale &&
                                snap.error==ErrorCode::ECommandRejected && ob.at>=stop.exit_at &&
                                (!original_stop_terminal || ob.exit_at<original_stop_terminal->at);
                            const bool healthy_presentation=snap.validity==driver::Validity::Valid && snap.error==ErrorCode::Ok;
                            if(!boot || (!healthy_presentation && !pending_presentation) ||
                                snap.timestamp_source!=driver::TimestampSource::HostReceive || snap.sample_seq!=d.seq ||
                                snap.sample_mono_us!=snap.received_mono_us || snap.sample_mono_us<d.first_exit ||
                                snap.sample_mono_us>d.next_entry || snap.sample_mono_us>=first_hold || !snap.max_age_ms ||
                                first_hold-snap.sample_mono_us>std::uint64_t{snap.max_age_ms}*1000 ||
                                first_hold-snap.sample_mono_us>std::uint64_t{o.max_age_b}*1000 ||
                                !(snap.measured_fields&driver::FieldMask(driver::ValueField::PositionDeg)) ||
                                snap.measured.position_deg!=degrees || !snap.measured.enabled || !(raw.data[9]&1) ||
                                (raw.data[9]&0x7e) || !snap.has_manufacturer_error || snap.manufacturer_error!=raw.data[9] ||
                                snap.measured.temperature_c!=static_cast<float>(int(raw.data[8])-40) || snap.measured.voltage_v!=raw.data[10])continue;
                            // Observer COPY may lag first HOLD. The accepted raw
                            // tuple and its actual physical interval predate it.
                            anchor_proofs.push_back({{"RX_entry",d.last.at},{"RX_call",d.last.call_id},
                                {"RX_MID",Mid(raw)},{"RX_position_word",word},{"native_encoded_word",encoded},
                                {"module",d.last.module_identity},{"generation_boot",d.last.generation.boot},
                                {"generation_module",d.last.generation.module},{"generation_helper",d.last.generation.helper},
                                {"drain_oldest_exit",d.first_exit},{"drain_next_entry",d.next_entry},
                                {"sample_seq",snap.sample_seq},{"sample",snap.sample_mono_us},{"received",snap.received_mono_us},
                                {"snapshot_copy_entry",ob.at},{"snapshot_copy_exit",ob.exit_at},
                                {"measured_deg",snap.measured.position_deg},{"age_at_first_HOLD",first_hold-snap.sample_mono_us},
                                {"snapshot_validity",unsigned(snap.validity)},{"snapshot_error",int(snap.error)},
                                {"stop_pending_presentation",pending_presentation}});
                            break;
                        }
                    }
                    Require(!anchor_proofs.empty(),"E02.first_stop_HOLD_exact_position_backed_by_accepted_fresh_raw_RX");
                    Require(std::equal(hold_anchor->data.begin()+4,hold_anchor->data.begin()+12,anchor.data.begin()+4),
                        "E02.stop_HOLD_nonposition_controls_match_genuine_prior_HOLD");
                }
                std::set<unsigned> stream_mids;
                constexpr std::array<std::uint8_t,10> neutral{{0,0x80,0,0x80,0,0,0,0,0,0x80}};
                for(std::size_t i=1;i<after.size();++i) {
                    const auto& e=after[i];const auto& frame=e.frame;
                    Require(e.at>selected.at && e.at<=observed_until && Mid(frame)!=0 &&
                        Mid(frame)!=Mid(selected.frame) && stream_mids.insert(Mid(frame)).second,
                        "E02.anchor_stream_actual_fresh_distinct_nonrevoked_MID");
                    Require(frame.fd && frame.dlc==64 && frame.id==0 && !frame.extended && !frame.remote &&
                        frame.bitrate_switch && frame.data[62]==0 && frame.data[63]==0,
                        "E02.anchor_stream_standard_FD64_aggregate");
                    // Legacy name: original anchor now means the positively backed first stop HOLD.
                    Require(hold_anchor && same_slot(frame,*hold_anchor,1),"E02.separate_fresh_stop_HOLD_original_anchor");
                    for(unsigned joint=1;joint<=6;++joint) {
                        Require(!Special(frame,joint,0xfc) && !Special(frame,joint,0xfd) && !Special(frame,joint,0xef),
                            "E02.anchor_stream_no_extra_FC_FD_EF_any_slot");
                        if(joint>1) {
                            const auto offset=2U+10U*(joint-1U);
                            Require(same_slot(frame,anchor,joint) &&
                                std::equal(neutral.begin(),neutral.end(),frame.data.begin()+offset),
                                "E02.anchor_stream_unused_slots_original_valid_neutral");
                        }
                    }
                    stream.push_back({{"MID",Mid(frame)},{"entry",e.at},{"parent_call",e.call_id},
                        {"module",e.module_identity},{"backed_first_stop_anchor_full_slot_equal",true}});
                }
                bool selected_sdk_success=false;
                for(const auto& e:f.SdkEvents())if(e.call==SdkCall::TransmitFd && e.phase==SdkPhase::Return &&
                    Mid(e.frame)==Mid(selected.frame) && e.at>=released && e.result==1)selected_sdk_success=true;
                // A real SDK0/parent error can fence the owner before any HOLD.
                // A healthy actual SDK1 return must expose a positive anchor stream.
                Require(!selected_sdk_success || parent_error!=0 || !stream.empty(),
                    "E02.healthy_actual_SDK1_positive_fresh_stop_anchor_stream");
                Trace(f,"fresh-stop-anchor-stream",{{"stop_command_id",stopid},{"stop_ticket",stop.ticket},
                    {"observed_from",released},{"observed_until",observed_until},
                    {"selected_MID",Mid(selected.frame)},{"original_anchor_MID",Mid(anchor)},
                    {"selected_parent_error",parent_error},{"selected_actual_SDK1",selected_sdk_success},
                    {"actual_emergency_transactions",stop_transactions},{"anchor_frame_count",stream.size()},
                    {"anchor_frames",stream},{"postrelease_ordinary_Submit",ordinary_submits},
                    {"observed_selected_payload_entries",old_target_payloads},
                    {"stop_anchor_equals_irrevocable_payload",hold_anchor && same_slot(*hold_anchor,selected.frame,1)},
                    {"first_HOLD_entry",after.size()>1?after[1].at:0},{"accepted_measurement_candidates",anchor_proofs},
                    {"proof_domain","bounded genuine accepted fresh pre-HOLD measurements; exact internal Stop Anchor input/time unobserved"}});
            }
        }
        Require(f.P65Hook(1).common==0 && f.P65Hook(1).physical==0,"D17.unused_physical1_context_never_called");
        Trace(f,"epoch-hook",{{"ordinal",ordinal},{"physical",physical},{"hit",frozen.hit_at},{"release",released},
            {"stop_entry",stop.at},{"stop_exit",stop.exit_at},{"epoch_before",stop.boundary_epoch_before},{"epoch_after",stop.boundary_epoch_after},
            {"deadline",deadline},{"prior_parent_calls",prior.size()},{"after_parent_calls",after.size()}});
        mapping_config=f.Config();f.Close();NoForbidden(f);
    }
    (void)mapping_config;MappingChecks(helper,evidence,physical?2:1);
}
// Dedicated D28 oracle: owner zero-attempt Failed and wire deadline Unknown
// are different observations. Never infer a physical attempt from wire Unknown.
// The returned copied-evidence audit also runs after PositiveStop/Close.
std::function<void(bool)> R01NewZeroAttemptProof(Fixture& f,const std::string& id,
        std::uint64_t sent,const IpcGeneration& generation) {
    const auto ack=*f.Ack(id);
    auto no_action=[&f,sent] { Require(Sends(f,sent).empty(),"R01.new_all_phases_zero_parent_action"); };
    if(!ack.accepted()) {
        Require(!ack.error_code().empty() && ack.error_code()!=ToString(ErrorCode::Ok),"R01.refusal_retains_real_nonOK_error");
        auto audit=[&f,id,sent,ack,no_action](bool closed) {
            no_action();unsigned successful=0,ipc_acks=0;Json receipts=Json::array(),clocks=Json::array();
            for(const auto& e:f.Observations())if(e.kind==Observation::Submit && e.at>=sent && e.ticket && !e.error)++successful;
            Require(successful==0,"R01.refusal_no_successful_command_Submit_DriverResult_NA");
            Require(f.Ack(id) && !f.Ack(id)->accepted() && f.Ack(id)->error_code()==ack.error_code() &&
                f.Ack(id)->message()==ack.message(),"R01.refusal_real_network_ACK_immutable");
            for(const auto& r:f.Replies())if(!r.error && r.reply.has_message() && r.reply.message().has_command_ack() &&
                r.reply.message().command_ack().command_id()==id) {
                const auto& a=r.reply.message().command_ack();++ipc_acks;
                Require(!a.accepted() && a.error_code()==ack.error_code() && a.message()==ack.message() &&
                    !r.route.empty() && !r.reply.request_id().empty() && r.reply.message().id()==r.reply.request_id(),
                    "R01.refusal_actual_RTIPC_ACK_error_ID_route");
                receipts.push_back({{"at",r.at},{"request_id",r.reply.request_id()},{"route",r.route},{"ACK",a.ShortDebugString()}});
            }
            for(const auto& c:f.AdmissionClocks())if(std::string(c.command_id.data(),c.id_bytes)==id)
                clocks.push_back({{"accepted",c.accepted},{"dispatch",c.dispatch},{"deadline",c.deadline_us},{"mono",c.mono_us}});
            Json disk;
            if(closed) {std::ifstream final(f.Output()+"/replay-final.json");Require(final.good(),"R01.refusal_actual_Close_replay_copy");final>>disk;}
            else disk=Json::parse(f.Disk());
            Trace(f,"R01-new-refusal",{{"command_id",id},{"ACK",ack.ShortDebugString()},{"successful_Submit",successful},
                {"observation",ipc_acks?"downstream refusal; matching actual RTIPC ACK observed":"Core/network refusal; no matching RTIPC ACK observed"},
                {"RTIPC_ACKs",receipts},{"actual_Admission_copies",clocks},{"stored_command_present",disk.at("commands").contains(id)},
                {"driver_result","N/A"},{"cause_beyond_observed_ACK_claimed",false}});
        };
        audit(false);return audit;
    }
    // Keep the original one-second route wait, even if wire Unknown arrives
    // before Host's sole PollResult consumer observes this original owner ticket.
    Require(f.Wait([&] {
        const auto* submitted=Submitted(f,1,sent);if(!submitted || !f.Terminal(id))return false;
        for(const auto& e:f.Observations())if(e.kind==Observation::Result && e.at>=sent &&
            e.result.ticket==submitted->ticket && (e.result.phase==driver::Phase::Failed ||
            e.result.phase==driver::Phase::Unknown || e.result.phase==driver::Phase::Confirmed))return true;
        return false;
    },1000000),"R01.new_actual_owner_terminal_and_network_route");
    const auto submitted=*Submitted(f,1,sent);Observation owner{};
    for(const auto& e:f.Observations())if(e.kind==Observation::Result && e.at>=sent && e.result.ticket==submitted.ticket &&
        (e.result.phase==driver::Phase::Failed || e.result.phase==driver::Phase::Unknown || e.result.phase==driver::Phase::Confirmed))owner=e;
    const auto deadline=submitted.command.deadline_mono_us;
    Require(submitted.command.instance_id==1 && submitted.command.operation==driver::Operation::SetLiftPositionDeg &&
        submitted.command.payload.kind==driver::PayloadKind::Position && submitted.command.payload.value==0.5F &&
        deadline>submitted.at && deadline<=submitted.at+500000,"R01.new_actual_original_Direct_deadline_le500");
    unsigned admissions=0;AdmissionClockCopy admission{};
    for(const auto& c:f.AdmissionClocks())if(std::string(c.command_id.data(),c.id_bytes)==id) {++admissions;admission=c;}
    Require(admissions==1 && admission.input_fits && admission.accepted && admission.dispatch && !admission.ambiguous &&
        admission.call && admission.tid && admission.phase==3 && admission.parse_matches==1 &&
        admission.pair_wall_hits==1 && admission.pair_mono_hits==1 && admission.admit_caller && admission.parse_caller &&
        admission.wall_caller && admission.mono_caller && admission.timeout_ms==3000,"R01.new_real_AdmissionClock_exact_command");
    Require(admission.parsed_us<=UINT64_MAX-std::uint64_t{admission.timeout_ms}*1000,"R01.new_Admission_expiry_no_overflow");
    const auto expiry=admission.parsed_us+std::uint64_t{admission.timeout_ms}*1000;
    Require(expiry>admission.wall_us && expiry-admission.wall_us<=UINT64_MAX-admission.mono_us &&
        admission.deadline_us==admission.mono_us+std::min(expiry-admission.wall_us,std::uint64_t{admission.timeout_ms}*1000) &&
        deadline<=admission.deadline_us,"R01.new_original_Binding_lease_within_actual_Core_admission");
    unsigned submits=0;bool submit_generation=false,poll_generation=false;
    for(const auto& e:f.Observations())if(e.kind==Observation::Submit && e.at>=sent && e.ticket && !e.error) {
        ++submits;Require(e.instance==1 && e.ticket==submitted.ticket,"R01.new_only_one_ordinary_outstanding");
    }
    for(const auto& a:f.ApiSamples())if(a.ticket==submitted.ticket && a.entry>=sent && !a.error) {
        if(a.method==0 && a.entry==submitted.at && a.exit==submitted.exit_at && a.instance==1 && a.generation==generation)submit_generation=true;
        if(a.method==3 && a.exit<=owner.at && a.instance==1 && a.generation==generation)poll_generation=true;
    }
    Require(submits==1 && submit_generation && poll_generation,"R01.new_actual_local_ticket_Submit_and_Host_Poll_new_generation");
    Require(owner.result.phase==driver::Phase::Failed && owner.result.completion_basis==driver::CompletionBasis::Unconfirmed &&
        owner.result.error==ErrorCode::ECommandTimeout && owner.result.instance_id==1 &&
        std::equal(generation.boot.begin(),generation.boot.end(),owner.result.boot_id.bytes) &&
        owner.result.event_mono_us>=deadline && owner.at>=owner.result.event_mono_us &&
        owner.detail.ticket==submitted.ticket && owner.detail.instance_id==1 &&
        std::string(owner.detail.message)=="original lease/epoch/live gate expired","R01.new_owner_zero_attempt_Failed_exact_expiry_cause");
    std::vector<ReplyObservation> terminals;
    for(const auto& r:f.Replies())if(!r.error && r.reply.has_message() && r.reply.message().has_command_result() &&
        r.reply.message().command_result().command_id()==id)terminals.push_back(r);
    Require(!terminals.empty(),"R01.new_successful_actual_RTIPC_result_receipt");
    const auto actual=terminals.front();const auto wire=actual.reply.message().command_result();
    Require(!actual.route.empty() && !actual.reply.request_id().empty() && actual.reply.message().id()==actual.reply.request_id(),
        "R01.new_actual_result_request_route_ID");
    Require(!wire.success() && wire.error_code()=="ECOMMAND_TIMEOUT" && wire.data().count("completion_basis") &&
        wire.data().at("completion_basis")=="unconfirmed" && wire.data().count("execution_state") &&
        wire.data().count("target_id") && wire.data().at("target_id")=="lift.b1","R01.new_wire_exact_timeout_unconfirmed_target");
    const auto state=wire.data().at("execution_state");
    const bool fallback=state=="unknown";
    Require((state=="failed" && wire.message()==owner.detail.message) ||
        (fallback && actual.at>=deadline && wire.message()=="ECOMMAND_TIMEOUT"),"R01.new_wire_owner_Failed_or_original_deadline_Unknown_only");
    auto same=[](const protocol::CommandResult& a,const protocol::CommandResult& b) {
        if(a.command_id()!=b.command_id() || a.success()!=b.success() || a.error_code()!=b.error_code() ||
            a.message()!=b.message() || a.data_size()!=b.data_size())return false;
        for(const auto& e:a.data()) {const auto found=b.data().find(e.first);if(found==b.data().end() || found->second!=e.second)return false;}
        return true;
    };
    Require(f.Wait([&]{return f.CheckDurable(id);},500000),"R01.new_durable_terminal_route");
    auto audit=[&f,id,sent,generation,submitted,owner,deadline,admission,actual,wire,state,fallback,same,no_action](bool closed) {
        no_action();unsigned accepted=0,terminal_count=0,acks=0,receipts=0,network_results=0;
        for(const auto& e:f.Observations())if(e.kind==Observation::Result && e.at>=sent && e.result.ticket==submitted.ticket) {
            Require(e.result.instance_id==1 && std::equal(generation.boot.begin(),generation.boot.end(),e.result.boot_id.bytes),"R01.new_no_ticket_boot_transplant");
            Require(e.result.phase==driver::Phase::Accepted || e.result.phase==driver::Phase::Failed,"R01.new_owner_never_Sent_Confirmed_or_Unknown");
            accepted+=e.result.phase==driver::Phase::Accepted;
            if(e.result.phase==driver::Phase::Failed) {
                ++terminal_count;Require(e.result.event_mono_us==owner.result.event_mono_us && e.result.error==owner.result.error &&
                    e.result.completion_basis==owner.result.completion_basis && std::string(e.detail.message)==owner.detail.message,
                    "R01.new_owner_terminal_immutable");
            }
        }
        Require(accepted==1 && terminal_count==1,"R01.new_one_original_owner_ticket_terminal");
        for(const auto& r:f.Replies())if(!r.error && r.reply.has_message()) {
            const auto& m=r.reply.message();
            if(m.has_command_ack() && m.command_ack().command_id()==id) {
                ++acks;Require(m.command_ack().accepted() && r.reply.request_id()==actual.reply.request_id() &&
                    r.route==actual.route && m.id()==r.reply.request_id() && r.at<=actual.at,"R01.new_actual_ACK_result_request_route_correlated");
            }
            if(m.has_command_result() && m.command_result().command_id()==id) {
                ++receipts;Require(r.reply.request_id()==actual.reply.request_id() && r.route==actual.route && m.id()==r.reply.request_id() &&
                    same(m.command_result(),wire) && (!fallback || r.at>=deadline),"R01.new_all_successful_RTIPC_terminals_immutable_exact");
            }
        }
        Require(acks==1 && receipts>=1,"R01.new_actual_ACK_and_result_receipts_present");
        for(const auto& m:f.Network())if(m.has_command_result() && m.command_result().command_id()==id) {
            ++network_results;Require(same(m.command_result(),wire),"R01.new_network_all_scalars_and_maps_equal_actual_RTIPC");
        }
        Require(network_results>=1,"R01.new_actual_network_terminal_present");
        Json disk;
        // Close removes its private runtime directory after preserving the real
        // joined persistence file; audit that exact copy after teardown.
        if(closed) {std::ifstream final(f.Output()+"/replay-final.json");Require(final.good(),"R01.new_actual_Close_replay_copy");final>>disk;}
        else disk=Json::parse(f.Disk());
        const auto& record=disk.at("commands").at(id);
        Require(record.at("phase")=="terminal","R01.new_actual_persisted_terminal");
        const auto bytes=security::DecodeBase64(record.at("result").get<std::string>());Require(bytes.ok(),"R01.new_durable_result_decodes");
        protocol::CommandResult stored;Require(stored.ParseFromArray(bytes.value().data(),static_cast<int>(bytes.value().size())) &&
            same(stored,wire),"R01.new_decoded_disk_all_scalars_and_maps_equal_actual_RTIPC");
        Trace(f,"R01-new-zero-attempt",{{"outcome",fallback?"owner_failed_wire_deadline_unknown":"owner_failed_wire_failed"},
            {"command_id",id},{"ticket",submitted.ticket},{"request_id",actual.reply.request_id()},{"route",actual.route},
            {"generation",{{"boot",generation.boot},{"module",generation.module},{"helper",generation.helper}}},
            {"original_Binding_deadline",deadline},{"Submit_entry",submitted.at},{"Submit_return",submitted.exit_at},
            {"actual_Core_AdmissionClock",{{"call",admission.call},{"parsed",admission.parsed_us},{"wall",admission.wall_us},
                {"mono",admission.mono_us},{"deadline",admission.deadline_us},{"timeout_ms",admission.timeout_ms}}},
            {"owner_event_at",owner.result.event_mono_us},{"owner_observation_at",owner.at},
            {"owner_phase","failed"},{"owner_detail",owner.detail.message},{"wire_state",state},{"actual_RTIPC_receipt_at",actual.at},
            {"wire_result",wire.ShortDebugString()},{"attempt_inference_from_wire_Unknown",false}});
    };
    audit(false);return audit;
}
void R01(const std::string& helper,const std::string& evidence) {
    Budget();auto o=Single();o.follow_position=false;Fixture f("R01-two-factories-C",helper,evidence,o);Ready(f);
    const auto id=Send(f,1,"1.0");
    Require(f.Wait([&]{for(const auto& e:Events(f,P65EventKind::Tx))if(e.occurrence==1)return true;return false;},400000),"R01.old_real_FC_HOLD_firsttarget_unconfirmed");
    P65Event target{};for(const auto& e:Events(f,P65EventKind::Tx))if(e.occurrence==1)target=e;
    Prelude(f,target);Require(!f.Terminal(id),"R01.old_target_not_arrived");
    const auto old_generation=target.packet.generation;const auto old_pid=target.pid;
    Require(f.Latest(1).measured.enabled,"R01.old_actual_enabled_feedback");
    const auto close_at=MonotonicUs();Require(f.CloseP65Endpoint(),"R01.actual_endpoint_Close_while_routes_live");
    TerminalProof(f,id,1,driver::Phase::Unknown,"R01.old_shutdown_real_Host_IPC_Core_disk_network");
    const auto old_terminal=f.Terminal(id)->SerializeAsString();
    const auto after_close=Sends(f,close_at).size();
    Require(after_close==0,"R01.old_maintenance_Close_zero_automatic_action");
    Require(f.RetireP65Generation(),"R01.old_join_reap_finaldrain_producer_retirement");
    const auto retired=MonotonicUs();
    Require(f.StartP65Generation(),"R01.explicit_second_factory");
    Require(f.Wait([&]{return f.Latest(1).sample_seq==0 && f.Latest(1).validity==driver::Validity::Missing;},500000),"R01.new_cold_Missing_sample0");
    f.Poll(20);Require(Sends(f,retired).empty(),"R01.new_startup_zero_FC_FD_EF_HOLD_target");
    Require(f.P65ControlSync(P65ControlKind::Resume),"R01.release_retained_physical_enabled_genuine_MID0");
    P65Event fresh{};
    Require(f.Wait([&]{
        for(const auto& e:Events(f,P65EventKind::Delivered))if(e.at>retired && e.rx.id==1 && Mid(e.rx)==0 && (e.rx.data[9]&1))fresh=e;
        return f.Ready(1) && f.Latest(1).measured.enabled && fresh.pid;
    },200000),"R01.retained_physical_enabled_observation");
    Require(fresh.pid && fresh.pid!=old_pid && fresh.packet.generation.boot!=old_generation.boot &&
        fresh.packet.generation.module!=old_generation.module && fresh.packet.generation.helper!=old_generation.helper,
        "R01.explicit_factory_new_module_helper_generation");
    bool bootstrap=false;
    for(const auto& e:f.Child())if(e.kind==pt::Kind::Bootstrap && e.at>retired && e.packet.generation==fresh.packet.generation)bootstrap=true;
    Require(bootstrap,"R01.new_actual_bootstrap_Packet_generation");
    Require(Sends(f,retired).empty(),"R01.enabled_RX_grants_no_own_enable_HOLD_carry");
    Require(f.Wait([&]{return f.NetworkReady("lift.b1");},1000000),"R01.new_actual_Core_status_route");
    const auto new_send_at=MonotonicUs();const auto new_id=Send(f,1,"0.5");
    Require(f.Wait([&]{return f.Ack(new_id)!=nullptr;},1000000),"R01.new_genuine_signed_ordinary_ACK");
    const auto audit_new=R01NewZeroAttemptProof(f,new_id,new_send_at,fresh.packet.generation);
    Require(Sends(f,retired).empty(),"R01.new_ordinary_zero_FC_HOLD_target");
    Require(f.Terminal(id) && f.Terminal(id)->SerializeAsString()==old_terminal,"R01.old_ticket_never_Confirmed_or_rewritten");
    Trace(f,"restart",{{"level","C"},{"old_pid",old_pid},{"new_pid",fresh.pid},{"old_boot",old_generation.boot},
        {"new_boot",fresh.packet.generation.boot},{"old_module",old_generation.module},{"new_module",fresh.packet.generation.module},
        {"old_helper",old_generation.helper},{"new_helper",fresh.packet.generation.helper},{"retired_at",retired},
        {"imported_fields",{"physical_enabled","encoded_position"}},{"physical_enabled",true},{"physical_stop_claim",false},
        {"new_ACK",f.Ack(new_id)->ShortDebugString()}});
    PositiveStop(f);f.Close();Require(Sends(f,retired).empty(),"R01.new_Close_destructor_zero_automatic_action");audit_new(true);NoForbidden(f);
}
void M02(const std::string& helper,const std::string& evidence) {
    Budget();auto o=Single(P65Scenario::AggregateFail);o.p65.four_p65=true;Fixture f("M02-four-first-candidates-C",helper,evidence,o);Ready(f,4);
    f.ParkP65Rx();Require(f.Wait([&]{return f.P65RxParked();},50000),"M02.idle_pre_real_RX_park_outside_Guard");
    std::array<protocol::Message,4> messages;std::array<std::string,4> ids;
    for(unsigned i=0;i<4;++i) {messages[i]=f.Signed(i+1,"0.0"+std::to_string(i+5));ids[i]=messages[i].command().command_id();}
    const auto burst=MonotonicUs();for(auto& message:messages)f.Send(message);
    Require(f.WaitSignals([&]{for(unsigned i=1;i<=4;++i)if(!Submitted(f,i))return false;return true;},burst+100000),"M02.four_actual_signed_Direct_Submit_accepted");
    std::uint64_t earliest=UINT64_MAX;Json members=Json::array();
    for(unsigned i=1;i<=4;++i) {
        const auto submitted=*Submitted(f,i);earliest=std::min(earliest,submitted.command.deadline_mono_us);
        Require(submitted.at>=burst && submitted.command.deadline_mono_us>MonotonicUs(),"M02.original_lease_live_before_release");
        const auto snapshot=f.Latest(i);Require(snapshot.sample_seq && MonotonicUs()-snapshot.sample_mono_us<100000,"M02.actual_cached_sample_fresh100_before_release");
        members.push_back({{"id",ids[i-1]},{"ticket",submitted.ticket},{"instance",i},{"entry",submitted.at},{"deadline",submitted.command.deadline_mono_us},{"sample",snapshot.sample_mono_us}});
    }
    const auto release=MonotonicUs();Require(release<earliest,"M02.release_before_earliest_original500");f.ReleaseP65Rx();
    Require(f.Wait([&]{return !Events(f,P65EventKind::FailedAggregate).empty();},300000),"M02.one_actual_four_FIRST_candidate_frame_SDK0");
    const auto faults=Events(f,P65EventKind::FailedAggregate);Require(faults.size()==1,"M02.exactly_one_original_SDK_failed_call");const auto fault=faults.front();
    Require(f.Wait([&]{for(const auto& id:ids)if(!f.Ack(id))return false;return true;},50000),"M02.four_actual_direct_ACKs");
    for(unsigned i=1;i<=4;++i) {
        const auto submitted=*Submitted(f,i);unsigned clocks=0;AdmissionClockCopy c{};
        Require(f.Ack(ids[i-1])->accepted(),"M02.four_real_signed_Direct_ACK_accepted");
        for(const auto& clock:f.AdmissionClocks())if(std::string(clock.command_id.data(),clock.id_bytes)==ids[i-1]) {++clocks;c=clock;}
        Require(clocks==1,"M02.actual_AdmissionClock_copy_present");
        Require(c.input_fits && c.accepted && c.dispatch && !c.ambiguous && c.call && c.tid &&
            c.phase==3 && c.parse_matches==1 && c.pair_wall_hits==1 && c.pair_mono_hits==1 &&
            c.admit_caller && c.parse_caller && c.wall_caller && c.mono_caller && c.timeout_ms==3000 &&
            c.timeout_ms==messages[i-1].command().timeout_ms() &&
            std::string(c.timestamp.data(),c.timestamp_bytes)==messages[i-1].command().ts(),
            "M02.actual_Core_AdmissionClock_unique_accepted_original_input");
        const auto parsed=core::ParseTimestampUs(messages[i-1].command().ts());
        Require(parsed.ok() && c.parsed_us==parsed.value(),"M02.actual_Core_original_signed_timestamp_parse");
        const auto timeout_us=std::uint64_t{c.timeout_ms}*1000;
        Require(c.parsed_us<=UINT64_MAX-timeout_us,"M02.actual_Core_signed_expiry_no_overflow");
        const auto expiry=c.parsed_us+timeout_us;
        Require(expiry>c.wall_us && expiry-c.wall_us<=UINT64_MAX-c.mono_us,
            "M02.actual_Core_signed_expiry_live_and_mono_no_overflow");
        // Core retains its original signed-expiry budget. Its captured clock pair
        // precedes persistence; it is independent of the downstream Direct lease.
        const auto core_deadline=c.mono_us+std::min(expiry-c.wall_us,timeout_us);
        Require(c.deadline_us==core_deadline,"M02.actual_Core_original_signed_expiry_formula");
        // Observation.at is sampled immediately before the actual Binding Submit,
        // not when main drains it. The internal RT decision time is not observed:
        // its earlier authorization may only tighten the Core deadline to <=500ms
        // from this later Submit entry; no equality with either clock is claimed.
        Require(c.mono_us<=submitted.at && submitted.at<=submitted.exit_at && submitted.at>=burst,
            "M02.actual_Core_to_Binding_Submit_monotonic_order");
        Require(submitted.at<=UINT64_MAX-500000,"M02.actual_Binding_Direct500_upper_no_overflow");
        const auto binding_deadline=submitted.command.deadline_mono_us;
        Require(binding_deadline>submitted.at && binding_deadline<=core_deadline &&
            binding_deadline<=submitted.at+500000,"M02.actual_AdmissionClock_original_Direct500");
        members[i-1]["clock_domains"]={{"Core_call",c.call},{"Core_tid",c.tid},
            {"signed_timestamp",messages[i-1].command().ts()},{"timeout_ms",c.timeout_ms},
            {"parsed_us",c.parsed_us},{"signed_expiry_wall_us",expiry},{"Core_wall_us",c.wall_us},
            {"Core_mono_us",c.mono_us},{"Core_deadline_us",c.deadline_us},
            {"Binding_Submit_entry_us",submitted.at},{"Binding_Submit_return_us",submitted.exit_at},
            {"Binding_deadline_us",binding_deadline},{"Binding_remaining_at_entry_us",binding_deadline-submitted.at},
            {"Direct_lease_upper_from_entry_us",submitted.at+500000},{"RT_decision_time_observed",false}};
    }
    P65Event selected{};unsigned preceding_first=0;
    for(const auto& e:Events(f,P65EventKind::Tx)) {
        if(e.call_id==fault.call_id)selected=e;
        else if(e.at<fault.at)preceding_first|=unsigned(e.occurrence);
    }
    Require(selected.occurrence==15 && preceding_first==0 && selected.tx.dlc==64,"M02.four_FIRST_target_candidates_no_carried_substitution");
    Require(selected.tx_at>=release && selected.tx_at<earliest && selected.tx_at-burst<400000,"M02.candidate_before_earliest500_and_stable400");
    for(unsigned joint=1;joint<=4;++joint)Prelude(f,selected,joint);
    unsigned sdk0=0;
    for(const auto& e:f.SdkEvents())if(e.call==SdkCall::TransmitFd && e.phase==SdkPhase::Return && e.call_id==fault.call_id &&
        e.packet.request_seq==fault.packet.request_seq && e.packet.generation==fault.packet.generation && e.frame.data==fault.tx.data && e.result==0)++sdk0;
    Require(sdk0==1,"M02.single_actual_outer_SDK0_same_Packet_full64");
    bool parent_failure=false;
    for(const auto& e:f.Modules())if(e.send && e.phase==1 && Mid(e.frame)==fault.mid && e.error && e.at>=fault.tx_at)parent_failure=true;
    Require(parent_failure,"M02.actual_shared_parent_Send_failure");
    for(unsigned i=1;i<=4;++i)TerminalProof(f,ids[i-1],i,driver::Phase::Unknown,"M02.all_four_candidates_unknown");
    const auto count=Sends(f).size();f.Poll(110);Require(Sends(f).size()==count,"M02.no_hidden_resend_or_FC_revive");
    Trace(f,"cohort",{{"level","C"},{"members",members},{"burst",burst},{"release",release},{"earliest_original_deadline",earliest},
        {"failed_call",fault.call_id},{"Packet_seq",fault.packet.request_seq},{"MID",fault.mid},{"first_mask",selected.occurrence},{"prior_first_mask",preceding_first},
        {"SDK_result",fault.sdk_result},{"full64",fault.tx.data}});
    // This generation is permanently sealed after the failed aggregate. Prove
    // the real stop invocation and its honest rejection, not a fabricated ticket.
    const auto stop_from=f.Observations().size(),reply_from=f.Replies().size();
    const auto stop_sent=MonotonicUs();const auto stop_id=Send(f,1,"0","estop");
    Require(f.Wait([&]{return f.Ack(stop_id)!=nullptr;},1000000),"C.signed_estop_ACK");
    Require(f.Ack(stop_id)->accepted(),"C.signed_estop_accepted");
    ipc::Reply stop_ack,stop_reply;Json stop_calls=Json::array();
    const auto same_stop_result=[](const protocol::CommandResult& a,const protocol::CommandResult& b) {
        if(a.command_id()!=b.command_id() || a.success()!=b.success() || a.error_code()!=b.error_code() ||
            a.message()!=b.message() || a.data_size()!=b.data_size())return false;
        for(const auto& field:a.data()) {
            const auto found=b.data().find(field.first);
            if(found==b.data().end() || found->second!=field.second)return false;
        }
        return true;
    };
    Require(f.Wait([&]{
        std::array<unsigned,4> calls{};stop_calls=Json::array();
        for(std::size_t n=stop_from;n<f.Observations().size();++n) {
            const auto& e=f.Observations()[n];
            if(e.kind!=Observation::Stop || e.stop.reason!=driver::StopReason::Emergency)continue;
            if(e.at<stop_sent || e.instance<1 || e.instance>4 || ++calls[e.instance-1]!=1 ||
                e.stop.instance_id!=e.instance || e.exit_at<e.at || e.stop.deadline_mono_us<=e.at ||
                e.error!=int(ErrorCode::EDeviceOffline) || e.ticket || !e.mailbox_epoch_observed ||
                e.boundary_epoch_after!=e.boundary_epoch_before)return false;
            unsigned api_matches=0;
            for(const auto& api:f.ApiSamples())if(api.method==1 && api.instance==e.instance &&
                api.entry==e.at && api.exit==e.exit_at && api.error==e.error && api.ticket==0 &&
                api.generation==fault.packet.generation)++api_matches;
            if(api_matches!=1)return false;
            stop_calls.push_back({{"instance",e.instance},{"entry",e.at},{"return",e.exit_at},
                {"deadline",e.stop.deadline_mono_us},{"error",e.error},{"ticket",e.ticket},
                {"epoch_before",e.boundary_epoch_before},{"epoch_after",e.boundary_epoch_after},
                {"same_generation_API_matches",api_matches}});
        }
        if(!std::all_of(calls.begin(),calls.end(),[](unsigned n){return n==1;}))return false;
        unsigned acks=0,terminals=0;
        for(std::size_t n=reply_from;n<f.Replies().size();++n) {
            const auto& r=f.Replies()[n];if(r.error || r.at<stop_sent || !r.reply.has_message())continue;
            const auto& message=r.reply.message();
            if(message.has_command_ack() && message.command_ack().command_id()==stop_id) {++acks;stop_ack=r.reply;}
            if(message.has_command_result() && message.command_result().command_id()==stop_id) {++terminals;stop_reply=r.reply;}
        }
        const auto* network=f.Terminal(stop_id);
        if(acks!=1 || terminals!=1 || !network || !stop_ack.message().command_ack().accepted() ||
            stop_ack.message().command_ack().error_code()!="EOK" || stop_ack.request_id()!=stop_reply.request_id() ||
            !stop_ack.has_state() || !same_stop_result(stop_reply.message().command_result(),*network))return false;
        const auto& result=stop_reply.message().command_result();
        if(result.success() || result.error_code()!="EDEVICE_OFFLINE" || !result.data().count("execution_state") ||
            result.data().at("execution_state")!="unknown" || !result.data().count("completion_basis") ||
            result.data().at("completion_basis")!="unconfirmed")return false;
        // The ACK's copied state belongs to this exact estop round. Later
        // Watchdog/Shutdown rounds cannot substitute for its four Unknowns.
        const auto& state=stop_ack.state();std::array<unsigned,4> outcomes{};
        if(state.stop_request_count()!=4 || state.stop_unknown_count()!=4 || state.stop_outcomes_size()!=4 ||
            !state.has_message() || !state.message().has_status() || !state.message().status().estop_latched())return false;
        for(const auto& out:state.stop_outcomes()) {
            if(out.instance_id()<1 || out.instance_id()>4 || ++outcomes[out.instance_id()-1]!=1 ||
                out.execution_state()!="unknown" || out.completion_basis()!="unconfirmed" ||
                out.error_code()!="EDEVICE_OFFLINE" || !out.event_seq())return false;
        }
        return f.State().has_message() && f.State().message().has_status() && f.State().message().status().estop_latched();
    },500000),"C.actual_RequestStop_positive");
    const auto stop_observed_until=MonotonicUs();
    const auto isolated=[&] {
        for(const auto& e:f.Modules())if(e.send && e.phase==0 && e.at>=stop_sent)return false;
        for(const auto& e:f.SdkEvents())if(e.at>=stop_sent && e.phase==SdkPhase::Enter &&
            (e.call==SdkCall::Transmit || e.call==SdkCall::TransmitFd))return false;
        for(const auto& e:f.Observations())if(e.kind==Observation::Submit && e.at>=stop_sent)return false;
        return true;
    };
    Require(isolated(),"M02.sealed_stop_no_new_parent_Send_SDK_transmit_or_Submit");
    Trace(f,"sealed-stop",{{"command_id",stop_id},{"sent",stop_sent},{"observed_until",stop_observed_until},
        {"actual_Emergency_calls",stop_calls},{"RTIPC_ACK",stop_ack.ShortDebugString()},
        {"RTIPC_terminal",stop_reply.ShortDebugString()},{"network_terminal",f.Terminal(stop_id)->ShortDebugString()},
        {"proof_domain","actual calls rejected EDeviceOffline before epoch change; internal Seal instant unobserved"},
        {"ordinary_journal_required",false},{"mechanical_stop_claim",false}});
    f.Close();Require(isolated(),"M02.sealed_stop_Close_no_Send_SDK_transmit_or_Submit");NoForbidden(f);MappingChecks(helper,evidence,3);
}
void MappingChecks(const std::string& helper,const std::string& evidence,unsigned group) {
    Budget();const auto start=MonotonicUs();RunP65MappingChecks(helper,evidence,group);Budget();
    std::ofstream(evidence+"/mapping-budget.json")<<Json{{"group",group},{"start",start},{"end",MonotonicUs()},
        {"absolute_functional_deadline",functional_end},{"case_timeout_seconds",30}}.dump(2);
}
} // namespace
int km3::lift::p3g::P65Main(int argc,char** argv) {
    std::setvbuf(stdout,nullptr,_IOLBF,0);
    std::string selector,helper,evidence;std::set<std::string> options;
    if(argc!=7)return 2;
    for(int i=1;i+1<argc;i+=2) {
        const std::string option=argv[i];if(!options.insert(option).second)return 2;
        if(option=="--case")selector=argv[i+1];else if(option=="--helper")helper=argv[i+1];
        else if(option=="--evidence")evidence=argv[i+1];else return 2;
    }
    if(helper.empty()||evidence.empty() || (selector!="P01"&&selector!="P02"&&selector!="E01"&&selector!="E02"&&selector!="R01"&&selector!="M02"))return 2;
    const auto start=MonotonicUs();functional_end=start+22000000;SetCaseDeadline(functional_end);
    std::filesystem::create_directories(evidence);
    const auto output=std::filesystem::path(evidence)/(selector+"-"+std::to_string(::getpid())+"-"+std::to_string(start));
    if(!std::filesystem::create_directory(output))return 2;
    std::printf("evidence run directory=%s\nrunning 1 test case=%s skips=0 pid=%ld\n",output.c_str(),selector.c_str(),long(::getpid()));
    AllocationPositive();
    try {
        if(selector=="P01")P01(helper,output.string());else if(selector=="P02")P02(helper,output.string());
        else if(selector=="E01"||selector=="E02")Estop(helper,output.string(),selector=="E02");
        else if(selector=="R01")R01(helper,output.string());else M02(helper,output.string());
    } catch(const std::exception& e) {
        if(!km3test::FailureCount())km3test::ReportFailure(__FILE__,__LINE__,e.what());
        std::fprintf(stderr,"fixture exception: %s\n",e.what());
    }
    ProbeSummary(output.string());
    const auto end=MonotonicUs();KM3_CHECK(end-start<30000000);
    std::ofstream(output/"case-budget.json")<<Json{{"start",start},{"functional_deadline",functional_end},
        {"end",end},{"elapsed_us",end-start},{"functional_cap_us",22000000},{"cleanup_reserve_us",5000000},{"runner_margin_us",3000000},
        {"checks",km3test::CheckCount()},{"failures",km3test::FailureCount()},{"skips",0}}.dump(2);
    std::printf("1 case, %d checks, %d failures, 0 skips\n",km3test::CheckCount(),km3test::FailureCount());
    return km3test::FailureCount()?1:0;
}
int main(int argc,char** argv){return km3::lift::p3g::P65Main(argc,argv);}
