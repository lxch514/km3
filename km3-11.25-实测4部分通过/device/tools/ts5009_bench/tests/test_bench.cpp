#include "ts5009_bench_c.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <vector>
extern "C" void km3_ts5009_bench_test_failure(int);
extern "C" void km3_ts5009_bench_test_clock(std::uint64_t);
extern "C" unsigned km3_ts5009_bench_test_sent(unsigned);
extern "C" void km3_ts5009_bench_test_peer_fault(unsigned, int);
using Json = nlohmann::json;
unsigned assertions = 0;
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        ++assertions;                                                                              \
        if (!(x)) {                                                                                \
            std::cerr << __LINE__ << ": " #x "\n";                                                 \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (0)
std::string Config() {
    return R"({"schema":1,"nodes":[{"node_id":1},{"node_id":3}]})";
}
void* Create(bool readonly = true) {
    void* handle = nullptr;
    CHECK(km3_ts5009_bench_create(Config().c_str(), 1, readonly, &handle) == 0);
    CHECK(handle != nullptr);
    return handle;
}
Json Snapshot(void* handle) {
    size_t required = 0;
    CHECK(km3_ts5009_bench_snapshot_json(handle, nullptr, 0, &required) == KM3_TS5009_BUFFER);
    std::vector<char> bytes(required);
    CHECK(km3_ts5009_bench_snapshot_json(handle, bytes.data(), bytes.size(), &required) == 0);
    return Json::parse(bytes.data());
}
void OutputMotionExtension() {
    CHECK(km3_ts5009_bench_output_motion_abi_version() == 1);
    void* output = nullptr;
    CHECK(
        km3_ts5009_bench_create(R"({"nodes":[{"node_id":1,"reduction_ratio":7.5,"direction":-1}]})",
                                1, 0, &output) == 0);
    const auto untouched = Snapshot(output);
    CHECK(untouched["nodes"][0]["origin_output_degrees"].is_null());
    CHECK(km3_ts5009_bench_validate_output_motion(output, 1, 0, 0, 4) == 0);
    for (const auto angle : {0.0001, 25.0, std::numeric_limits<double>::infinity(),
                             std::numeric_limits<double>::quiet_NaN()})
        CHECK(km3_ts5009_bench_validate_output_motion(output, 1, 0, angle, 4) != 0);
    CHECK(km3_ts5009_bench_validate_output_motion(output, 1, 2, 0.4, 4) != 0);
    CHECK(km3_ts5009_bench_validate_output_motion(output, 33, 0, 0.4, 4) != 0);
    CHECK(km3_ts5009_bench_validate_output_motion(output, 1, 0, 0.4, 0.1) != 0);
    CHECK(Snapshot(output)["tx_count"] == untouched["tx_count"]);
    CHECK(km3_ts5009_bench_refresh(output, 1, 0) == 0);
    const auto origin = Snapshot(output)["nodes"][0];
    CHECK(origin["origin_output_degrees"] == -100000.0 * 0.01 / 7.5);
    CHECK(origin["ratio_field_verified"] == false);
    CHECK(origin["direction_field_verified"] == false);
    const auto before_zero = Snapshot(output)["tx_count"];
    CHECK(km3_ts5009_bench_move_output(output, 1, 0, 0, 4) != 0);
    CHECK(Snapshot(output)["tx_count"] == before_zero);
    CHECK(km3_ts5009_bench_move_output(output, 1, 0, 0.4, 4) == 0);
    auto state = Snapshot(output);
    // Hand calculated: delta=-300, target=99700=0x18574, speed=30=0x001E.
    CHECK(state["tx_audit"]["records"].size() == 5);
    CHECK(state["tx_audit"]["records"][4]["hex"] == "A4 00 1E 00 74 85 01 00");
    CHECK(state["nodes"][0]["motion_target_raw"] == 99700);
    CHECK(state["nodes"][0]["motion_target_output_degrees"] == -99700.0 * 0.01 / 7.5);
    const auto during_motion = state["tx_count"];
    CHECK(km3_ts5009_bench_validate_output_motion(output, 1, 0, 0, 4) == 0);
    CHECK(km3_ts5009_bench_validate_output_motion(
              output, 1, 0, std::numeric_limits<double>::quiet_NaN(), 4) != 0);
    CHECK(Snapshot(output)["tx_count"] == during_motion);
    CHECK(km3_ts5009_bench_refresh(output, 1, 0) == 0);
    CHECK(km3_ts5009_bench_refresh(output, 1, 0) == 0);
    CHECK(km3_ts5009_bench_move_output(output, 1, 1, -132, 4) == 0);
    state = Snapshot(output);
    // Absolute -132deg * 7.5 *100 *-1 =99000=0x182B8, not snapshot-relative input.
    CHECK(state["tx_audit"]["records"][4]["hex"] == "A4 00 1E 00 B8 82 01 00");
    CHECK(state["nodes"][0]["cumulative_raw"] == 1000);
    int cross_validate = 0, cross_move = 0;
    std::thread thread([&] {
        cross_validate = km3_ts5009_bench_validate_output_motion(output, 1, 0, 0, 4);
        cross_move = km3_ts5009_bench_move_output(output, 1, 0, 0.4, 4);
    });
    thread.join();
    CHECK(cross_validate != 0 && cross_move != 0);
    CHECK(Snapshot(output)["tx_count"] == state["tx_count"]);
    (void)km3_ts5009_bench_destroy(output);
    auto* readonly = Create();
    const auto readonly_tx = Snapshot(readonly)["tx_count"];
    CHECK(km3_ts5009_bench_validate_output_motion(readonly, 1, 0, 0.25, 2.5) == 0);
    CHECK(km3_ts5009_bench_move_output(readonly, 1, 0, 0.25, 2.5) != 0);
    CHECK(Snapshot(readonly)["tx_count"] == readonly_tx);
    CHECK(km3_ts5009_bench_destroy(readonly) == 0);
    auto* exception = Create(false);
    CHECK(km3_ts5009_bench_refresh(exception, 1, 0) == 0);
    const auto stops = km3_ts5009_bench_test_sent(0x81);
    km3_ts5009_bench_test_failure(1);
    CHECK(km3_ts5009_bench_move_output(exception, 1, 0, 0.25, 2.5) == 1000);
    CHECK(km3_ts5009_bench_test_sent(0x81) > stops);
    CHECK(Snapshot(exception)["emergency_invoked"] == true);
    (void)km3_ts5009_bench_destroy(exception);
}
void GroupMotionExtension() {
    CHECK(km3_ts5009_bench_group_motion_abi_version() == 1);
    km3_ts5009_bench_test_clock(1000000);
    void* handle = Create(false);
    CHECK(km3_ts5009_bench_refresh(handle, 1, 0) == 0);
    CHECK(km3_ts5009_bench_refresh(handle, 3, 0) == 0);
    CHECK(km3_ts5009_bench_move_linear_group(handle, 1, 0, 1, 1) != 0);
    CHECK(Snapshot(handle)["tx_audit"]["records"].empty());
    CHECK(km3_ts5009_bench_move_linear_group(handle, 5, 0, 1, 1) == 0);
    auto state = Snapshot(handle);
    CHECK(state["last_action"]["action"] == "linear_group_motion");
    CHECK(state["last_action"]["members"].size() == 2);
    for (const auto& member : state["last_action"]["members"]) {
        CHECK(member["sent"] == true);
        CHECK(member.contains("target_raw"));
    }
    std::vector<Json> moves;
    for (const auto& frame : state["tx_audit"]["records"])
        if (frame["hex"].get<std::string>().rfind("A4 ", 0) == 0)
            moves.push_back(frame);
    CHECK(moves.size() == 2);
    // Counter increments on every Receive call, including empty reads. Equal
    // values prove both A4 sends precede waiting for either acknowledgement.
    CHECK(moves[0]["receive_sequence"] == moves[1]["receive_sequence"]);
    CHECK(km3_ts5009_bench_stop_linear_group(handle, 1) == 0);
    state = Snapshot(handle);
    CHECK(state["last_action"]["action"] == "linear_group_stop");
    CHECK(state["tx_audit"]["records"][0]["hex"] == "81 00 00 00 00 00 00 00");
    CHECK(state["tx_audit"]["records"][1]["hex"] == "81 00 00 00 00 00 00 00");
    // Close confirms STOP/hold but does not return either axis to its initial
    // physical position. Preserve that separate restoration failure.
    const auto close_result = km3_ts5009_bench_close(handle);
    CHECK(close_result != 0);
    state = Snapshot(handle);
    CHECK(state["tx_audit"]["overflow"] == false);
    CHECK(state["exit"]["nodes"][0]["brake_hold_confirmed"] == true);
    CHECK(state["exit"]["nodes"][1]["brake_hold_confirmed"] == true);
    for (const auto& report : state["exit"]["nodes"]) {
        CHECK(report["stop_sent"] == true);
        CHECK(report["physical_stop_observed"] == true);
        CHECK(report["position_restored"] == false);
    }
    CHECK(km3_ts5009_bench_destroy(handle) == close_result);

    handle = Create(false);
    km3_ts5009_bench_test_peer_fault(3, 3);  // Known status fault on sibling.
    CHECK(km3_ts5009_bench_move_linear_group(handle, 5, 0, 1, 1) != 0);
    state = Snapshot(handle);
    for (const auto& frame : state["tx_audit"]["records"])
        CHECK(frame["hex"].get<std::string>().rfind("A4 ", 0) != 0);
    km3_ts5009_bench_test_peer_fault(3, 0);
    (void)km3_ts5009_bench_destroy(handle);
    km3_ts5009_bench_test_clock(0);
}
void MultiNodeMotionAndBrakeExtensions() {
    constexpr uint32_t n32 = uint32_t{1} << 31;
    constexpr uint32_t selected = 1 | 4 | n32;
    constexpr uint32_t all = selected | 16;
    const std::string config = R"({"nodes":[{"node_id":1},{"node_id":3},{"node_id":5},{"node_id":32}]})";
    const auto create = [&](bool readonly = false) {
        void* handle = nullptr;
        CHECK(km3_ts5009_bench_create(config.c_str(), 1, readonly, &handle) == 0);
        CHECK(handle != nullptr);
        for (const auto node : {1, 3, 5, 32}) CHECK(km3_ts5009_bench_refresh(handle, node, 0) == 0);
        return handle;
    };
    const auto brake_writes = [](const Json& snapshot, bool apply) {
        std::vector<unsigned> ids;
        for (const auto& frame : snapshot["tx_audit"]["records"])
            if (frame["hex"].get<std::string>().rfind(apply ? "8C 00 " : "8C 01 ", 0) == 0)
                ids.push_back(frame["id"].get<unsigned>() - 0x140);
        return ids;
    };
    CHECK(km3_ts5009_bench_group_brake_abi_version() == 1);
    km3_ts5009_bench_test_clock(1000000);
    auto* handle = create();
    CHECK(km3_ts5009_bench_action(handle, 1, KM3_TS5009_BRAKE_APPLY, 0, 0, 1) == 0);
    CHECK(km3_ts5009_bench_toggle_group_brake(handle, selected) == 0);
    auto state = Snapshot(handle);
    auto action = state["last_action"];
    CHECK(action["action"] == "group_brake_toggle");
    CHECK(action["node_mask"] == selected);
    CHECK(action["error"] == 0);
    CHECK(action["brake"] == "刹住");
    CHECK(action["members"].size() == 3);
    CHECK(action["members"][0]["node_id"] == 1);
    CHECK(action["members"][0]["sent"] == false);
    CHECK(action["members"][0]["write_attempted"] == false);
    CHECK(action["members"][1]["write_attempted"] == true);
    CHECK(action["members"][1]["sent"] == true);
    for (const auto& member : action["members"]) {
        CHECK(member["observation_confirmed"] == true);
        CHECK(member["brake"] == "刹住");
    }
    CHECK((brake_writes(state, true) == std::vector<unsigned>{3, 32}));
    CHECK(state["nodes"][2]["brake"] == "释放");
    const auto& records = state["tx_audit"]["records"];
    CHECK(records.size() == 16);
    for (size_t i = 0; i < 12; ++i) {
        const auto hex = records[i]["hex"].get<std::string>();
        CHECK(hex.rfind("8C 00 ", 0) != 0 && hex.rfind("8C 01 ", 0) != 0);
        CHECK(records[i]["id"] != 0x145);
    }
    CHECK(records[13]["hex"] == "8C 10 00 00 00 00 00 00");
    CHECK(records[15]["hex"] == "8C 10 00 00 00 00 00 00");
    CHECK(km3_ts5009_bench_toggle_group_brake(handle, selected) == 0);
    state = Snapshot(handle);
    CHECK(state["last_action"]["brake"] == "释放");
    CHECK(state["last_action"]["action_seq"].get<unsigned>() == action["action_seq"].get<unsigned>() + 1);
    CHECK((brake_writes(state, false) == std::vector<unsigned>{1, 3, 32}));
    CHECK(km3_ts5009_bench_toggle_group_brake(handle, all) == 0);
    CHECK((brake_writes(Snapshot(handle), true) == std::vector<unsigned>{1, 3, 5, 32}));
    CHECK(km3_ts5009_bench_toggle_group_brake(handle, all) == 0);
    CHECK((brake_writes(Snapshot(handle), false) == std::vector<unsigned>{1, 3, 5, 32}));
    CHECK(km3_ts5009_bench_toggle_group_brake(handle, 1 | 2) != 0);
    CHECK(Snapshot(handle)["tx_audit"]["records"].empty());

    // A fault first seen in a later member's live preflight sends no brake writes.
    km3_ts5009_bench_test_peer_fault(32, 3);
    CHECK(km3_ts5009_bench_toggle_group_brake(handle, selected) != 0);
    state = Snapshot(handle);
    CHECK(state["last_action"]["brake"] == "未知");
    CHECK(brake_writes(state, true).empty() && brake_writes(state, false).empty());
    km3_ts5009_bench_test_peer_fault(32, 0);
    (void)km3_ts5009_bench_destroy(handle);

    handle = create();
    // One HAL-accepted write has no ACK. Keep the first member's independent
    // readback and forbid both a write to the later member and a retry.
    km3_ts5009_bench_test_peer_fault(3, 2);
    CHECK(km3_ts5009_bench_toggle_group_brake(handle, selected) != 0);
    state = Snapshot(handle);
    action = state["last_action"];
    CHECK(state["control_quarantined"] == true);
    CHECK((brake_writes(state, true) == std::vector<unsigned>{1, 3}));
    CHECK(action["brake"] == "刹住");
    CHECK(action["members"][0]["observation_confirmed"] == true);
    CHECK(action["members"][1]["sent"] == true);
    CHECK(action["members"][1]["observation_confirmed"] == false);
    CHECK(action["members"][1]["brake"] == "未知");
    CHECK(action["members"][2]["write_attempted"] == false);
    CHECK(km3_ts5009_bench_toggle_group_brake(handle, selected) != 0);
    CHECK(Snapshot(handle)["tx_audit"]["records"].empty());
    km3_ts5009_bench_test_peer_fault(3, 0);
    (void)km3_ts5009_bench_destroy(handle);

    // The first member completes its independent readback, but the second
    // member's preflight expires meanwhile. A partial ECommandRejected still
    // quarantines the native ABI despite there being no transport fault.
    const auto short_age =
        R"({"nodes":[{"node_id":1},{"node_id":3,"max_preflight_age_ms":2}]})";
    CHECK(km3_ts5009_bench_create(short_age, 1, 0, &handle) == 0);
    CHECK(km3_ts5009_bench_refresh(handle, 1, 0) == 0);
    CHECK(km3_ts5009_bench_refresh(handle, 3, 0) == 0);
    km3_ts5009_bench_test_peer_fault(1, 16);
    CHECK(km3_ts5009_bench_toggle_group_brake(handle, 5) == 2005);
    state = Snapshot(handle);
    action = state["last_action"];
    CHECK(action["brake"] == "刹住");
    CHECK(action["members"][0]["observation_confirmed"] == true);
    CHECK(action["members"][1]["write_attempted"] == false);
    CHECK((brake_writes(state, true) == std::vector<unsigned>{1}));
    CHECK(state["control_quarantined"] == true);
    CHECK(km3_ts5009_bench_toggle_group_brake(handle, 5) == 2005);
    CHECK(Snapshot(handle)["tx_audit"]["records"].empty());
    km3_ts5009_bench_test_peer_fault(1, 0);
    (void)km3_ts5009_bench_destroy(handle);

    for (const auto mask : {selected, all}) {
        handle = create();
        CHECK(km3_ts5009_bench_move_linear_group(handle, mask, 0, 1, 1) == 0);
        state = Snapshot(handle);
        CHECK(state["managed_group_mask"] == mask);
        std::vector<Json> moves;
        for (const auto& frame : state["tx_audit"]["records"])
            if (frame["hex"].get<std::string>().rfind("A4 ", 0) == 0)
                moves.push_back(frame);
        CHECK(moves.size() == (mask == selected ? 3 : 4));
        for (const auto& frame : moves) {
            CHECK((mask & (uint32_t{1} << (frame["id"].get<unsigned>() - 0x141))) != 0);
            CHECK(frame["receive_sequence"] == moves[0]["receive_sequence"]);
        }
        CHECK(km3_ts5009_bench_stop_linear_group(handle, n32) == 0);
        state = Snapshot(handle);
        CHECK(state["last_action"]["node_mask"] == mask);
        CHECK(state["tx_audit"]["records"].size() == moves.size());
        const auto close_result = km3_ts5009_bench_close(handle);
        CHECK(close_result != 0);  // Movements changed position from the initial observation.
        state = Snapshot(handle);
        CHECK(state["tx_audit"]["overflow"] == false);
        for (const auto& report : state["exit"]["nodes"])
            if (mask & (uint32_t{1} << (report["node_id"].get<unsigned>() - 1)))
                CHECK(report["brake_hold_confirmed"] == true);
        CHECK(km3_ts5009_bench_destroy(handle) == close_result);
    }
    handle = create(true);
    CHECK(km3_ts5009_bench_toggle_group_brake(handle, selected) != 0);
    CHECK(Snapshot(handle)["tx_audit"]["records"].empty());
    CHECK(km3_ts5009_bench_destroy(handle) == 0);
    km3_ts5009_bench_test_clock(0);
}
void LinearMotionExtension() {
    CHECK(km3_ts5009_bench_linear_motion_abi_version() == 1);
    km3_ts5009_bench_test_clock(1000000);
    for (const int direction : {1, -1}) {
        Json config = {{"nodes", {{{"node_id", 1}, {"direction", direction}}}}};
        void* handle = nullptr;
        CHECK(km3_ts5009_bench_create(config.dump().c_str(), 1, 0, &handle) == 0);
        CHECK(km3_ts5009_bench_refresh(handle, 1, 0) == 0);
        const auto before = Snapshot(handle);
        CHECK(before["nodes"][0]["travel_mm_per_output_rev"] == 113.04);
        CHECK(before["nodes"][0]["max_relative_mm"] == 1.57);
        CHECK(before["nodes"][0]["origin_mm"] == before["nodes"][0]["output_position_mm"]);
        CHECK(before["nodes"][0]["brake"] == "释放");
        CHECK(km3_ts5009_bench_validate_linear_motion(handle, 1, 0, 1, 1) == 0);
        CHECK(km3_ts5009_bench_validate_linear_motion(handle, 1, 0, -1, 0.3) == 0);
        CHECK(km3_ts5009_bench_validate_linear_motion(handle, 1, 0, 1.57, 1) == 0);
        // Both sides round to the same raw position as +/-1.57. The requested
        // millimeters still exceed the single-jog limit and must be rejected.
        for (const auto mm : {std::nextafter(1.57, 2.0), std::nextafter(-1.57, -2.0), 0.000001})
            CHECK(km3_ts5009_bench_validate_linear_motion(handle, 1, 0, mm, 1) != 0);
        CHECK(km3_ts5009_bench_validate_linear_motion(handle, 1, 0, 1, 0.001) != 0);
        CHECK(Snapshot(handle)["tx_count"] == before["tx_count"]);
        CHECK(km3_ts5009_bench_action(handle, 1, KM3_TS5009_SET_SESSION_ZERO, 0, 0, 0) == 0);
        CHECK(km3_ts5009_bench_move_linear(handle, 1, 1, std::nextafter(1.57, 2.0), 1) != 0);
        const auto rejected = Snapshot(handle);
        for (const auto& frame : rejected["tx_audit"]["records"]) {
            const auto hex = frame["hex"].get<std::string>();
            CHECK(hex.rfind("A4 ", 0) != 0 && hex.rfind("8C 01 ", 0) != 0);
        }
        CHECK(rejected["nodes"][0]["automatic_brake_used"] == false);
        CHECK(km3_ts5009_bench_move_linear(handle, 1, 0, 1, 1) == 0);
        const auto moved = Snapshot(handle);
        CHECK(moved["last_action"]["action"] == "linear_motion");
        CHECK(moved["last_action"]["quantized_speed_mm_s"].get<double>() <= 1);
        CHECK(moved["nodes"][0]["motion_target_raw"] == 100000 + direction * 11465);
        CHECK(std::abs(moved["nodes"][0]["motion_target_mm"].get<double>() - 1) < 0.00005);
        const auto& motion = moved["tx_audit"]["records"];
        CHECK(motion.back()["hex"] ==
              (direction == 1 ? "A4 00 72 00 69 B3 01 00" : "A4 00 72 00 D7 59 01 00"));
        CHECK(km3_ts5009_bench_stop_linear(handle, 1) == 0);
        const auto stopped = Snapshot(handle);
        CHECK(stopped["tx_audit"]["records"][0]["hex"] == "81 00 00 00 00 00 00 00");
        CHECK(stopped["last_action"]["observation_confirmed"] == false);
        CHECK(stopped["nodes"][0]["automatic_brake_pending"] == true);
        CHECK(stopped["nodes"][0]["automatic_brake_confirmed"] == false);
        bool confirmed = false, apply_then_read = false;
        for (unsigned i = 0; i < 6 && !confirmed; ++i) {
            CHECK(km3_ts5009_bench_refresh(handle, 1, 0) == 0);
            const auto polled = Snapshot(handle);
            const auto& frames = polled["tx_audit"]["records"];
            for (std::size_t j = 1; j < frames.size(); ++j)
                if (frames[j - 1]["hex"] == "8C 00 00 00 00 00 00 00" &&
                    frames[j]["hex"] == "8C 10 00 00 00 00 00 00")
                    apply_then_read = true;
            confirmed = polled["nodes"][0]["automatic_brake_confirmed"];
        }
        CHECK(confirmed && apply_then_read);
        // An absolute move to the local zero must return to the original motor
        // coordinate even when the axis direction is reversed.
        CHECK(km3_ts5009_bench_move_linear(handle, 1, 1, 0, 0.3) == 0);
        const auto returning = Snapshot(handle);
        CHECK(returning["nodes"][0]["motion_target_raw"] == 100000);
        CHECK(returning["tx_audit"]["records"].back()["hex"] == "A4 00 22 00 A0 86 01 00");
        CHECK(km3_ts5009_bench_close(handle) == 0);
        const auto closed = Snapshot(handle);
        const auto& report = closed["exit"]["nodes"][0];
        CHECK(report["brake_hold_confirmed"] == true);
        CHECK(report["brake_restored"] == false);
        CHECK(report["initial_brake"] == "释放" && report["final_brake"] == "刹住");
        CHECK(report["position_restored"] == true);
        for (const auto& frame : closed["tx_audit"]["records"])
            CHECK(frame["hex"] != "8C 01 00 00 00 00 00 00");
        CHECK(km3_ts5009_bench_destroy(handle) == 0);
    }
    auto* readonly = Create();
    CHECK(km3_ts5009_bench_validate_linear_motion(readonly, 1, 0, 1, 0.3) == 0);
    CHECK(km3_ts5009_bench_move_linear(readonly, 1, 0, 1, 0.3) != 0);
    CHECK(km3_ts5009_bench_stop_linear(readonly, 1) != 0);
    CHECK(Snapshot(readonly)["tx_count"] == 0);
    CHECK(km3_ts5009_bench_destroy(readonly) == 0);

    // Shutdown must poll the moving node before either idle node's pending
    // brake, even if the idle node comes first in the configured order.
    auto* moving_last = Create(false);
    CHECK(km3_ts5009_bench_refresh(moving_last, 1, 0) == 0);
    CHECK(km3_ts5009_bench_refresh(moving_last, 3, 0) == 0);
    CHECK(km3_ts5009_bench_move_linear(moving_last, 3, 0, 0.001, 0.3) == 0);
    CHECK(km3_ts5009_bench_stop_linear(moving_last, 1) == 0);
    // Mock feedback remains above stationary speed for 1.5 s. A tight burst
    // of six polls cannot complete before this motor coasts to a stop.
    km3_ts5009_bench_test_peer_fault(3, 14);
    CHECK(km3_ts5009_bench_close(moving_last) == 0);
    km3_ts5009_bench_test_peer_fault(3, 0);
    const auto ordered = Snapshot(moving_last);
    CHECK(ordered["tx_audit"]["records"][2]["id"] == 0x143);
    CHECK(ordered["tx_audit"]["overflow"] == false);
    unsigned coasting_reads = 0;
    for (const auto& frame : ordered["tx_audit"]["records"])
        if (frame["id"] == 0x143 && frame["hex"] == "9C 00 00 00 00 00 00 00")
            ++coasting_reads;
    CHECK(coasting_reads > 6);
    CHECK(ordered["exit"]["nodes"][0]["brake_hold_confirmed"] == true);
    CHECK(ordered["exit"]["nodes"][1]["brake_hold_confirmed"] == true);
    CHECK(km3_ts5009_bench_destroy(moving_last) == 0);

    auto* no_settle = Create(false);
    CHECK(km3_ts5009_bench_refresh(no_settle, 1, 0) == 0);
    CHECK(km3_ts5009_bench_refresh(no_settle, 3, 0) == 0);
    CHECK(km3_ts5009_bench_move_linear(no_settle, 1, 0, 0.001, 0.3) == 0);
    km3_ts5009_bench_test_peer_fault(1, 15);
    CHECK(km3_ts5009_bench_close(no_settle) == 2004);
    km3_ts5009_bench_test_peer_fault(1, 0);
    const auto unresolved = Snapshot(no_settle);
    CHECK(unresolved["tx_audit"]["overflow"] == false);
    CHECK(unresolved["exit"]["nodes"][0]["brake_hold_confirmed"] == false);
    CHECK(unresolved["exit"]["nodes"][0]["observation_error"] == 2004);
    for (const auto& frame : unresolved["tx_audit"]["records"])
        CHECK(frame["hex"] != "8C 00 00 00 00 00 00 00");
    CHECK(km3_ts5009_bench_destroy(no_settle) == 2004);

    km3_ts5009_bench_test_clock(1000000);
    auto* late = Create(false);
    CHECK(km3_ts5009_bench_refresh(late, 1, 0) == 0);
    CHECK(km3_ts5009_bench_refresh(late, 3, 0) == 0);
    CHECK(km3_ts5009_bench_move_linear(late, 1, 0, 0.001, 0.3) == 0);
    km3_ts5009_bench_test_clock(8000000);
    CHECK(km3_ts5009_bench_refresh(late, 1, 0) == 0);
    CHECK(km3_ts5009_bench_refresh(late, 1, 0) == 0);
    CHECK(Snapshot(late)["nodes"][0]["automatic_brake_confirmed"] == true);
    const auto late_result = km3_ts5009_bench_close(late);
    const auto late_end = Snapshot(late);
    if (late_result != 2004)
        std::cerr << "managed late exit: " << late_end["exit"].dump() << '\n';
    CHECK(late_result == 2004);
    CHECK(late_end["exit"]["nodes"][0]["brake_hold_confirmed"] == true);
    CHECK(late_end["exit"]["nodes"][0]["observation_error"] == 2004);
    CHECK(late_end["exit"]["nodes"][1]["physical_stop_observed"] == true);
    CHECK(km3_ts5009_bench_destroy(late) == 2004);
    km3_ts5009_bench_test_clock(0);
}
void MaintenanceExtension() {
    CHECK(km3_ts5009_bench_maintenance_abi_version() == 1);
    constexpr unsigned clear = KM3_TS5009_CLEAR_FAULT;
    constexpr unsigned mechanical = KM3_TS5009_SET_MECHANICAL_ZERO;
    constexpr unsigned local = KM3_TS5009_SET_SESSION_ZERO;
    const auto action = [](void* handle, unsigned op, unsigned confirmation = 1) {
        return km3_ts5009_bench_action(handle, 1, op, 0, 0, confirmation);
    };
    const auto records = [](const Json& snapshot) { return snapshot["tx_audit"]["records"]; };
    const auto count = [&](const Json& snapshot, const std::string& prefix) {
        unsigned total = 0;
        for (const auto& frame : records(snapshot))
            if (frame["hex"].get<std::string>().rfind(prefix, 0) == 0)
                ++total;
        return total;
    };
    km3_ts5009_bench_test_clock(1000000);
    auto* readonly = Create();
    for (auto op : {clear, mechanical, local}) {
        CHECK(action(readonly, op) != 0);
        auto snapshot = Snapshot(readonly);
        CHECK(records(snapshot).empty());
        CHECK(snapshot["last_action"]["write_attempted"] == false);
        CHECK(snapshot["last_action"]["error"] != 0);
    }
    CHECK(km3_ts5009_bench_destroy(readonly) == 0);

    auto* healthy = Create(false);
    CHECK(km3_ts5009_bench_refresh(healthy, 1, 0) == 0);
    CHECK(action(healthy, clear, 0) != 0);
    CHECK(records(Snapshot(healthy)).empty());
    CHECK(action(healthy, mechanical, 0) != 0);
    CHECK(records(Snapshot(healthy)).empty());
    CHECK(action(healthy, local, 2) != 0);
    CHECK(records(Snapshot(healthy)).empty());
    CHECK(km3_ts5009_bench_action(healthy, 1, clear, 0, 1, 1) != 0);
    CHECK(records(Snapshot(healthy)).empty());
    CHECK(km3_ts5009_bench_action(healthy, 1, mechanical, 1, 0, 1) != 0);
    CHECK(records(Snapshot(healthy)).empty());
    CHECK(km3_ts5009_bench_action(healthy, 256, local, 0, 0, 0) != 0);
    CHECK(records(Snapshot(healthy)).empty());
    CHECK(action(healthy, clear) == 0);
    auto snapshot = Snapshot(healthy);
    CHECK(records(snapshot).size() == 1 && count(snapshot, "9A") == 1);
    CHECK(snapshot["last_action"]["sent"] == false);
    CHECK(snapshot["last_action"]["readback_confirmed"] == true);
    CHECK(snapshot["last_action"]["fault_readback_error"] == 0);
    const auto clear_seq = snapshot["last_action"]["action_seq"];
    CHECK(action(healthy, mechanical) != 0);  // Released brake despite fresh stopped feedback.
    snapshot = Snapshot(healthy);
    CHECK(count(snapshot, "19") == 0);
    CHECK(snapshot["nodes"][0]["mechanical_zero_attempted"] == false);
    CHECK(snapshot["last_action"]["action_seq"] > clear_seq);

    // Establish an unchanged physical restore origin, then shift the session at 100360.
    CHECK(km3_ts5009_bench_action(healthy, 1, KM3_TS5009_JOG, 360, 360, 0) == 0);
    for (auto op : {clear, mechanical, local}) {
        CHECK(action(healthy, op) != 0);
        CHECK(records(Snapshot(healthy)).empty());
    }
    CHECK(km3_ts5009_bench_refresh(healthy, 1, 0) == 0);
    CHECK(km3_ts5009_bench_refresh(healthy, 1, 0) == 0);
    CHECK(action(healthy, local, 0) == 0);
    snapshot = Snapshot(healthy);
    CHECK(records(snapshot).size() == 8);
    for (const auto* prefix : {"9A", "9C", "8C 10", "92"}) CHECK(count(snapshot, prefix) == 2);
    const auto node = snapshot["nodes"][0];
    CHECK(node["origin_raw"] == 100000 && node["multi_angle_raw"] == 100360);
    CHECK(node["session_zero_raw"] == 100360 && node["output_degrees"] == 0.0);
    CHECK(node["physical_output_degrees"].get<double>() > 0.0);
    CHECK(node["cumulative_raw"] == 360);
    CHECK(snapshot["last_action"]["observation_confirmed"] == true);
    CHECK(snapshot["last_action"]["write_attempted"] == false);
    CHECK(km3_ts5009_bench_move_output(healthy, 1, 1, -0.05, 1) == 0);
    snapshot = Snapshot(healthy);
    CHECK(records(snapshot).back()["hex"] == "A4 00 24 00 54 87 01 00");  // Raw 100180.
    CHECK(km3_ts5009_bench_refresh(healthy, 1, 0) == 0);
    CHECK(km3_ts5009_bench_refresh(healthy, 1, 0) == 0);
    CHECK(km3_ts5009_bench_action(healthy, 1, KM3_TS5009_RETURN_ORIGIN, 0, 360, 0) == 0);
    CHECK(records(Snapshot(healthy)).back()["hex"] == "A4 00 68 01 A0 86 01 00");
    (void)km3_ts5009_bench_destroy(healthy);

    for (int mode : {3, 10, 13}) {
        auto* fault = Create(false);
        CHECK(km3_ts5009_bench_refresh(fault, 1, 0) == 0);
        km3_ts5009_bench_test_peer_fault(1, mode);
        // Pre-motion discovery of a fresh idle fault rejects the write but permits v.
        CHECK(km3_ts5009_bench_move_output(fault, 1, 0, 0.1, 1) != 0);
        snapshot = Snapshot(fault);
        CHECK(count(snapshot, "A4") == 0 && snapshot["control_quarantined"] == false);
        CHECK(snapshot["nodes"][0]["device_fault"] == true);
        CHECK(action(fault, KM3_TS5009_BRAKE_TOGGLE) != 0);
        CHECK(records(Snapshot(fault)).empty());
        CHECK(km3_ts5009_bench_refresh(fault, 1, 0) == 0);
        CHECK((action(fault, clear) == 0) == (mode == 3));
        snapshot = Snapshot(fault);
        CHECK(count(snapshot, "9B") == 1);
        CHECK(count(snapshot, "88") == 0 && count(snapshot, "80") == 0);
        CHECK(snapshot["last_action"]["write_attempted"] == true);
        CHECK(snapshot["last_action"]["sent"] == true);
        CHECK(snapshot["last_action"]["reply_confirmed"] == (mode != 13));
        CHECK(snapshot["last_action"]["readback_confirmed"] == (mode == 3));
        CHECK(snapshot["control_quarantined"] == (mode == 13));
        if (mode != 13) {
            CHECK(records(snapshot).back()["hex"] == "9A 00 00 00 00 00 00 00");
            CHECK(snapshot["last_action"]["fault_readback_error"] == (mode == 3 ? 0 : 8));
        } else {
            CHECK(snapshot["last_action"]["fault_readback_error"].is_null());
            km3_ts5009_bench_test_peer_fault(1, 0);
            CHECK(action(fault, clear) != 0);
            CHECK(records(Snapshot(fault)).empty());
        }
        km3_ts5009_bench_test_peer_fault(1, 0);
        (void)km3_ts5009_bench_destroy(fault);
    }

    for (int mode : {0, 6, 7, 11, 12}) {
        auto* rom = Create(false);
        CHECK(km3_ts5009_bench_refresh(rom, 1, 0) == 0);
        CHECK(action(rom, KM3_TS5009_BRAKE_APPLY) == 0);
        km3_ts5009_bench_test_peer_fault(1, mode);
        CHECK((action(rom, mechanical) == 0) == (mode == 0));
        snapshot = Snapshot(rom);
        const bool attempted = mode == 0 || mode >= 11;
        const auto& rx = snapshot["tx_audit"]["mechanical_zero_rx"];
        CHECK(rx["overflow"] == false);
        if (mode == 0 || mode == 11) {
            CHECK(rx["records"].size() == 1);
            CHECK(rx["records"][0]["request_id"] == rx["records"][0]["id"]);
            CHECK(rx["records"][0]["hex"] ==
                  (mode == 0 ? "19 00 00 00 00 00 34 12" : "19 00 00 01 1D B2 00 00"));
        } else {
            CHECK(rx["records"].empty());
        }
        CHECK(count(snapshot, "19") == unsigned(attempted));
        CHECK(count(snapshot, "88") == 0 && count(snapshot, "80") == 0);
        CHECK(snapshot["nodes"][0]["mechanical_zero_attempted"] == attempted);
        CHECK(snapshot["nodes"][0]["mechanical_zero_pending"] == (mode == 0));
        CHECK(snapshot["last_action"]["pending_repower"] == (mode == 0));
        CHECK(snapshot["last_action"]["readback_confirmed"] == false);
        CHECK(snapshot["last_action"]["reply_confirmed"] == (mode == 0));
        if (mode == 0) {
            CHECK(snapshot["last_action"]["encoder_offset"] == 0x1234);
            CHECK(snapshot["last_action"]["reply_layout"] == "v2_35");
        } else {
            CHECK(snapshot["last_action"]["encoder_offset"].is_null());
            CHECK(snapshot["last_action"]["reply_layout"].is_null());
        }
        km3_ts5009_bench_test_peer_fault(1, 0);
        if (attempted) {
            const auto wire_count = km3_ts5009_bench_test_sent(0x19);
            for (auto op : {mechanical, KM3_TS5009_RUN + 0u, KM3_TS5009_BRAKE_RELEASE + 0u,
                            KM3_TS5009_BRAKE_TOGGLE + 0u})
                CHECK(action(rom, op) != 0);
            CHECK(km3_ts5009_bench_move_output(rom, 1, 0, 0.1, 1) != 0);
            CHECK(km3_ts5009_bench_test_sent(0x19) == wire_count);
            CHECK(km3_ts5009_bench_close(rom) != 0);
            snapshot = Snapshot(rom);
            CHECK(count(snapshot, "8C 01") == 0 && count(snapshot, "80") == 0);
        }
        (void)km3_ts5009_bench_destroy(rom);
    }
    for (unsigned node : {1u, 3u}) {
        for (int mode : {19, 20, 21}) {
            void* rom = nullptr;
            const auto config = std::string("{\"nodes\":[{\"node_id\":") +
                                std::to_string(node) + "}]}";
            CHECK(km3_ts5009_bench_create(config.c_str(), 1, 0, &rom) == 0);
            CHECK(km3_ts5009_bench_refresh(rom, node, 0) == 0);
            CHECK(km3_ts5009_bench_action(rom, node, KM3_TS5009_BRAKE_APPLY, 0, 0, 1) == 0);
            km3_ts5009_bench_test_peer_fault(node, mode);
            const auto writes_before = km3_ts5009_bench_test_sent(0x19);
            const auto perform = [&] { return km3_ts5009_bench_action(rom, node, mechanical, 0, 0, 1); };
            const bool matched = mode == 19;
            CHECK((perform() == 0) == matched);
            snapshot = Snapshot(rom);
            const auto& receipt = snapshot["last_action"];
            CHECK(receipt["reply_confirmed"] == matched && receipt["pending_repower"] == matched);
            CHECK(receipt["encoder_offset"].is_null());
            CHECK(receipt["reply_layout"] == (matched ? Json("bus_identical") : Json(nullptr)));
            CHECK(snapshot["nodes"][0]["mechanical_zero_pending"] == matched);
            const auto& rx = snapshot["tx_audit"]["mechanical_zero_rx"]["records"];
            CHECK(rx.size() == 1 && rx[0]["hex"] == "19 00 00 00 00 00 00 00");
            CHECK(rx[0]["rx_origin"] == (mode == 19 ? "bus" : mode == 20 ? "local_host" : "unknown"));
            CHECK(perform() != 0);
            CHECK(km3_ts5009_bench_test_sent(0x19) == writes_before + 1);
            km3_ts5009_bench_test_peer_fault(node, 0);
            (void)km3_ts5009_bench_destroy(rom);
        }
    }
    for (int mode : {17, 18}) {
        void* rom = nullptr;
        const char* firmware =
            R"({"nodes":[{"node_id":4,"motor_state_profile":"firmware_20_30","state_profile_evidence":"mock-only profile fixture"}]})";
        CHECK(km3_ts5009_bench_create(firmware, 1, 0, &rom) == 0);
        CHECK(km3_ts5009_bench_refresh(rom, 4, 0) == 0);
        CHECK(km3_ts5009_bench_action(rom, 4, KM3_TS5009_BRAKE_APPLY, 0, 0, 1) == 0);
        km3_ts5009_bench_test_peer_fault(4, mode);
        const bool matched = mode == 17;
        const auto perform = [&] {
            return km3_ts5009_bench_action(rom, 4, mechanical, 0, 0, 1);
        };
        const auto writes_before = km3_ts5009_bench_test_sent(0x19);
        CHECK((perform() == 0) == matched);
        snapshot = Snapshot(rom);
        const auto& receipt = snapshot["last_action"];
        CHECK(receipt["write_attempted"] == true && receipt["sent"] == true);
        CHECK(receipt["reply_confirmed"] == matched && receipt["pending_repower"] == matched);
        CHECK(receipt["readback_confirmed"] == false && receipt["encoder_offset"].is_null());
        CHECK(receipt["reply_layout"] == (matched ? Json("field_variant") : Json(nullptr)));
        CHECK(snapshot["nodes"][0]["mechanical_zero_pending"] == matched);
        const auto& rx = snapshot["tx_audit"]["mechanical_zero_rx"]["records"];
        CHECK(rx.size() == 1 && rx[0]["request_id"] == 0x144 && rx[0]["id"] == 0x144);
        CHECK(rx[0]["hex"] ==
              (matched ? "19 00 00 00 91 C7 00 00" : "19 00 00 00 00 00 00 00"));
        CHECK(perform() != 0);
        CHECK(km3_ts5009_bench_test_sent(0x19) == writes_before + 1);
        km3_ts5009_bench_test_peer_fault(4, 0);
        (void)km3_ts5009_bench_destroy(rom);
    }
    km3_ts5009_bench_test_clock(0);
}

void GroupMechanicalZeroExtension() {
    CHECK(km3_ts5009_bench_group_mechanical_zero_abi_version() == 1);
    constexpr uint32_t selected = 0x80000005u;
    const char* config = R"({"nodes":[{"node_id":1},{"node_id":3},{"node_id":5},{"node_id":32}]})";
    const char* mixed_config =
        R"({"nodes":[{"node_id":1},{"node_id":3,"motor_state_profile":"firmware_20_30","state_profile_evidence":"mock-only profile fixture"},{"node_id":5},{"node_id":32}]})";
    const auto create = [&](bool readonly = false, const char* override_config = nullptr) {
        void* handle = nullptr;
        CHECK(km3_ts5009_bench_create(override_config ? override_config : config, 1, readonly,
                                    &handle) == 0);
        CHECK(handle != nullptr);
        return handle;
    };
    const auto apply = [](void* handle, unsigned id) {
        CHECK(km3_ts5009_bench_refresh(handle, id, 0) == 0);
        CHECK(km3_ts5009_bench_action(handle, id, KM3_TS5009_BRAKE_APPLY, 0, 0, 1) == 0);
    };
    const auto audit_records = [](const Json& snapshot) {
        return snapshot.at("tx_audit").at("records");
    };
    const auto expect_safety_prefix = [](const Json& records, const std::vector<unsigned>& nodes) {
        const std::string cycle[]{"9A 00", "9C 00", "8C 10", "92 00"};
        CHECK(records.size() >= nodes.size() * 4);
        for (std::size_t i = 0; i < nodes.size() * 4; ++i) {
            CHECK(records[i]["id"] == 0x140u + nodes[i / 4]);
            CHECK(records[i]["hex"].get<std::string>().rfind(cycle[i % 4], 0) == 0);
        }
    };

    km3_ts5009_bench_test_clock(1000000);
    auto* handle = create();
    for (auto id : {1u, 3u})
        apply(handle, id);
    const auto zero = [&](uint32_t mask = 0x80000005u, unsigned confirmation = 1) {
        return km3_ts5009_bench_set_group_mechanical_zero(handle, mask, confirmation);
    };
    for (const auto mask : {0u, 1u, selected | 2u}) {
        CHECK(zero(mask) != 0);
        CHECK(audit_records(Snapshot(handle)).empty());
    }
    for (unsigned confirmation : {0u, 2u}) {
        CHECK(zero(selected, confirmation) != 0);
        CHECK(audit_records(Snapshot(handle)).empty());
    }
    CHECK(zero() == 2005);  // The last selected node's brake is still released.
    auto state = Snapshot(handle);
    auto receipt = state["last_action"];
    CHECK(receipt["action"] == "group_mechanical_zero");
    CHECK(receipt["node_mask"] == selected);
    CHECK(receipt["failed_node"] == 32 && receipt["phase"] == "stability");
    CHECK(receipt["members"][2]["error"] == 2005);
    CHECK(state["control_quarantined"] == false);
    const auto safety = audit_records(state);
    CHECK(safety.size() == 20);
    expect_safety_prefix(safety, {1, 1, 3, 3, 32});

    apply(handle, 32);
    CHECK(zero() == 0);
    state = Snapshot(handle);
    const auto records = audit_records(state);
    CHECK(records.size() == 27);
    expect_safety_prefix(records, {1, 1, 3, 3, 32, 32});
    receipt = state["last_action"];
    CHECK(receipt["error"] == 0 && receipt["members"].size() == 3);
    std::size_t index = 0;
    for (auto id : {1u, 3u, 32u}) {
        const auto member = receipt["members"][index];
        CHECK(member["node_id"] == id && member["error"] == 0);
        CHECK(member["write_attempted"] == true && member["sent"] == true);
        CHECK(member["reply_confirmed"] == true && member["pending_repower"] == true);
        CHECK(member["encoder_offset"] == 0x1234);
        CHECK(records[24 + index]["hex"] == "19 00 00 00 00 00 00 00");
        CHECK(records[24 + index]["id"] == 0x140u + id);
        if (index)
            CHECK(records[24 + index]["receive_sequence"].get<unsigned>() >
                  records[23 + index]["receive_sequence"].get<unsigned>());
        ++index;
    }
    CHECK(zero() == 2005);
    CHECK(audit_records(Snapshot(handle)).empty());
    (void)km3_ts5009_bench_destroy(handle);

    for (auto protected_config : {
             R"({"nodes":[{"node_id":1},{"node_id":3},{"node_id":32,"soft_max_raw":200000}]})"}) {
        handle = create(false, protected_config);
        CHECK(zero() == 2005);
        char message[512]{};
        std::size_t required = 0;
        CHECK(km3_ts5009_bench_last_error(message, sizeof(message), &required) == 0);
        CHECK(std::string(message).find("32") != std::string::npos);
        state = Snapshot(handle);
        CHECK(state["last_action"]["phase"] == "range");
        CHECK(state["last_action"]["failed_node"] == 32);
        CHECK(state["control_quarantined"] == false);
        CHECK(audit_records(state).empty());
        (void)km3_ts5009_bench_destroy(handle);
    }

    const char* ranged = R"({"nodes":[{"node_id":1,"bench_min_mm":-100,"bench_max_mm":100},{"node_id":3,"bench_min_mm":-100,"bench_max_mm":100},{"node_id":32,"bench_min_mm":-100,"bench_max_mm":100}]})";
    handle = create(false, ranged);
    for (auto id : {1u, 3u, 32u})
        apply(handle, id);
    const auto before = Snapshot(handle);
    CHECK(zero() == 0);
    state = Snapshot(handle);
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK(state["nodes"][i]["range_requested_min_mm"] == before["nodes"][i]["range_requested_min_mm"]);
        CHECK(state["nodes"][i]["range_requested_max_mm"] == before["nodes"][i]["range_requested_max_mm"]);
    }
    unsigned writes = 0;
    for (const auto& frame : audit_records(state)) {
        const auto hex = frame["hex"].get<std::string>();
        if (hex.rfind("19 ", 0) == 0) ++writes;
        CHECK(hex.rfind("88 ", 0) != 0 && hex.rfind("8C 01", 0) != 0);
    }
    CHECK(writes == 3);
    (void)km3_ts5009_bench_destroy(handle);

    handle = create(false, ranged);
    apply(handle, 1);
    const auto singleton_before = Snapshot(handle);
    CHECK(km3_ts5009_bench_action(handle, 1, KM3_TS5009_SET_MECHANICAL_ZERO, 0, 0, 1) == 0);
    state = Snapshot(handle);
    CHECK(state["nodes"][0]["range_requested_min_mm"] == singleton_before["nodes"][0]["range_requested_min_mm"]);
    CHECK(state["nodes"][0]["range_requested_max_mm"] == singleton_before["nodes"][0]["range_requested_max_mm"]);
    writes = 0;
    for (const auto& frame : audit_records(state)) {
        const auto hex = frame["hex"].get<std::string>();
        if (hex.rfind("19 ", 0) == 0) ++writes;
        CHECK(hex.rfind("88 ", 0) != 0 && hex.rfind("8C 01", 0) != 0);
    }
    CHECK(writes == 1);
    (void)km3_ts5009_bench_destroy(handle);

    handle = create(false, mixed_config);
    for (auto id : {1u, 3u, 32u})
        apply(handle, id);
    km3_ts5009_bench_test_peer_fault(3, 11);
    CHECK(zero() == 0);
    state = Snapshot(handle);
    receipt = state["last_action"];
    CHECK(receipt["error"] == 0 && receipt["members"].size() == 3);
    for (unsigned index = 0; index < 3; ++index) {
        const auto& member = receipt["members"][index];
        CHECK(member["write_attempted"] == true && member["sent"] == true);
        CHECK(member["reply_confirmed"] == true && member["pending_repower"] == true);
        CHECK(member["reply_layout"] == (index == 1 ? "field_variant" : "v2_35"));
        CHECK(member["encoder_offset"] == (index == 1 ? Json(nullptr) : Json(0x1234)));
    }
    CHECK(audit_records(state).size() == 27);
    CHECK(state["control_quarantined"] == false);
    km3_ts5009_bench_test_peer_fault(3, 0);
    (void)km3_ts5009_bench_destroy(handle);

    handle = create(false);
    for (auto id : {1u, 3u, 32u})
        apply(handle, id);
    km3_ts5009_bench_test_peer_fault(3, 11);  // Ambiguous reply layout, never accept as ACK.
    CHECK(zero() != 0);
    state = Snapshot(handle);
    receipt = state["last_action"];
    CHECK(receipt["phase"] == "write" && receipt["failed_node"] == 3);
    CHECK(state["control_quarantined"] == true);
    CHECK(audit_records(state).size() == 26);
    expect_safety_prefix(audit_records(state), {1, 1, 3, 3, 32, 32});
    CHECK(receipt["members"][0]["pending_repower"] == true);
    CHECK(receipt["members"][1]["write_attempted"] == true);
    CHECK(receipt["members"][1]["sent"] == true);
    CHECK(receipt["members"][1]["reply_confirmed"] == false);
    CHECK(receipt["members"][1]["encoder_offset"].is_null());
    CHECK(receipt["members"][1]["reply_layout"].is_null());
    CHECK(receipt["members"][1]["error"] == receipt["error"]);
    CHECK(receipt["members"][2]["write_attempted"] == false);
    CHECK(state["nodes"][1]["mechanical_zero_attempted"] == true);
    CHECK(state["nodes"][3]["mechanical_zero_attempted"] == false);
    km3_ts5009_bench_test_peer_fault(3, 0);
    CHECK(zero() == 2005);
    CHECK(audit_records(Snapshot(handle)).empty());
    CHECK(km3_ts5009_bench_close(handle) != 0);
    for (const auto& frame : audit_records(Snapshot(handle)))
        CHECK(frame["hex"] == "81 00 00 00 00 00 00 00");
    (void)km3_ts5009_bench_destroy(handle);

    handle = create(true);
    CHECK(zero() == 2005);
    CHECK(audit_records(Snapshot(handle)).empty());
    CHECK(km3_ts5009_bench_destroy(handle) == 0);
    km3_ts5009_bench_test_clock(0);
}

void BrakeToggleAction() {
    static_assert(KM3_TS5009_BRAKE_TOGGLE == 10);
    const auto toggle = [](void* handle, int64_t delta = 0, unsigned speed = 0,
                           unsigned confirmation = 1) {
        return km3_ts5009_bench_action(handle, 1, 10, delta, speed, confirmation);
    };
    auto* readonly = Create();
    CHECK(km3_ts5009_bench_refresh(readonly, 1, 0) == 0);
    CHECK(toggle(readonly) != 0);
    CHECK(Snapshot(readonly)["tx_audit"]["records"].empty());
    CHECK(km3_ts5009_bench_destroy(readonly) == 0);

    auto* handle = Create(false);
    CHECK(km3_ts5009_bench_refresh(handle, 1, 0) == 0);
    unsigned last_seq = 0;
    for (const auto* expected : {"刹住", "释放"}) {
        CHECK(toggle(handle) == 0);
        const auto s = Snapshot(handle);
        const auto& receipt = s["last_action"];
        CHECK(receipt["action_seq"].get<unsigned>() == ++last_seq);
        CHECK(receipt["action"] == 10 && receipt["node_id"] == 1);
        CHECK(receipt["error"] == 0 && receipt["observation_confirmed"] == true);
        CHECK(receipt["brake"] == expected && s["nodes"][0]["brake"] == expected);
        const auto& frames = s["tx_audit"]["records"];
        CHECK(frames.size() == 6);
        CHECK(frames[2]["hex"] == "8C 10 00 00 00 00 00 00");
        CHECK(frames[4]["hex"] ==
              (last_seq == 1 ? "8C 00 00 00 00 00 00 00" : "8C 01 00 00 00 00 00 00"));
        CHECK(frames[5]["hex"] == "8C 10 00 00 00 00 00 00");
    }
    CHECK(toggle(handle, 1) != 0);
    CHECK(toggle(handle, 0, 1) != 0);
    CHECK(toggle(handle, 0, 0, 0) != 0);
    const auto invalid = Snapshot(handle);
    CHECK(invalid["tx_audit"]["records"].empty());
    CHECK(invalid["last_action"]["action"] == 10);
    CHECK(invalid["last_action"]["observation_confirmed"] == false);
    CHECK(invalid["last_action"]["brake"].is_null());

    km3_ts5009_bench_test_peer_fault(1, 2);  // Lost write ACK.
    CHECK(toggle(handle) != 0);
    const auto lost = Snapshot(handle);
    CHECK(lost["last_action"]["action"] == 10 && lost["last_action"]["error"] != 0);
    CHECK(lost["last_action"]["observation_confirmed"] == false);
    CHECK(lost["last_action"]["brake"].is_null());
    CHECK(lost["nodes"][0]["brake"] == "未知" && lost["nodes"][0]["brake_tainted"] == true);
    CHECK(lost["tx_audit"]["records"].size() == 5);
    CHECK(lost["tx_audit"]["records"][4]["hex"] == "8C 00 00 00 00 00 00 00");
    CHECK(toggle(handle) != 0);
    CHECK(Snapshot(handle)["tx_audit"]["records"].empty());
    CHECK(km3_ts5009_bench_destroy(handle) != 0);
    km3_ts5009_bench_test_peer_fault(1, 0);
}

std::string RangeError() {
    size_t bytes = 0;
    CHECK(km3_ts5009_bench_last_error(nullptr, 0, &bytes) == KM3_TS5009_BUFFER);
    std::vector<char> buffer(bytes);
    CHECK(km3_ts5009_bench_last_error(buffer.data(), bytes, &bytes) == 0);
    return buffer.data();
}

void RangeExtension() {
    CHECK(km3_ts5009_bench_range_abi_version() == 1);
    const auto rom_writes = km3_ts5009_bench_test_sent(0x19);
    km3_ts5009_bench_test_clock(1000000);
    void* handle = nullptr;
    const char* configured = R"({"nodes":[
        {"node_id":1,"bench_min_mm":8.50002,"bench_max_mm":9.00003,"soft_max_raw":102000},
        {"node_id":3,"direction":-1,"bench_min_mm":-9.5,"bench_max_mm":-8.5}]})";
    CHECK(km3_ts5009_bench_create(configured, 1, 0, &handle) == 0);
    auto view = Snapshot(handle);
    CHECK(view["tx_count"] == 0);
    CHECK(view["nodes"][0]["physical_position_mm"].is_null());
    CHECK(view["nodes"][0]["range_requested_min_mm"] == 8.50002);
    CHECK(view["nodes"][0]["range_requested_max_mm"] == 9.00003);
    CHECK(view["nodes"][0]["range_min_mm"] > 8.50002);
    CHECK(view["nodes"][0]["range_max_mm"] < 9.00003);
    CHECK(view["nodes"][0]["soft_max_raw"] == 102000);
    CHECK(view["nodes"][1]["range_min_mm"] >= -9.5 && view["nodes"][1]["range_max_mm"] <= -8.5);
    CHECK(km3_ts5009_bench_move_linear(handle, 1, 1, 9.1, 0.4) == 2005);
    CHECK(RangeError().find("物理位置范围") != std::string::npos);
    CHECK(RangeError().find("设定 8.50002～9.00003 mm") != std::string::npos);
    CHECK(RangeError().find("当前位置未观测") != std::string::npos);
    CHECK(Snapshot(handle)["tx_count"] == 0);
    CHECK(km3_ts5009_bench_refresh(handle, 1, 0) == 0);
    CHECK(km3_ts5009_bench_move_linear(handle, 1, 1, 9.1, 0.4) == 2005);
    CHECK(RangeError().find("当前位置 8.72222222222 mm") != std::string::npos);
    km3_ts5009_bench_test_clock(3000000);
    CHECK(km3_ts5009_bench_move_linear(handle, 1, 1, 9.1, 0.4) == 2005);
    CHECK(RangeError().find("最后观测位置（非当前确认） 8.72222222222 mm") != std::string::npos);
    // No IO occurred during the diagnostic query; restore the fixture clock
    // beyond the initial four 100-us replies for the existing range-edit cases.
    km3_ts5009_bench_test_clock(1001000);
    view = Snapshot(handle);
    const auto before_edit = view["tx_count"];
    CHECK(km3_ts5009_bench_set_range_mm(handle, 1, 8.4, 9.1) == 2005);
    CHECK(Snapshot(handle)["tx_count"] == before_edit);
    for (const auto id : {1u, 3u, 3u}) CHECK(km3_ts5009_bench_refresh(handle, id, 0) == 0);
    const auto grouped = Snapshot(handle);
    CHECK(km3_ts5009_bench_set_range_mm(handle, 5, 8.4, 9.1) == 4002);
    CHECK(Snapshot(handle)["nodes"] == grouped["nodes"]);  // Positive valid; negative outside.
    int foreign = 0;
    std::thread other([&] { foreign = km3_ts5009_bench_set_range_mm(handle, 1, 8.4, 9.1); });
    other.join();
    CHECK(foreign != 0);
    CHECK(km3_ts5009_bench_set_range_mm(handle, 1, 8.4, 9.1) == 0);
    CHECK(km3_ts5009_bench_set_range_mm(handle, 4, -9.6, -8.2) == 0);
    view = Snapshot(handle);
    CHECK(view["tx_count"] == grouped["tx_count"]);
    CHECK(view["tx_audit"]["records"].empty());
    CHECK(view["nodes"][0]["range_requested_max_mm"] == 9.1);
    CHECK(view["nodes"][1]["range_requested_min_mm"] == -9.6);
    const auto range_max = view["nodes"][0]["range_max_mm"];
    const auto physical = view["nodes"][0]["physical_position_mm"];
    CHECK(km3_ts5009_bench_action(handle, 1, KM3_TS5009_SET_SESSION_ZERO, 0, 0, 0) == 0);
    view = Snapshot(handle);
    CHECK(view["nodes"][0]["output_position_mm"] == 0);
    CHECK(view["nodes"][0]["physical_position_mm"] == physical);
    CHECK(view["nodes"][0]["range_max_mm"] == range_max);
    const auto before_outside = view["tx_count"];
    CHECK(km3_ts5009_bench_action(handle, 1, KM3_TS5009_JOG, 2001, 100, 0) == 2005);
    CHECK(km3_ts5009_bench_move_output(handle, 1, 1, 2001.0 / 3600, 1) == 2005);
    const double boundary = static_cast<double>(2000.L * 113.04 / 1296000);
    CHECK(km3_ts5009_bench_validate_linear_motion(handle, 1, 1, boundary, 0.4) == 0);
    CHECK(km3_ts5009_bench_move_linear(handle, 1, 1, std::nextafter(boundary, 1.0), 0.4) == 2005);
    CHECK(RangeError().find("物理位置范围") != std::string::npos);
    CHECK(km3_ts5009_bench_move_linear(handle, 1, 0, 1.58, 0.4) == 2005);
    CHECK(Snapshot(handle)["tx_count"] == before_outside);

    CHECK(km3_ts5009_bench_move_linear(handle, 1, 0, 0.1, 0.4) == 0);
    const auto before_busy = Snapshot(handle)["tx_count"];
    CHECK(km3_ts5009_bench_set_range_mm(handle, 4, -9.7, -8.1) == 2002);
    CHECK(RangeError().find("STOP") != std::string::npos);
    CHECK(Snapshot(handle)["tx_count"] == before_busy);
    CHECK(km3_ts5009_bench_stop_linear(handle, 1) == 0);
    CHECK(km3_ts5009_bench_set_range_mm(handle, 1, 8.4, 9.1) == 2002);
    for (unsigned i = 0; i < 2; ++i) CHECK(km3_ts5009_bench_refresh(handle, 1, 0) == 0);
    view = Snapshot(handle);
    CHECK(view["nodes"][0]["automatic_brake_confirmed"] == true);
    CHECK(km3_ts5009_bench_set_range_mm(handle, 1, 8.4, 9.2) == 0);
    CHECK(Snapshot(handle)["tx_count"] == view["tx_count"]);
    (void)km3_ts5009_bench_destroy(handle);

    auto* readonly = Create(true);
    CHECK(km3_ts5009_bench_set_range_mm(readonly, 1, 8.4, 9.1) != 0);
    CHECK(Snapshot(readonly)["tx_count"] == 0);
    CHECK(km3_ts5009_bench_destroy(readonly) == 0);
    auto* quarantined = Create(false);
    km3_ts5009_bench_test_peer_fault(1, 1);
    CHECK(km3_ts5009_bench_refresh(quarantined, 1, 0) != 0);
    const auto blocked = Snapshot(quarantined)["tx_count"];
    CHECK(km3_ts5009_bench_set_range_mm(quarantined, 1, 8.4, 9.1) != 0);
    CHECK(Snapshot(quarantined)["tx_count"] == blocked);
    km3_ts5009_bench_test_peer_fault(1, 0);
    (void)km3_ts5009_bench_destroy(quarantined);

    for (const auto* bad : {R"({"nodes":[{"node_id":1,"bench_min_mm":0}]})",
                            R"({"nodes":[{"node_id":1,"bench_min_mm":1,"bench_max_mm":1}]})",
                            R"({"nodes":[{"node_id":1,"bench_min_mm":1,"bench_max_mm":1e100}]})",
                            R"({"nodes":[{"node_id":1,"bench_min_mm":0,"bench_max_mm":null}]})"}) {
        handle = nullptr;
        CHECK(km3_ts5009_bench_create(bad, 1, 0, &handle) != 0);
        CHECK(handle == nullptr);
    }
    CHECK(km3_ts5009_bench_test_sent(0x19) == rom_writes);
    km3_ts5009_bench_test_clock(0);
}

void ManagedTravelWithoutJogBudget() {
    void* handle = nullptr;
    const char* config = R"({"nodes":[{"node_id":1,"bench_min_mm":-100,"bench_max_mm":100,
                                          "cumulative_max_raw":18000}]})";
    km3_ts5009_bench_test_clock(1000000);
    CHECK(km3_ts5009_bench_create(config, 1, 0, &handle) == 0);
    CHECK(Snapshot(handle)["nodes"][0]["range_controls_travel"] == true);
    CHECK(km3_ts5009_bench_refresh(handle, 1, 0) == 0);
    CHECK(km3_ts5009_bench_action(handle, 1, KM3_TS5009_BRAKE_APPLY, 0, 0, 1) == 0);
    const auto before = Snapshot(handle)["tx_count"];
    CHECK(km3_ts5009_bench_move_linear(handle, 1, 1, std::nextafter(100.0, 200.0), 10) == 2005);
    CHECK(RangeError().find("物理位置范围") != std::string::npos);
    CHECK(km3_ts5009_bench_move_linear(handle, 1, 0, 100, 10) == 2005);
    CHECK(Snapshot(handle)["tx_count"] == before);

    const auto settle = [&] {
        CHECK(km3_ts5009_bench_refresh(handle, 1, 0) == 0);
        CHECK(km3_ts5009_bench_refresh(handle, 1, 0) == 0);
        CHECK(Snapshot(handle)["nodes"][0]["automatic_brake_confirmed"] == true);
    };
    const auto move = [&](unsigned absolute, double position) {
        const auto a4 = km3_ts5009_bench_test_sent(0xA4);
        CHECK(km3_ts5009_bench_validate_linear_motion(handle, 1, absolute, position, 10) == 0);
        CHECK(km3_ts5009_bench_move_linear(handle, 1, absolute, position, 10) == 0);
        CHECK(km3_ts5009_bench_test_sent(0xA4) == a4 + 1);  // One target, no split.
        settle();
    };
    move(1, 100);
    auto state = Snapshot(handle);
    CHECK(state["nodes"][0]["motion_target_raw"] == 1146496);  // 100 mm encodes inward.
    CHECK(state["nodes"][0]["physical_position_mm"] <= 100.0);
    CHECK(state["last_action"]["quantized_position_mm"] ==
          state["nodes"][0]["physical_position_mm"]);
    const auto lower = static_cast<double>(-100.0L - 1146496.0L * 113.04 / 1296000);
    move(0, lower);
    CHECK(Snapshot(handle)["nodes"][0]["motion_target_raw"] == -1146496);
    move(1, 100);
    move(0, -160);
    // The three large moves already exceed 4,608,000 raw combined. The
    // legacy budget stays at zero and the next range-governed move is allowed.
    state = Snapshot(handle);
    CHECK(state["nodes"][0]["cumulative_raw"] == 0);
    CHECK(state["nodes"][0]["session_cumulative_raw"] == 0);
    CHECK(km3_ts5009_bench_action(handle, 1, KM3_TS5009_JOG, 18001, 3600, 0) != 0);
    CHECK(km3_ts5009_bench_move_output(handle, 1, 0, 6, 1) != 0);
    CHECK(km3_ts5009_bench_action(handle, 1, KM3_TS5009_RETURN_ORIGIN, 0, 3600, 0) != 0);
    move(0, 12);
    CHECK(Snapshot(handle)["nodes"][0]["session_cumulative_raw"] == 0);
    (void)km3_ts5009_bench_destroy(handle);

    handle = Create(false);
    CHECK(Snapshot(handle)["nodes"][0]["range_controls_travel"] == false);
    CHECK(km3_ts5009_bench_refresh(handle, 1, 0) == 0);
    CHECK(km3_ts5009_bench_move_linear(handle, 1, 0, 1.58, 10) == 2005);
    const auto a4 = km3_ts5009_bench_test_sent(0xA4);
    CHECK(km3_ts5009_bench_move_linear(handle, 1, 1, 100, 10) == 2005);
    CHECK(km3_ts5009_bench_test_sent(0xA4) == a4);
    (void)km3_ts5009_bench_destroy(handle);
    km3_ts5009_bench_test_clock(0);
}

void ManagedPeerSamples() {
    CHECK(km3_ts5009_bench_peer_sample_abi_version() == 1);
    km3_ts5009_bench_test_clock(1000000);
    void* handle = nullptr;
    CHECK(km3_ts5009_bench_create(R"({"nodes":[{"node_id":1},{"node_id":3},{"node_id":4}]})", 1, 0,
                                  &handle) == 0);
    for (unsigned id : {1u, 3u, 4u}) CHECK(km3_ts5009_bench_refresh(handle, id, 0) == 0);
    CHECK(km3_ts5009_bench_move_linear(handle, 1, 0, 1, 1) == 0);
    // 21dps prevents false stable arrival, below requested speed and protection
    // thresholds. Inject after admission so preflight remains meaningful.
    km3_ts5009_bench_test_peer_fault(1, 15);
    std::uint64_t clock_us = 1100000;
    for (unsigned cycle = 0; cycle < 160; ++cycle) {
        clock_us += 20000;
        km3_ts5009_bench_test_clock(clock_us);
        CHECK(km3_ts5009_bench_refresh(handle, 1, 0) == 0);
        const unsigned id = cycle % 2 ? 4 : 3;
        const unsigned field = (cycle / 2) % 4;
        const auto before = Snapshot(handle)["tx_count"].get<unsigned>();
        CHECK(km3_ts5009_bench_refresh_peer_sample(handle, id, field) == 0);
        const auto state = Snapshot(handle);
        CHECK(state["tx_count"] == before + 1);
        CHECK(state["tx_audit"]["records"].size() == 1);
        CHECK(state["tx_audit"]["records"][0]["id"] == 0x140 + id);
        const std::string command = state["tx_audit"]["records"][0]["hex"];
        CHECK(command.rfind(field == 0   ? "9A "
                            : field == 1 ? "9C "
                            : field == 2 ? "8C 10 "
                                         : "92 ",
                            0) == 0);
        CHECK(km3_ts5009_bench_refresh_peer_sample(handle, id, field) != 0);
        CHECK(Snapshot(handle)["tx_count"] == before + 1);
    }
    auto state = Snapshot(handle);
    for (const auto& row : state["nodes"])
        for (const auto* field : {"0x9A", "0x9C", "0x8C", "0x92"}) {
            const auto sample = row["samples"][field];
            CHECK(sample["valid"] == true);
            CHECK(sample["received_mono_us"].get<std::uint64_t>() > 1000000);
            CHECK(clock_us + 1000 - sample["received_mono_us"].get<std::uint64_t>() < 1000000);
        }
    CHECK(state["nodes"][0]["motion_active"] == true);
    CHECK(km3_ts5009_bench_refresh(handle, 1, 0) == 0);
    km3_ts5009_bench_test_peer_fault(3, 1);
    CHECK(km3_ts5009_bench_refresh_peer_sample(handle, 3, 0) == 2004);
    state = Snapshot(handle);
    CHECK(state["peer_control_locked"] == true);
    CHECK(state["nodes"][1]["isolated"] == true);
    CHECK(state["nodes"][0]["isolated"] == false);
    CHECK(state["control_quarantined"] == false);
    const auto locked_tx = state["tx_count"];
    CHECK(km3_ts5009_bench_move_linear(handle, 4, 0, 1, 1) != 0);
    CHECK(Snapshot(handle)["tx_count"] == locked_tx);
    CHECK(km3_ts5009_bench_refresh(handle, 1, 0) == 0);
    CHECK(km3_ts5009_bench_refresh_peer_sample(handle, 4, 0) == 0);
    CHECK(km3_ts5009_bench_stop_linear(handle, 1) == 0);
    km3_ts5009_bench_test_peer_fault(1, 0);
    CHECK(km3_ts5009_bench_refresh(handle, 1, 0) == 0);
    CHECK(km3_ts5009_bench_refresh(handle, 1, 0) == 0);
    CHECK(Snapshot(handle)["nodes"][0]["automatic_brake_confirmed"] == true);
    // The admission lock remains after settling, when ordinary motion-busy
    // rejection can no longer explain the zero-write result.
    const auto settled_tx = Snapshot(handle)["tx_count"];
    CHECK(km3_ts5009_bench_move_linear(handle, 4, 0, 1, 1) != 0);
    CHECK(Snapshot(handle)["tx_count"] == settled_tx);
    CHECK(km3_ts5009_bench_action(handle, 4, KM3_TS5009_BRAKE_RELEASE, 0, 0, 1) != 0);
    CHECK(Snapshot(handle)["tx_count"] == settled_tx);
    CHECK(km3_ts5009_bench_refresh(handle, 4, 1) == 0);
    km3_ts5009_bench_test_peer_fault(3, 0);
    (void)km3_ts5009_bench_destroy(handle);
    km3_ts5009_bench_test_clock(0);
}

void CompactPeerSampleLog() {
    char path[] = "/tmp/km3-ts5009-peer-log-XXXXXX";
    CHECK(mkdtemp(path) != nullptr);
    const auto log_path = std::filesystem::path(path) / "bench.jsonl";
    Json config = {{"nodes", Json::array({{{"node_id", 1}}, {{"node_id", 3}}, {{"node_id", 4}}})},
                   {"log_dir", path}};
    void* handle = nullptr;
    km3_ts5009_bench_test_clock(1000000);
    CHECK(km3_ts5009_bench_create(config.dump().c_str(), 1, 0, &handle) == 0);
    std::size_t max_peer_bytes = 0;
    const auto check_log = [&](unsigned node, unsigned field, int error) {
        // Logging flushes each event. Cache-only Snapshot must not create a
        // second transaction or change the last event's admission evidence.
        const auto expected = Snapshot(handle);
        std::ifstream stream(log_path);
        CHECK(stream.good());
        Json last;
        std::string line;
        while (std::getline(stream, line)) {
            const auto event = Json::parse(line);
            if (event.value("event", "") == "peer_sample") {
                last = event;
                max_peer_bytes = std::max(max_peer_bytes, line.size());
            }
        }
        CHECK(!last.is_null());
        CHECK(last["node_id"] == node);
        CHECK(last["field"] == field);
        CHECK(last["error"] == error);
        CHECK(!last.contains("snapshot"));
        CHECK(!last.contains("nodes"));
        CHECK(last.dump().size() < 6000);  // Bounded one-call audit + one sample.
        CHECK(last["tx_audit"] == expected["tx_audit"]);
        CHECK(last["peer_timeout_node_mask"] == expected["peer_timeout_node_mask"]);
        CHECK(last["peer_control_locked"] == expected["peer_control_locked"]);
        CHECK(last["control_quarantined"] == expected["control_quarantined"]);
        const std::array<const char*, 4> fields{"0x9A", "0x9C", "0x8C", "0x92"};
        const Json* row = nullptr;
        for (const auto& candidate : expected["nodes"])
            if (candidate["node_id"] == node)
                row = &candidate;
        CHECK(row != nullptr);
        const auto& sample = (*row)["samples"][fields[field]];
        if (sample["received_mono_us"] == 0) {
            CHECK(last["sample"].is_null());
        } else {
            // Exact raw equality includes validity, receive time, wire ID,
            // flags and bytes. Retained invalid raw must keep its old clock.
            CHECK(last["sample"] == sample);
        }
    };
    const auto unobserved = km3_ts5009_bench_refresh_peer_sample(handle, 4, 3);
    CHECK(unobserved != 0);
    check_log(4, 3, unobserved);
    CHECK(Snapshot(handle)["tx_audit"]["records"].empty());
    for (unsigned id : {1u, 3u, 4u}) CHECK(km3_ts5009_bench_refresh(handle, id, 0) == 0);
    CHECK(km3_ts5009_bench_move_linear(handle, 1, 0, 1, 1) == 0);
    km3_ts5009_bench_test_peer_fault(1, 15);  // Remain moving while all fields log.
    for (unsigned field = 0; field < 4; ++field) {
        CHECK(km3_ts5009_bench_refresh(handle, 1, 0) == 0);
        CHECK(km3_ts5009_bench_refresh_peer_sample(handle, 3, field) == 0);
        check_log(3, field, 0);
        CHECK(Snapshot(handle)["tx_audit"]["records"].size() == 1);
    }
    const auto last_good = Snapshot(handle)["nodes"][1]["samples"]["0x9A"];
    CHECK(km3_ts5009_bench_refresh(handle, 1, 0) == 0);
    km3_ts5009_bench_test_peer_fault(3, 1);
    CHECK(km3_ts5009_bench_refresh_peer_sample(handle, 3, 0) == 2004);
    check_log(3, 0, 2004);
    const auto retained = Snapshot(handle)["nodes"][1]["samples"]["0x9A"];
    CHECK(retained["valid"] == false);
    CHECK(retained["received_mono_us"] == last_good["received_mono_us"]);
    CHECK(retained["hex"] == last_good["hex"]);
    CHECK(Snapshot(handle)["tx_audit"]["records"].size() == 1);
    km3_ts5009_bench_test_peer_fault(1, 0);
    km3_ts5009_bench_test_peer_fault(3, 0);
    (void)km3_ts5009_bench_destroy(handle);
    km3_ts5009_bench_test_clock(0);
    CHECK(std::filesystem::remove_all(path) >= 2);
    std::cout << "TS5009 compact peer maximum bytes=" << max_peer_bytes << "\n";
}

void ManualStopThreeAxisApplyAlignment() {
    char directory[] = "/tmp/km3-ts5009-stop-abi-XXXXXX";
    CHECK(mkdtemp(directory) != nullptr);
    const Json config = {
        {"nodes", Json::array({{{"node_id", 1}}, {{"node_id", 3}}, {{"node_id", 4}}})},
        {"log_dir", directory}};
    km3_ts5009_bench_test_clock(1000000);
    void* handle = nullptr;
    CHECK(km3_ts5009_bench_create(config.dump().c_str(), 1, 0, &handle) == 0);
    for (unsigned id : {1u, 3u, 4u}) CHECK(km3_ts5009_bench_refresh(handle, id, 0) == 0);
    CHECK(km3_ts5009_bench_move_linear_group(handle, 0xD, 0, 1, 1) == 0);
    // Model the actual mismatch after admission: ID3 settles one sweep before
    // ID1/4. Fault15 is only21dps feedback; the STOP transport remains healthy.
    km3_ts5009_bench_test_peer_fault(1, 15);
    km3_ts5009_bench_test_peer_fault(4, 15);
    const auto stops_before = km3_ts5009_bench_test_sent(0x81);
    const auto targets_before = km3_ts5009_bench_test_sent(0xA4);
    CHECK(km3_ts5009_bench_stop_linear_group(handle, 0xD) == 0);
    auto snapshot = Snapshot(handle);
    CHECK(snapshot["last_action"]["action"] == "linear_group_stop");
    CHECK(snapshot["tx_audit"]["records"].size() == 3);
    const std::array<unsigned, 3> nodes{1, 3, 4};
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const auto frame = snapshot["tx_audit"]["records"][i];
        CHECK(frame["id"] == 0x140 + nodes[i]);
        CHECK(frame["hex"] == "81 00 00 00 00 00 00 00");
    }
    CHECK(km3_ts5009_bench_test_sent(0x81) == stops_before + 3);
    const auto assert_no_apply = [&] {
        const auto state = Snapshot(handle);
        for (const auto& frame : state["tx_audit"]["records"])
            CHECK(frame["hex"] != "8C 00 00 00 00 00 00 00");
        for (const auto& row : state["nodes"]) CHECK(row["automatic_brake_confirmed"] == false);
    };
    for (unsigned id : nodes) {
        CHECK(km3_ts5009_bench_refresh(handle, id, 0) == 0);
        assert_no_apply();
    }
    km3_ts5009_bench_test_peer_fault(1, 0);
    km3_ts5009_bench_test_peer_fault(4, 0);
    for (unsigned id : nodes) {
        CHECK(km3_ts5009_bench_refresh(handle, id, 0) == 0);
        assert_no_apply();
    }
    snapshot = Snapshot(handle);
    CHECK(snapshot["nodes"][1]["node_id"] == 3);
    CHECK(snapshot["nodes"][1]["automatic_brake_pending"] == true);
    CHECK(snapshot["nodes"][1]["brake"] == "释放");
    for (unsigned id : {1u, 3u}) {
        CHECK(km3_ts5009_bench_refresh(handle, id, 0) == 0);
        assert_no_apply();
    }
    const auto before_apply = Snapshot(handle);
    CHECK(km3_ts5009_bench_refresh(handle, 4, 0) == 0);
    snapshot = Snapshot(handle);
    const auto records = snapshot["tx_audit"]["records"];
    CHECK(records.size() == 10);  // Four Safety reads, then three Apply/readback pairs.
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const auto apply = records[4 + 2 * i];
        const auto readback = records[5 + 2 * i];
        CHECK(apply["id"] == 0x140 + nodes[i]);
        CHECK(apply["hex"] == "8C 00 00 00 00 00 00 00");
        CHECK(readback["id"] == 0x140 + nodes[i]);
        CHECK(readback["hex"] == "8C 10 00 00 00 00 00 00");
        CHECK(readback["receive_sequence"].get<unsigned>() >
              apply["receive_sequence"].get<unsigned>());
        const auto row = snapshot["nodes"][i];
        CHECK(row["node_id"] == nodes[i]);
        CHECK(row["motion_active"] == false);
        CHECK(row["automatic_brake_pending"] == false);
        CHECK(row["automatic_brake_confirmed"] == true);
        CHECK(row["brake"] == "刹住");
        CHECK(row["samples"]["0x8C"]["valid"] == true);
        // Both sample clocks use injected BenchMicros. TraceCan mono_us is
        // a separate real-clock audit domain; ordering there is proven above
        // by receive_sequence rather than comparing those two clock epochs.
        CHECK(row["samples"]["0x8C"]["received_mono_us"].get<std::uint64_t>() >
              before_apply["nodes"][i]["samples"]["0x8C"]["received_mono_us"].get<std::uint64_t>());
        CHECK(row["samples"]["0x8C"]["hex"] == "8C 00 00 00 00 00 00 00");
    }
    CHECK(snapshot["managed_group_mask"] == 0);
    CHECK(km3_ts5009_bench_test_sent(0x81) == stops_before + 3);
    std::ifstream log(std::filesystem::path(directory) / "bench.jsonl");
    CHECK(log.good());
    Json last_refresh;
    std::string line;
    while (std::getline(log, line)) {
        const auto event = Json::parse(line);
        if (event.value("event", "") == "refresh")
            last_refresh = event;
    }
    CHECK(last_refresh["node_id"] == 4);
    CHECK(last_refresh["error"] == 0);
    CHECK(last_refresh["snapshot"]["tx_audit"]["records"] == records);
    CHECK(km3_ts5009_bench_test_sent(0xA4) == targets_before);
    log.close();
    (void)km3_ts5009_bench_destroy(handle);  // Existing close gates cover return-to-origin failure.
    km3_ts5009_bench_test_clock(0);
    CHECK(std::filesystem::remove_all(directory) >= 2);
}

int main() {
    ManualStopThreeAxisApplyAlignment();
    CompactPeerSampleLog();
    ManagedPeerSamples();
    OutputMotionExtension();
    GroupMotionExtension();
    MultiNodeMotionAndBrakeExtensions();
    LinearMotionExtension();
    MaintenanceExtension();
    GroupMechanicalZeroExtension();
    BrakeToggleAction();
    RangeExtension();
    ManagedTravelWithoutJogBudget();
    CHECK(km3_ts5009_bench_abi_version() == 1);
    for (
        const auto& text :
        {"null",
         "[]",
         "{}",
         "{",
         "{\"nodes\":[{\"node_id\":true}]}",
         "{\"nodes\":[{\"node_id\":1,\"direction\":0}]}",
         "{\"nodes\":[{\"node_id\":1,\"response_policy\":\"verified_same_id\"}]}",
         "{\"nodes\":[{\"node_id\":1,\"jog_speed_dps\":65536}]}",
         "{\"nodes\":[{\"node_id\":1}],\"bitrate\":115200}",
         "{\"nodes\":[{\"node_id\":1}],\"unknown\":1}",
         R"({"nodes":[{"node_id":1,"motor_state_profile":"auto"}]})",
         R"({"nodes":[{"node_id":1,"motor_state_profile":"firmware_20_30"}]})",
         R"({"nodes":[{"node_id":1,"motor_state_profile":"firmware_20_30","state_profile_evidence":"  "}]})",
         R"({"nodes":[{"node_id":1,"allow_identical_read_responses":true}]})",
         R"({"nodes":[{"node_id":1,"rx_origin_evidence":"mock-only"}]})",
         R"({"nodes":[{"node_id":1,"allow_identical_read_responses":1}]})",
         R"({"nodes":[{"node_id":1,"allow_identical_read_responses":true,"rx_origin_evidence":"mock-only"}]})",
         R"({"nodes":[{"node_id":1,"field_verified":{"motor_state_profile":1}}]})",
         R"({"nodes":[{"node_id":1,"arrival_tolerance_raw":3601}]})",
         R"({"nodes":[{"node_id":1,"arrival_tolerance_raw":-1}]})",
         R"({"nodes":[{"node_id":1,"arrival_tolerance_raw":true}]})",
         R"({"nodes":[{"node_id":1,"brake_ack_contract_verified":true}]})",
         R"({"nodes":[{"node_id":1,"brake_ack_evidence":"mock-only"}]})",
         R"({"nodes":[{"node_id":1,"brake_ack_contract_verified":true,"brake_ack_evidence":"  "}]})",
         R"({"nodes":[{"node_id":1,"brake_ack_contract_verified":true,"brake_ack_evidence":"mock-only"}]})"}) {
        void* invalid = reinterpret_cast<void*>(1);
        CHECK(km3_ts5009_bench_create(text, 1, 1, &invalid) != 0);
        CHECK(invalid == nullptr);
    }
    for (const auto& entry : std::vector<std::pair<std::string, std::vector<Json>>>{
             {"stationary_speed_dps", {-1, 101, true, "20", 20.5, nullptr}},
             {"overspeed_instant_percent", {100, 401, true, "200", 200.5, nullptr}},
             {"overspeed_sustained_percent", {99, 201, true, "120", 120.5, nullptr}},
             {"overspeed_sustain_ms", {0, 5001, true, "200", 200.5, nullptr}}}) {
        for (const auto& value : entry.second) {
            auto config = Json::parse(Config());
            config["nodes"][0][entry.first] = value;
            void* handle = reinterpret_cast<void*>(1);
            CHECK(km3_ts5009_bench_create(config.dump().c_str(), 1, 1, &handle) != 0);
            CHECK(handle == nullptr);
        }
    }
    // Interaction is bounded at this ABI boundary; readonly retains 1..5000ms.
    for (bool readonly_mode : {false, true}) {
        for (unsigned timeout : {200u, 201u, 5000u}) {
            auto config = Json::parse(Config());
            config["nodes"][0]["reply_timeout_ms"] = timeout;
            void* handle = nullptr;
            const int created =
                km3_ts5009_bench_create(config.dump().c_str(), 1, readonly_mode, &handle);
            CHECK((created == 0) == (readonly_mode || timeout <= 200));
            if (handle)
                (void)km3_ts5009_bench_destroy(handle);
        }
    }
    void* profiles = nullptr;
    CHECK(
        km3_ts5009_bench_create(
            R"({"nodes":[{"node_id":1},{"node_id":3,"motor_state_profile":"firmware_20_30","state_profile_evidence":"mock-only profile fixture","response_policy":"verified_same_id","response_evidence":"mock only","allow_identical_read_responses":true,"rx_origin_evidence":"mock only no TX reception","field_verified":{"motor_state_profile":false,"allow_identical_read_responses":false}}]})",
            1, 1, &profiles) == 0);
    CHECK(km3_ts5009_bench_refresh(profiles, 1, 0) == 0);
    CHECK(km3_ts5009_bench_refresh(profiles, 3, 0) == 0);
    const auto profile_rows = Snapshot(profiles)["nodes"];
    CHECK(profile_rows[0]["motor_state_profile"] == "pdf_00_10");
    CHECK(profile_rows[0]["motor_state_hex"] == "0x00");
    CHECK(profile_rows[0]["allow_identical_read_responses"] == false);
    CHECK(profile_rows[0]["arrival_tolerance_raw"] == 100);
    CHECK(profile_rows[0]["configuration"]["arrival_tolerance_raw"] == 100);
    for (const auto& entry :
         std::vector<std::pair<std::string, unsigned>>{{"stationary_speed_dps", 20},
                                                       {"overspeed_instant_percent", 200},
                                                       {"overspeed_sustained_percent", 120},
                                                       {"overspeed_sustain_ms", 200}}) {
        CHECK(profile_rows[0][entry.first] == entry.second);
        CHECK(profile_rows[0]["configuration"][entry.first] == entry.second);
    }
    CHECK(profile_rows[0]["brake_ack_contract_verified"] == true);
    CHECK(profile_rows[0]["brake_ack_evidence"].get<std::string>().find("MockPeer only") !=
          std::string::npos);
    CHECK(profile_rows[1]["motor_state_profile"] == "firmware_20_30");
    CHECK(profile_rows[1]["motor_state_known"] == true);
    CHECK(profile_rows[1]["motor_enabled"] == true);
    CHECK(profile_rows[1]["motor_state_label"] == "开启");
    CHECK(profile_rows[1]["motor_state_hex"] == "0x30");
    CHECK(profile_rows[1]["samples"]["0x9A"]["hex"] == "9A 19 60 09 00 00 30 00");
    CHECK(profile_rows[1]["configuration"]["allow_identical_read_responses"] == true);
    CHECK(profile_rows[1]["rx_origin_policy"] == "MockPeer无发送回显（仅模拟）");
    CHECK(profile_rows[1]["field_verified"]["motor_state_profile"] == false);
    CHECK(km3_ts5009_bench_destroy(profiles) == 0);
    // Parse valid nondefaults and show effective configuration through the ABI.
    void* configured = nullptr;
    CHECK(
        km3_ts5009_bench_create(
            R"({"nodes":[{"node_id":1,"stationary_speed_dps":0,"overspeed_instant_percent":400,"overspeed_sustained_percent":400,"overspeed_sustain_ms":5000}]})",
            1, 1, &configured) == 0);
    const auto configured_row = Snapshot(configured)["nodes"][0];
    CHECK(configured_row["configuration"]["stationary_speed_dps"] == 0);
    CHECK(configured_row["configuration"]["overspeed_instant_percent"] == 400);
    CHECK(configured_row["configuration"]["overspeed_sustained_percent"] == 400);
    CHECK(configured_row["configuration"]["overspeed_sustain_ms"] == 5000);
    CHECK(km3_ts5009_bench_destroy(configured) == 0);
    auto* readonly = Create();
    // The Controller test supplies parameter-silent peers. This C ABI peer still
    // supports parameters: audit that startup/Full refresh never requests it on either node.
    for (int round = 0; round < 2; ++round) {
        for (unsigned node : {1u, 3u}) {
            CHECK(km3_ts5009_bench_refresh(readonly, node, 1) == 0);
            const auto state = Snapshot(readonly);
            const auto& row = state["nodes"][node == 1 ? 0 : 1];
            CHECK(row["isolated"] == false);
            for (const auto* parameter : {"0x30", "0x33", "0x37"}) {
                CHECK(row["samples"][parameter]["valid"] == false);
                CHECK(row["samples"][parameter]["received_mono_us"] == 0);
            }
            for (const auto* command : {"0x9A", "0x9C", "0x8C", "0x92", "0x90", "0x94"})
                CHECK(row["samples"][command]["valid"] == true);
            const auto& audit = state["tx_audit"]["records"];
            CHECK(audit.size() == 6);
            for (const auto& frame : audit) {
                CHECK(frame["id"] == 0x140u + node);
                for (const auto* parameter : {"30", "33", "37"})
                    CHECK(frame["hex"].get<std::string>().substr(0, 2) != parameter);
            }
        }
    }
    for (unsigned parameter : {0x30u, 0x33u, 0x37u})
        CHECK(km3_ts5009_bench_test_sent(parameter) == 0);
    const auto before = Snapshot(readonly);
    CHECK(before["nodes"][0]["multi_angle_raw"] == 100000);
    CHECK(before["nodes"][0]["motor_degrees"] == 1000.0);
    CHECK(before["nodes"][0]["request_id_hex"] == "0x141");
    CHECK(before["nodes"][0]["samples"].size() == 9);
    for (unsigned action = 1; action <= 8; ++action)
        CHECK(km3_ts5009_bench_action(readonly, 1, action, 1, 3600, 1) != 0);
    CHECK(km3_ts5009_bench_close(readonly) == 0);
    CHECK(Snapshot(readonly)["tx_count"] == before["tx_count"]);
    CHECK(km3_ts5009_bench_destroy(readonly) == 0);
    CHECK(km3_ts5009_bench_close(readonly) != 0);
    auto* control = Create(false);
    CHECK(km3_ts5009_bench_refresh(control, 1, 1) == 0);
    CHECK(km3_ts5009_bench_refresh(control, 3, 1) == 0);
    const auto baseline = Snapshot(control)["tx_count"];
    for (auto delta : {std::int64_t(18001), std::numeric_limits<std::int64_t>::min()})
        CHECK(km3_ts5009_bench_action(control, 1, KM3_TS5009_JOG, delta, 3600, 0) != 0);
    for (unsigned speed : {0u, 65536u, 72000u, 72001u})
        CHECK(km3_ts5009_bench_action(control, 1, KM3_TS5009_JOG, 3600, speed, 0) != 0);
    CHECK(Snapshot(control)["tx_count"] == baseline);
    CHECK(km3_ts5009_bench_action(control, 1, KM3_TS5009_RUN, 0, 0, 0) != 0);
    // Fault after the real Controller accepted A4: stop occurs before ABI return.
    auto stops = km3_ts5009_bench_test_sent(0x81);
    km3_ts5009_bench_test_failure(1);
    CHECK(km3_ts5009_bench_action(control, 1, KM3_TS5009_JOG, 3600, 3600, 0) == 1000);
    CHECK(km3_ts5009_bench_test_sent(0x81) > stops);
    auto fault = Snapshot(control);
    CHECK(fault["emergency_invoked"] == true);
    CHECK(fault["nodes"][0]["emergency_stop_sent"] == true);
    CHECK(km3_ts5009_bench_action(control, 1, KM3_TS5009_JOG, 1, 3600, 0) != 0);
    (void)km3_ts5009_bench_destroy(control);
    // Exit failures before any report allocation and between nodes still attempt
    // stop for BOTH configured nodes, including nodes without active motion.
    for (int phase : {2, 3, 4}) {
        auto* exiting = Create(false);
        CHECK(km3_ts5009_bench_refresh(exiting, 1, 1) == 0);
        CHECK(km3_ts5009_bench_refresh(exiting, 3, 1) == 0);
        stops = km3_ts5009_bench_test_sent(0x81);
        km3_ts5009_bench_test_failure(phase);
        CHECK(km3_ts5009_bench_close(exiting) == 1000);
        CHECK(km3_ts5009_bench_test_sent(0x81) >= stops + 2);
        CHECK(Snapshot(exiting)["emergency_invoked"] == true);
        (void)km3_ts5009_bench_destroy(exiting);
    }
    // Return-origin has no absolute-position bypass: node budget is exhausted
    // after the outbound jog, so the equally sized return must be rejected.
    void* budget = nullptr;
    CHECK(km3_ts5009_bench_create(R"({"nodes":[{"node_id":1,"cumulative_max_raw":18000}]})", 1, 0,
                                  &budget) == 0);
    CHECK(km3_ts5009_bench_refresh(budget, 1, 1) == 0);
    CHECK(km3_ts5009_bench_action(budget, 1, KM3_TS5009_JOG, 18000, 3600, 0) == 0);
    CHECK(km3_ts5009_bench_refresh(budget, 1, 0) == 0);
    auto motions = km3_ts5009_bench_test_sent(0xA4);
    CHECK(km3_ts5009_bench_action(budget, 1, KM3_TS5009_RETURN_ORIGIN, 0, 3600, 0) != 0);
    CHECK(km3_ts5009_bench_test_sent(0xA4) == motions);
    CHECK(km3_ts5009_bench_close(budget) != 0);
    CHECK(Snapshot(budget)["exit"]["nodes"][0]["position_restored"] == false);
    CHECK(km3_ts5009_bench_destroy(budget) != 0);
    // Real C++ MockPeer emits the write ACK and the independent 8C10 response.
    // Release -> jog -> stop -> two fresh stable polls -> brake restoration.
    auto* manual = Create(false);
    CHECK(km3_ts5009_bench_refresh(manual, 1, 1) == 0);
    CHECK(km3_ts5009_bench_refresh(manual, 3, 1) == 0);
    CHECK(km3_ts5009_bench_action(manual, 1, KM3_TS5009_BRAKE_APPLY, 0, 0, 1) == 0);
    CHECK(Snapshot(manual)["nodes"][0]["brake"] == "刹住");
    CHECK(km3_ts5009_bench_action(manual, 1, KM3_TS5009_BRAKE_RELEASE, 0, 0, 1) == 0);
    auto released = Snapshot(manual);
    CHECK(released["nodes"][0]["brake"] == "释放");
    CHECK(released["nodes"][0]["brake_tainted"] == false);
    CHECK(released["last_action"]["observation_confirmed"] == true);
    CHECK(released["tx_audit"]["records"].size() == 6);
    CHECK(released["tx_audit"]["records"][4]["hex"] == "8C 01 00 00 00 00 00 00");
    CHECK(released["tx_audit"]["records"][5]["hex"] == "8C 10 00 00 00 00 00 00");
    CHECK(km3_ts5009_bench_action(manual, 1, KM3_TS5009_JOG, 3600, 3600, 0) == 0);
    CHECK(km3_ts5009_bench_action(manual, 1, KM3_TS5009_STOP, 0, 0, 0) == 0);
    CHECK(Snapshot(manual)["tx_audit"]["records"].size() == 1);
    CHECK(km3_ts5009_bench_refresh(manual, 1, 0) == 0);
    CHECK(Snapshot(manual)["nodes"][0]["motion_active"] == true);
    CHECK(km3_ts5009_bench_refresh(manual, 1, 0) == 0);
    CHECK(Snapshot(manual)["nodes"][0]["motion_active"] == false);
    CHECK(km3_ts5009_bench_action(manual, 1, KM3_TS5009_RETURN_ORIGIN, 0, 3600, 0) == 0);
    CHECK(km3_ts5009_bench_refresh(manual, 1, 0) == 0);
    CHECK(km3_ts5009_bench_refresh(manual, 1, 0) == 0);
    CHECK(km3_ts5009_bench_action(manual, 1, KM3_TS5009_BRAKE_APPLY, 0, 0, 1) == 0);
    CHECK(km3_ts5009_bench_close(manual) == 0);
    const auto restored = Snapshot(manual)["exit"]["nodes"][0];
    CHECK(restored["position_restored"] == true);
    CHECK(restored["brake_write_needed"] == true);
    CHECK(restored["brake_restored"] == true);
    CHECK(restored["physical_stop_observed"] == true);
    CHECK(km3_ts5009_bench_destroy(manual) == 0);
    // Active node 3 must be observed before idle node 1. Close never moves home;
    // the default reviewed tolerance allows this 50raw displacement explicitly.
    auto* active_close = Create(false);
    CHECK(km3_ts5009_bench_refresh(active_close, 1, 1) == 0);
    CHECK(km3_ts5009_bench_refresh(active_close, 3, 1) == 0);
    CHECK(km3_ts5009_bench_action(active_close, 3, KM3_TS5009_JOG, 50, 3600, 0) == 0);
    CHECK(km3_ts5009_bench_close(active_close) == 0);
    const auto close_report = Snapshot(active_close);
    CHECK(close_report["exit"]["nodes"][1]["physical_stop_observed"] == true);
    CHECK(close_report["exit"]["nodes"][1]["position_restored"] == true);
    CHECK(close_report["exit"]["nodes"][1]["arrival_tolerance_raw"] == 100);
    CHECK(close_report["tx_audit"]["records"][2]["id"] == 0x143);
    CHECK(km3_ts5009_bench_destroy(active_close) == 0);
    auto* unknown_origin = Create(false);
    CHECK(km3_ts5009_bench_close(unknown_origin) != 0);
    CHECK(Snapshot(unknown_origin)["exit"]["nodes"][0]["position_restored"] == false);
    CHECK(km3_ts5009_bench_destroy(unknown_origin) != 0);
    // Test-only peer reports 20 dps and alternating 100 raw positions. The
    // accepted Close is stability within tolerance, not absolute stillness.
    for (int mode : {5, 6, 7, 8}) {
        auto config = Json::parse(Config());
        config["nodes"] = Json::array({config["nodes"][0]});
        if (mode == 8)
            config["nodes"][0]["arrival_tolerance_raw"] = 0;
        void* close_tolerance = nullptr;
        CHECK(km3_ts5009_bench_create(config.dump().c_str(), 1, 0, &close_tolerance) == 0);
        CHECK(km3_ts5009_bench_refresh(close_tolerance, 1, 1) == 0);
        km3_ts5009_bench_test_peer_fault(1, mode);
        CHECK((km3_ts5009_bench_close(close_tolerance) == 0) == (mode == 5));
        const auto report = Snapshot(close_tolerance)["exit"]["nodes"][0];
        CHECK(report["physical_stop_observed"] == (mode == 5));
        CHECK(report["stability_observation"] == (mode == 5 ? "容差内稳定" : "未确认容差内稳定"));
        CHECK(report["stationary_speed_dps"] == 20);
        (void)km3_ts5009_bench_destroy(close_tolerance);
        km3_ts5009_bench_test_peer_fault(1, 0);
    }
    // First 9C expires during the second cycle while first 92 and both new
    // samples remain fresh. Idle Close must reject this stale confirmation.
    km3_ts5009_bench_test_clock(1000000);
    void* stale_close = nullptr;
    CHECK(km3_ts5009_bench_create(R"({"nodes":[{"node_id":1,"max_preflight_age_ms":1}]})", 1, 0,
                                  &stale_close) == 0);
    CHECK(km3_ts5009_bench_refresh(stale_close, 1, 0) == 0);
    km3_ts5009_bench_test_peer_fault(1, 9);
    CHECK(km3_ts5009_bench_close(stale_close) != 0);
    const auto stale_state = Snapshot(stale_close);
    CHECK(stale_state["exit"]["nodes"][0]["physical_stop_observed"] == false);
    CHECK(stale_state["nodes"][0]["samples"]["0x9C"]["valid"] == true);
    CHECK(stale_state["nodes"][0]["samples"]["0x92"]["valid"] == true);
    CHECK(km3_ts5009_bench_destroy(stale_close) != 0);
    km3_ts5009_bench_test_peer_fault(1, 0);
    km3_ts5009_bench_test_clock(0);
    // After the first timeout during Close, no later ordinary queries or brake
    // writes are allowed, even on the other configured node. Stops came first.
    auto* lost_close = Create(false);
    CHECK(km3_ts5009_bench_refresh(lost_close, 1, 1) == 0);
    CHECK(km3_ts5009_bench_refresh(lost_close, 3, 1) == 0);
    km3_ts5009_bench_test_peer_fault(1, 1);
    CHECK(km3_ts5009_bench_close(lost_close) != 0);
    const auto lost_audit = Snapshot(lost_close)["tx_audit"]["records"];
    CHECK(lost_audit.size() == 3);
    CHECK(lost_audit[0]["hex"] == "81 00 00 00 00 00 00 00");
    CHECK(lost_audit[1]["hex"] == "81 00 00 00 00 00 00 00");
    CHECK(lost_audit[2]["hex"] == "9A 00 00 00 00 00 00 00");
    CHECK(km3_ts5009_bench_destroy(lost_close) != 0);
    km3_ts5009_bench_test_peer_fault(1, 0);
    for (int mode : {3, 4}) {
        auto* unsafe_close = Create(false);
        CHECK(km3_ts5009_bench_refresh(unsafe_close, 1, 1) == 0);
        CHECK(km3_ts5009_bench_refresh(unsafe_close, 3, 1) == 0);
        km3_ts5009_bench_test_peer_fault(1, mode);
        CHECK(km3_ts5009_bench_close(unsafe_close) != 0);
        const auto unsafe_audit = Snapshot(unsafe_close)["tx_audit"]["records"];
        CHECK(unsafe_audit.size() == (mode == 3 ? 6u : 2u));
        for (std::size_t i = 2; i < unsafe_audit.size(); ++i) {
            CHECK(unsafe_audit[i]["id"] == 0x141);
            CHECK(unsafe_audit[i]["hex"].get<std::string>().substr(0, 5) != "8C 00");
            CHECK(unsafe_audit[i]["hex"].get<std::string>().substr(0, 5) != "8C 01");
        }
        CHECK(km3_ts5009_bench_destroy(unsafe_close) != 0);
        km3_ts5009_bench_test_peer_fault(1, 0);
    }
    // Node 3 failed before Close; healthy node 1 must not be queried first.
    // Session lockout survives the transport fault being removed. Close still
    // sends the necessary stop to BOTH nodes, then performs no ordinary IO.
    auto* previously_blocked = Create(false);
    CHECK(km3_ts5009_bench_refresh(previously_blocked, 1, 1) == 0);
    CHECK(km3_ts5009_bench_refresh(previously_blocked, 3, 1) == 0);
    km3_ts5009_bench_test_peer_fault(3, 1);
    CHECK(km3_ts5009_bench_refresh(previously_blocked, 3, 0) != 0);
    const auto preclose = Snapshot(previously_blocked);
    CHECK(preclose["nodes"][0]["isolated"] == false);
    CHECK(preclose["nodes"][1]["isolated"] == true);
    km3_ts5009_bench_test_peer_fault(3, 0);
    CHECK(km3_ts5009_bench_close(previously_blocked) != 0);
    const auto blocked_close = Snapshot(previously_blocked);
    const auto blocked_audit = blocked_close["tx_audit"]["records"];
    CHECK(blocked_audit.size() == 2);
    CHECK(blocked_audit[0]["id"] == 0x141);
    CHECK(blocked_audit[1]["id"] == 0x143);
    for (const auto& frame : blocked_audit) CHECK(frame["hex"] == "81 00 00 00 00 00 00 00");
    CHECK(blocked_close["exit"]["result"] != 0);
    CHECK(km3_ts5009_bench_destroy(previously_blocked) != 0);
    // Neither automatic polling nor manual refresh may continue a failed
    // session. Exercise both permission modes after a single node-3 timeout,
    // then remove the peer fault to prove that session lockout causes rejection.
    for (bool readonly_mode : {false, true}) {
        auto* failed_session = Create(readonly_mode);
        CHECK(km3_ts5009_bench_refresh(failed_session, 1, 1) == 0);
        CHECK(km3_ts5009_bench_refresh(failed_session, 3, 1) == 0);
        km3_ts5009_bench_test_peer_fault(3, 1);
        CHECK(km3_ts5009_bench_refresh(failed_session, 3, 0) != 0);
        const auto failed_snapshot = Snapshot(failed_session);
        CHECK(failed_snapshot["nodes"][0]["isolated"] == false);
        CHECK(failed_snapshot["nodes"][1]["isolated"] == true);
        const auto failed_tx_count = failed_snapshot["tx_count"];
        km3_ts5009_bench_test_peer_fault(3, 0);
        for (unsigned node : {1u, 3u})
            for (unsigned full : {0u, 1u}) {
                CHECK(km3_ts5009_bench_refresh(failed_session, node, full) != 0);
                char message[512]{};
                std::size_t required = 0;
                CHECK(km3_ts5009_bench_last_error(message, sizeof(message), &required) == 0);
                CHECK(std::string(message).find("锁止") != std::string::npos);
                const auto rejected = Snapshot(failed_session);
                CHECK(rejected["tx_audit"]["records"].empty());
                CHECK(rejected["tx_count"] == failed_tx_count);
            }
        const int stop_result =
            km3_ts5009_bench_action(failed_session, 1, KM3_TS5009_STOP, 0, 0, 0);
        CHECK((stop_result != 0) == readonly_mode);
        const auto stop_audit = Snapshot(failed_session)["tx_audit"]["records"];
        if (readonly_mode)
            CHECK(stop_audit.empty());
        else {
            CHECK(stop_audit.size() == 1);
            CHECK(stop_audit[0]["hex"] == "81 00 00 00 00 00 00 00");
        }
        CHECK(km3_ts5009_bench_close(failed_session) != 0);
        const auto failed_exit = Snapshot(failed_session);
        const auto exit_audit = failed_exit["tx_audit"]["records"];
        CHECK(failed_exit["exit"]["result"] != 0);
        if (readonly_mode) {
            CHECK(exit_audit.empty());
            CHECK(failed_exit["tx_count"] == failed_tx_count);
            CHECK(failed_exit["exit"]["readonly_zero_control_writes"] == true);
        } else {
            CHECK(exit_audit.size() == 2);
            for (const auto& frame : exit_audit) CHECK(frame["hex"] == "81 00 00 00 00 00 00 00");
        }
        CHECK(km3_ts5009_bench_destroy(failed_session) != 0);
    }
    // Missing brake ACK cannot be hidden by a mocked read response.
    auto* lost_brake = Create(false);
    CHECK(km3_ts5009_bench_refresh(lost_brake, 1, 1) == 0);
    km3_ts5009_bench_test_peer_fault(1, 2);
    CHECK(km3_ts5009_bench_action(lost_brake, 1, KM3_TS5009_BRAKE_APPLY, 0, 0, 1) != 0);
    const auto lost_brake_state = Snapshot(lost_brake);
    CHECK(lost_brake_state["nodes"][0]["isolated"] == true);
    CHECK(lost_brake_state["nodes"][0]["brake_tainted"] == true);
    CHECK(lost_brake_state["tx_audit"]["records"].size() == 5);
    CHECK(km3_ts5009_bench_action(lost_brake, 1, KM3_TS5009_JOG, 1, 3600, 0) != 0);
    CHECK(km3_ts5009_bench_destroy(lost_brake) != 0);
    km3_ts5009_bench_test_peer_fault(1, 0);
    auto* thread_owned = Create();
    int other = 0;
    std::thread thread([&] { other = km3_ts5009_bench_refresh(thread_owned, 1, 1); });
    thread.join();
    CHECK(other != 0);
    CHECK(km3_ts5009_bench_destroy(thread_owned) == 0);
    // Includes Run/Brake rejection and control, jog monitoring, stop and close paths above.
    for (unsigned parameter : {0x30u, 0x33u, 0x37u})
        CHECK(km3_ts5009_bench_test_sent(parameter) == 0);
    CHECK(km3_ts5009_bench_test_sent(0x31) == 0);
    CHECK(km3_ts5009_bench_test_sent(0x32) == 0);
    std::cout << "TS5009 C ABI assertions=" << assertions << "\n";
}
