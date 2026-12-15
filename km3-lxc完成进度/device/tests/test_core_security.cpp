#include "km3/clock.hpp"
#include "km3/core/command_processor.hpp"
#include "km3/core/protocol_adapter.hpp"
#include "km3/video/catalog.hpp"
#include <filesystem>
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <memory>
#include <nlohmann/json.hpp>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/x509.h>
#include <sodium.h>
#include <sys/stat.h>
#include <unistd.h>
#include <type_traits>

namespace {
using namespace km3;
using namespace km3::core;
int checks = 0, failures = 0;
void Check(bool passed, const std::string& label) {
    ++checks;
    if (!passed) {
        ++failures;
        std::cerr << "FAIL " << label << '\n';
    }
}
struct TestClock final : Clock {
    uint64_t wall = ParseTimestampUs("2026-11-06T00:00:00Z").value(), mono = 1000000;
    bool synced = true;
    uint64_t WallUs() const override { return wall; }
    uint64_t MonoUs() const override { return mono; }
    bool Synchronized() const override { return synced; }
};
struct MemoryStore final : StateStore {
    std::string data = R"({"version":1,"keys":{},"commands":{}})";
    bool fail = false;
    int writes = 0;
    Result<std::string> Load() override { return Result<std::string>::Ok(data); }
    Status Save(const std::string& value) override {
        ++writes;
        if (fail)
            return Status(ErrorCode::EInternal);
        data = value;
        return Status::Ok();
    }
};
struct Fixture {
    TestClock clock;
    MemoryStore store;
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key{nullptr, EVP_PKEY_free};
    std::vector<uint8_t> spki;
    std::string key_id;
    uint64_t serial = 0, sequence = 0;
    mutable uint64_t status_sequence = 0;
    Fixture() {
        std::unique_ptr<EC_KEY, decltype(&EC_KEY_free)> ec(
            EC_KEY_new_by_curve_name(NID_X9_62_prime256v1), EC_KEY_free);
        EC_KEY_generate_key(ec.get());
        key.reset(EVP_PKEY_new());
        EVP_PKEY_set1_EC_KEY(key.get(), ec.get());
        spki.resize(static_cast<size_t>(i2d_PUBKEY(key.get(), nullptr)));
        auto* cursor = spki.data();
        i2d_PUBKEY(key.get(), &cursor);
        key_id = security::P256KeyId(spki).value();
    }
    TrustedKeys Keys() const { return {{key_id, spki}}; }
    std::string Id() {
        char id[64];
        std::snprintf(id, sizeof(id), "019c0000-0000-7000-8000-%012llx",
                      static_cast<unsigned long long>(++serial));
        return id;
    }
    void Sign(protocol::SignedCommand& c) {
        const auto bytes = security::CanonicalizeCommand(c.command).value();
        std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(),
                                                                        EVP_MD_CTX_free);
        EVP_DigestSignInit(context.get(), nullptr, EVP_sha256(), nullptr, key.get());
        size_t length = 0;
        EVP_DigestSign(context.get(), nullptr, &length,
                       reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
        std::vector<uint8_t> signature(length);
        EVP_DigestSign(context.get(), signature.data(), &length,
                       reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
        signature.resize(length);
        c.sig = security::EncodeBase64(signature);
    }
    protocol::SignedCommand Command(bool estop = false) {
        protocol::SignedCommand c;
        c.command.device_id = "fixture-device";
        c.command.command_id = Id();
        c.command.command_type = estop ? "estop" : "climb.set_velocity";
        if (!estop)
            c.command.params = {
                {"target_id", "climb.main"}, {"speed_mps", "0.25"}, {"direction", "up"}};
        c.command.priority = estop ? 1 : 2;
        c.command.timeout_ms = 10000;
        c.command.ts = FormatRfc3339(clock.wall);
        c.command.command_seq = std::to_string(++sequence);
        c.command.key_id = key_id;
        c.estop = estop;
        c.message_id = NewUuidV4();
        c.message_ts = c.command.ts;
        Sign(c);
        return c;
    }
    protocol::StatusReport Status() const {
        protocol::StatusReport report;
        report.set_device_id("fixture-device");
        report.set_boot_id("550e8400-e29b-41d4-a716-446655440000");
        report.set_sample_seq(++status_sequence);
        report.set_sample_mono_us(clock.mono);
        report.set_received_mono_us(clock.mono);
        report.set_clock_domain("device_monotonic");
        report.set_max_age_ms(3000);
        report.set_validity(protocol::VALIDITY_MISSING);
        report.mutable_capabilities()->set_protocol_version("1.0");
        auto* cap = report.mutable_capabilities()->add_targets();
        cap->set_target_id("climb.main");
        cap->set_kind("climber");
        cap->set_available(true);
        cap->add_supported_commands(protocol::CMD_CLIMB);
        cap->add_supported_commands(protocol::CMD_STOP);
        auto* range = cap->add_ranges();
        range->set_parameter("speed_mps");
        range->set_min_value("0");
        range->set_max_value("1");
        range->set_unit("m/s");
        return report;
    }
};
void Rejected(CommandProcessor& processor, const protocol::SignedCommand& command, Channel channel,
              const std::string& label, const std::string& expected = "") {
    const auto result = processor.Admit(command, channel);
    Check(!result.dispatch && !result.ack.command_ack().accepted(), label + " dispatch delta=0");
    if (!expected.empty())
        Check(result.ack.command_ack().error_code() == expected, label + " error=" + expected);
}
void TestEstopClear() {
    Fixture f;
    auto keys = f.Keys();
    keys.capabilities[f.key_id] = {"estop.clear"};
    auto status = f.Status();
    status.set_mode("estop");
    status.set_estop_state_known(true);
    status.set_estop_latched(true);
    status.set_estop_clear_supported(true);
    CommandProcessor p("fixture-device", keys, f.clock, f.store, 1);
    Check(p.Open().ok() && p.SetStatus(status), "clear fixture opens latched");
    auto clear = [&] {
        auto c = f.Command(); c.command.command_type = "estop.clear";
        c.command.params.clear(); f.Sign(c); return c;
    };
    auto c = clear(); c.sig.clear();
    Rejected(p,c,Channel::Direct,"clear unsigned","EUNAUTHORIZED");
    c=clear(); c.command.timeout_ms=9999;
    Rejected(p,c,Channel::Direct,"clear tampered","EUNAUTHORIZED");
    c=clear(); c.command.key_id=std::string(64,'0'); f.Sign(c);
    Rejected(p,c,Channel::Direct,"clear untrusted","EUNAUTHORIZED");
    c=clear();
    Rejected(p,c,Channel::Relay,"clear path C","ECOMMAND_REJECTED");
    Rejected(p,c,Channel::Tunnel,"clear tunneled","ECOMMAND_REJECTED");
    c=clear(); c.command.priority=1; f.Sign(c);
    Rejected(p,c,Channel::Direct,"clear priority1 never STOP bypass","EINVALID_REQUEST");
    c=clear(); c.estop=true;
    Rejected(p,c,Channel::Direct,"clear ESTOP wrapper never bypass","EINVALID_REQUEST");
    c=clear(); c.command.ts=FormatRfc3339(f.clock.wall-11000000); f.Sign(c);
    Rejected(p,c,Channel::Direct,"clear expired","ECOMMAND_TIMEOUT");
    f.clock.synced=false; c=clear();
    Rejected(p,c,Channel::Direct,"clear unsynced","ECOMMAND_REJECTED");
    f.clock.synced=true;
    MemoryStore no_cap_store;
    CommandProcessor no_cap("fixture-device",f.Keys(),f.clock,no_cap_store);
    Check(no_cap.Open().ok() && no_cap.SetStatus(status),"clear no-cap opens");
    Rejected(no_cap,clear(),Channel::Direct,"clear absent capability","EUNAUTHORIZED");
    auto not_latched=status; not_latched.set_mode("mock"); not_latched.set_estop_latched(false);
    not_latched.set_sample_seq(status.sample_seq()+1); Check(p.SetStatus(not_latched),"clear unlatched status");
    Rejected(p,clear(),Channel::Direct,"clear not latched","ECOMMAND_REJECTED");
    status.set_sample_seq(not_latched.sample_seq()+1); Check(p.SetStatus(status),"clear restore latched status");
    c=clear(); auto admitted=p.Admit(c,Channel::Direct);
    Check(admitted.dispatch && admitted.ack.command_ack().accepted() && f.store.writes>0,
          "clear capability ordinary durable admission");
    Rejected(p,c,Channel::Direct,"clear replay","ECOMMAND_REJECTED");
    Rejected(p,clear(),Channel::Direct,"clear ordinary pending capacity","EDEVICE_BUSY");
    Check(ValidateOrdinaryDispatch(c.command,status,f.clock.mono,f.clock,status.boot_id()).ok(),
          "clear dispatch revalidation narrowly permits latch");
    auto encoded=EncodeCommandMessage(c,f.clock);
    Check(encoded && encoded.value().type()==protocol::COMMAND &&
          encoded.value().command().type()==protocol::CMD_ESTOP_CLEAR,"clear proto11 ordinary roundtrip");
    Check(encoded && DecodeCommandMessage(encoded.value(),protocol::COMMAND).ok(),"clear proto decode");
    if(encoded) { auto wrong=encoded.value(); wrong.set_type(protocol::ESTOP);
        Check(!DecodeCommandMessage(wrong,protocol::ESTOP),"clear wrong outer rejected"); }
    nlohmann::json trust={{"version",1},{"keys",nlohmann::json::array({
        {{"key_id",f.key_id},{"spki_der_base64",security::EncodeBase64(f.spki)}}})}};
    auto parsed=ParseAuthorizedUsers(trust.dump());
    Check(parsed && !parsed.value().HasCapability(f.key_id,"estop.clear"),"trust absentcap backward compatible");
    trust["keys"][0]["capabilities"]={"estop.clear"}; parsed=ParseAuthorizedUsers(trust.dump());
    Check(parsed && parsed.value().HasCapability(f.key_id,"estop.clear") &&
          parsed.value().at(f.key_id)==f.spki,"trust capability preserves key bytes");
    for (const auto& invalid : {nlohmann::json("estop.clear"),nlohmann::json::array({7}),
                               nlohmann::json::array({"estop.clear","estop.clear"})}) {
        auto bad=trust; bad["keys"][0]["capabilities"]=invalid;
        Check(!ParseAuthorizedUsers(bad.dump()),"strict capability type/member/duplicate rejection");
    }
    auto bad=trust; bad["keys"][0]["extra"]=true;
    Check(!ParseAuthorizedUsers(bad.dump()),"capability schema rejects unknown fields");
    bad=trust; bad["keys"].push_back(bad["keys"][0]);
    Check(!ParseAuthorizedUsers(bad.dump()),"capability schema duplicate key remains rejected");
}
void TestAdmission() {
    Fixture f;
    CommandProcessor p("fixture-device", f.Keys(), f.clock, f.store);
    Check(p.Open().ok(), "fresh journal opens");
    p.SetStatus(f.Status());
    auto unsigned_c = f.Command();
    unsigned_c.sig.clear();
    Rejected(p, unsigned_c, Channel::Direct, "unsigned", "EUNAUTHORIZED");
    auto tampered = f.Command();
    tampered.command.params["speed_mps"] = "0.5";
    Rejected(p, tampered, Channel::Direct, "tamper", "EUNAUTHORIZED");
    auto unauthorized = f.Command();
    unauthorized.command.key_id = std::string(64, 'f');
    f.Sign(unauthorized);
    Rejected(p, unauthorized, Channel::Direct, "unknown key", "EUNAUTHORIZED");
    auto algorithm = f.Command();
    algorithm.sig_alg = "Ed25519";
    Rejected(p, algorithm, Channel::Direct, "algorithm downgrade", "EINVALID_REQUEST");
    auto expired = f.Command();
    expired.command.ts = FormatRfc3339(f.clock.wall - 10000000U);
    f.Sign(expired);
    Rejected(p, expired, Channel::Direct, "expired at exact deadline", "ECOMMAND_TIMEOUT");
    auto wrong_device = f.Command();
    wrong_device.command.device_id = "different-device";
    f.Sign(wrong_device);
    Rejected(p, wrong_device, Channel::Direct, "wrong device", "EINVALID_REQUEST");
    auto invalid_id = f.Command();
    invalid_id.command.command_id = NewUuidV4();
    f.Sign(invalid_id);
    Rejected(p, invalid_id, Channel::Direct, "UUIDv4 cannot substitute command UUIDv7",
             "EINVALID_REQUEST");
    auto extra = f.Command();
    extra.command.params["manufacturer_address"] = "1";
    f.Sign(extra);
    Rejected(p, extra, Channel::Direct, "extra logical param", "EINVALID_REQUEST");
    auto bad_number = f.Command();
    bad_number.command.params["speed_mps"] = "nan";
    f.Sign(bad_number);
    Rejected(p, bad_number, Channel::Direct, "NaN param", "EINVALID_REQUEST");
    auto over_limit = f.Command();
    over_limit.command.params["speed_mps"] = "1.1";
    f.Sign(over_limit);
    Rejected(p, over_limit, Channel::Direct, "configured numeric range", "EINVALID_REQUEST");
    auto unknown_target = f.Command();
    unknown_target.command.params["target_id"] = "real-model-not-mock";
    f.Sign(unknown_target);
    Rejected(p, unknown_target, Channel::Direct, "unregistered target", "ECOMMAND_REJECTED");
    auto bad_direction = f.Command();
    bad_direction.command.params["direction"] = "1";
    f.Sign(bad_direction);
    Rejected(p, bad_direction, Channel::Direct, "direction enum", "EINVALID_REQUEST");
    f.clock.synced = false;
    auto ntp = f.Command();
    Rejected(p, ntp, Channel::Direct, "NTP unsynchronized", "ECOMMAND_REJECTED");
    auto estop = f.Command(true);
    auto stop = p.Admit(estop, Channel::Relay);
    Check(stop.dispatch && stop.estop && stop.ack.command_ack().accepted(),
          "signed ESTOP bypasses motion NTP gate and ordinary queue");
    f.clock.synced = true;
    p.SetDirectOnline(true);
    auto relay = f.Command();
    Rejected(p, relay, Channel::Relay, "local authority", "EBUSY_LOCAL_AUTHORITY");
    auto ordinary_stop = f.Command();
    ordinary_stop.command.command_type = "motion.stop";
    ordinary_stop.command.params = {{"target_id", "climb.main"}};
    f.Sign(ordinary_stop);
    const auto safe_stop = p.Admit(ordinary_stop, Channel::Relay);
    Check(safe_stop.dispatch && safe_stop.ack.command_ack().accepted(),
          "P0-5 targeted stop bypasses authority");
    Check(!safe_stop.estop, "targeted stop never becomes global ESTOP");
    auto direct = f.Command();
    const auto admitted = p.Admit(direct, Channel::Direct);
    Check(admitted.dispatch && admitted.ack.command_ack().accepted(),
          "valid direct command dispatches exactly once");
    Check(admitted.deadline_mono_us == f.clock.mono + 10000000U,
          "remaining signed deadline projected without extension");
    Rejected(p, direct, Channel::Direct, "identical sequence replay", "ECOMMAND_REJECTED");
    auto duplicate = direct;
    duplicate.command.command_seq = std::to_string(++f.sequence);
    f.Sign(duplicate);
    const auto dedup = p.Admit(duplicate, Channel::Direct);
    Check(dedup.ack.command_ack().accepted() && !dedup.dispatch && !dedup.has_saved_result,
          "new-seq pending duplicate no second dispatch");
    auto changed_id = duplicate;
    changed_id.command.command_seq = std::to_string(++f.sequence);
    changed_id.command.params["speed_mps"] = "0.75";
    f.Sign(changed_id);
    Rejected(p, changed_id, Channel::Direct, "same ID changed business params",
             "ECOMMAND_REJECTED");
    auto status = f.Status();
    status.mutable_capabilities()->mutable_targets(0)->set_available(false);
    p.SetStatus(status);
    auto unavailable = f.Command();
    Rejected(p, unavailable, Channel::Direct, "cap unavailable", "ECOMMAND_REJECTED");
    p.SetStatus(f.Status());
    f.clock.mono += 3000001U;
    auto stale = f.Command();
    Rejected(p, stale, Channel::Direct, "stale capability source", "EDEVICE_OFFLINE");
}
void TestPersistenceAndResults() {
    Fixture f;
    auto command = f.Command();
    {
        CommandProcessor p("fixture-device", f.Keys(), f.clock, f.store);
        Check(p.Open().ok(), "journal open before crash");
        p.SetStatus(f.Status());
        Check(p.Admit(command, Channel::Direct).dispatch,
              "pre-crash admission persisted before dispatch");
    }
    CommandProcessor restarted("fixture-device", f.Keys(), f.clock, f.store);
    Check(restarted.Open().ok(), "pending restart opens with Unknown recovery");
    restarted.SetStatus(f.Status());
    Rejected(restarted, command, Channel::Direct, "restart retains seq highwater",
             "ECOMMAND_REJECTED");
    command.command.command_seq = std::to_string(++f.sequence);
    f.Sign(command);
    const auto recovery = restarted.Admit(command, Channel::Direct);
    Check(!recovery.dispatch && recovery.has_saved_result &&
              recovery.saved_result.command_result().data().at("execution_state") == "unknown",
          "new seq duplicate after crash returns saved Unknown without dispatch");
    protocol::CommandResult late;
    late.set_command_id(command.command.command_id);
    late.set_success(true);
    (*late.mutable_data())["target_id"] = "climb.main";
    (*late.mutable_data())["execution_state"] = "confirmed";
    (*late.mutable_data())["completion_basis"] = "feedback_reached";
    auto preserved = restarted.Complete(late);
    Check(preserved.ok() && !preserved.value().command_result().success() &&
              preserved.value().command_result().data().at("execution_state") == "unknown",
          "late result cannot rewrite terminal Unknown");
    auto current = f.Command();
    Check(restarted.Admit(current, Channel::Direct).dispatch,
          "new command after restart can dispatch");
    late.set_command_id(current.command.command_id);
    (*late.mutable_data())["manufacturer_detail"] = "fixture-only";
    auto confirmed = restarted.Complete(late);
    Check(confirmed.ok() && confirmed.value().command_result().success() &&
              confirmed.value().command_result().data().at("completion_basis") ==
                  "feedback_reached" &&
              confirmed.value().command_result().data().at("manufacturer_detail") == "fixture-only",
          "confirmed result/basis/extra data preserved");
    auto explicit_ok = f.Command();
    Check(restarted.Admit(explicit_ok, Channel::Direct).dispatch,
          "explicit RT EOK fixture admitted");
    auto rt_success = late;
    rt_success.set_command_id(explicit_ok.command.command_id);
    rt_success.set_error_code("EOK");
    const auto explicit_success = restarted.Complete(rt_success);
    Check(explicit_success.ok() && explicit_success.value().command_result().success() &&
              explicit_success.value().command_result().error_code() == "EOK" &&
              explicit_success.value().command_result().data().at("execution_state") == "confirmed",
          "real RT explicit EOK success remains confirmed rather than Unknown");
    auto timeout = f.Command();
    Check(restarted.Admit(timeout, Channel::Direct).dispatch, "deadline pending command");
    f.clock.mono += 10000000U;
    auto expired = restarted.ExpirePending();
    Check(expired.size() == 1 &&
              expired[0].command_result().command_id() == timeout.command.command_id &&
              expired[0].command_result().data().at("execution_state") == "unknown",
          "pending result timeout stays Unknown");
    Check(expired.size() == 1 && expired[0].command_result().error_code() == "ECOMMAND_TIMEOUT" &&
              expired[0].command_result().data().at("target_id") == "climb.main",
          "timeout Unknown preserves cause and target");
    f.clock.mono += 1;
    restarted.SetStatus(f.Status());
    auto malformed = f.Command();
    Check(restarted.Admit(malformed, Channel::Direct).dispatch,
          "malformed-result fixture admission");
    late.set_command_id(malformed.command.command_id);
    (*late.mutable_data())["completion_basis"] = "unconfirmed";
    const auto unknown = restarted.Complete(late);
    Check(unknown.ok() &&
              unknown.value().command_result().data().at("execution_state") == "unknown",
          "invalid success/basis cannot become success");
    auto wrong_target_command = f.Command();
    Check(restarted.Admit(wrong_target_command, Channel::Direct).dispatch,
          "wrong-target fixture admission");
    late.set_command_id(wrong_target_command.command.command_id);
    (*late.mutable_data())["completion_basis"] = "feedback_reached";
    (*late.mutable_data())["target_id"] = "another.target";
    const auto wrong_target = restarted.Complete(late);
    Check(wrong_target.ok() &&
              wrong_target.value().command_result().data().at("execution_state") == "unknown",
          "mismatched result target cannot claim success");
    auto disconnected = f.Command();
    Check(restarted.Admit(disconnected, Channel::Direct).dispatch, "disconnect fixture admission");
    const auto lost =
        restarted.MarkUnknown(disconnected.command.command_id, ErrorCode::EDeviceOffline);
    Check(lost.ok() && lost.value().command_result().error_code() == "EDEVICE_OFFLINE" &&
              lost.value().command_result().data().at("target_id") == "climb.main",
          "transport Unknown preserves cause and target");
    const auto state = nlohmann::json::parse(f.store.data);
    Check(state["keys"][f.key_id]["high_seq"].is_string(), "highwater remains decimal string");
    Fixture completion_fail;
    CommandProcessor completion_processor("fixture-device", completion_fail.Keys(),
                                          completion_fail.clock, completion_fail.store);
    Check(completion_processor.Open().ok(), "result write fault fixture opens");
    completion_processor.SetStatus(completion_fail.Status());
    auto accepted_before_fault = completion_fail.Command();
    Check(completion_processor.Admit(accepted_before_fault, Channel::Direct).dispatch,
          "result write fault admitted before failure");
    auto would_confirm = late;
    would_confirm.set_command_id(accepted_before_fault.command.command_id);
    (*would_confirm.mutable_data())["target_id"] = "climb.main";
    (*would_confirm.mutable_data())["completion_basis"] = "feedback_reached";
    completion_fail.store.fail = true;
    const auto uncommitted = completion_processor.Complete(would_confirm);
    Check(uncommitted.ok() && !uncommitted.value().command_result().success() &&
              uncommitted.value().command_result().data().at("execution_state") == "unknown" &&
              !completion_processor.Healthy(),
          "result fsync failure cannot publish uncommitted confirmation");
    Check(nlohmann::json::parse(
              completion_fail.store.data)["commands"][accepted_before_fault.command.command_id]
                                         ["phase"] == "pending",
          "failed result write retains durable pending for Unknown restart recovery");
    Fixture fail;
    CommandProcessor failed("fixture-device", fail.Keys(), fail.clock, fail.store);
    Check(failed.Open().ok(), "failing store initialized");
    failed.SetStatus(fail.Status());
    fail.store.fail = true;
    auto unsaved = fail.Command();
    Rejected(failed, unsaved, Channel::Direct, "fsync/write injection", "EINTERNAL");
    Check(!failed.Healthy(), "write failure poisons processor");
    fail.store.fail = false;
    Rejected(failed, fail.Command(), Channel::Direct, "cannot clear persistence fault and continue",
             "EINTERNAL");
    fail.store.data = "{}";
    CommandProcessor corrupt("fixture-device", fail.Keys(), fail.clock, fail.store);
    Check(!corrupt.Open().ok(), "corrupt persisted ledger fails closed");
}
void TestSequenceWindowAndAdapters() {
    Fixture f;
    CommandProcessor p("fixture-device", f.Keys(), f.clock, f.store);
    Check(p.Open().ok(), "window opens");
    p.SetStatus(f.Status());
    for (int i = 0; i < 260; ++i) {
        auto stop = f.Command();
        const auto result = p.Admit(stop, Channel::Direct);
        if (!result.dispatch) {
            Check(false, "window admission");
            break;
        }
        p.MarkUnknown(stop.command.command_id, ErrorCode::ECommandTimeout);
    }
    const auto state = nlohmann::json::parse(f.store.data);
    Check(state["keys"][f.key_id]["recent"].size() == 256 &&
              state["keys"][f.key_id]["high_seq"] == "260",
          "last 256 sequence window/highwater");
    auto old = f.Command();
    old.command.command_seq = "1";
    f.Sign(old);
    Rejected(p, old, Channel::Direct, "old seq outside window still rejected", "ECOMMAND_REJECTED");
    auto maximum = f.Command();
    maximum.command.command_seq = "18446744073709551615";
    f.Sign(maximum);
    Check(p.Admit(maximum, Channel::Direct).dispatch, "uint64max sequence exact admission");
    Rejected(p, maximum, Channel::Direct, "uint64max replay", "ECOMMAND_REJECTED");
    auto c = f.Command();
    auto encoded = EncodeCommandMessage(c, f.clock);
    Check(encoded.ok(), "A converter constructs complete Message");
    auto decoded = DecodeCommandMessage(encoded.value(), protocol::COMMAND);
    Check(decoded.ok() && security::CanonicalizeCommand(decoded.value().command).value() ==
                              security::CanonicalizeCommand(c.command).value(),
          "A preserves signed canonical bytes");
    Check(!DecodeCommandMessage(encoded.value(), protocol::ESTOP).ok(),
          "frame/proto routing mismatch rejects");
    auto mismatch = encoded.value();
    mismatch.set_type(protocol::ESTOP);
    Check(!DecodeCommandMessage(mismatch, protocol::ESTOP).ok(), "ESTOP wrong oneof rejected");
    auto empty = NewMessage(protocol::ESTOP, f.clock);
    empty.mutable_estop();
    Check(!DecodeCommandMessage(empty, protocol::ESTOP).ok(), "empty ESTOP rejected");
    auto scalar = c;
    scalar.command.command_seq = "9007199254740993";
    f.Sign(scalar);
    auto large = EncodeCommandMessage(scalar, f.clock);
    Check(large.ok() && large.value().command().command_seq() == 9007199254740993ULL,
          "A seq >2^53 exact");
    auto time = ParseTimestampUs("2026-11-06T08:00:00.123456789+08:00");
    Check(time.ok() && time.value() == f.clock.wall + 123456U,
          "deadline timezone conversion retains conservative fractional floor");
    Check(!ParseTimestampUs("2026-11-06T23:59:60Z").ok(),
          "unsupported leap-second deadline fails closed");
    DeviceConfig config;
    config.device_id = "fixture-device";
    const auto catalog = video::BuildCameraCatalog(config);
    Check(catalog.cameras_size() == 0 && catalog.max_total_video_sessions() == 0,
          "no configured cameras means empty catalog");
    CameraConfig camera;
    camera.id = "fixture-camera";
    camera.device_node = "/not-opened";
    config.cameras.push_back(camera);
    const auto configured = video::BuildCameraCatalog(config);
    Check(configured.cameras_size() == 1 && configured.cameras(0).state() == "unsupported" &&
              configured.cameras(0).profiles_size() == 0,
          "configured camera not fabricated as available/capturing");
}
void TestFutureDeadlineBudget() {
    Fixture f;
    CommandProcessor p("fixture-device", f.Keys(), f.clock, f.store);
    Check(p.Open().ok(), "future timestamp budget fixture opens");
    p.SetStatus(f.Status());
    auto command = f.Command();
    command.command.ts = FormatRfc3339(f.clock.wall + 500000U);
    f.Sign(command);
    const auto admitted = p.Admit(command, Channel::Direct);
    Check(admitted.dispatch && admitted.deadline_mono_us == f.clock.mono + 10000000U,
          "future signed timestamp cannot extend execution timeout budget");
}
void TestOrdinaryTimeCaps() {
    Fixture f;
    CommandProcessor p("fixture-device", f.Keys(), f.clock, f.store, 128, 1024, 1048576,
                       30000, 1000, 100);
    Check(p.Open().ok(), "configured time caps open");
    p.SetStatus(f.Status());
    const auto before = f.store.data;
    const auto writes = f.store.writes;
    auto too_long = f.Command();
    too_long.command.timeout_ms = 1001;
    too_long.command.command_seq = "999";
    f.Sign(too_long);
    Rejected(p, too_long, Channel::Direct, "ordinary timeout above configured cap", "EINVALID_REQUEST");
    auto future = f.Command();
    future.command.timeout_ms = 1000;
    future.command.ts = FormatRfc3339(f.clock.wall + 101000);
    future.command.command_seq = "1000";
    f.Sign(future);
    Rejected(p, future, Channel::Direct, "ordinary beyond future skew cap", "EINVALID_REQUEST");
    Check(f.store.writes == writes && f.store.data == before,
          "invalid ordinary caps never persist or mutate sequence high watermark");
    auto valid = f.Command();
    valid.command.timeout_ms = 1000;
    valid.command.ts = FormatRfc3339(f.clock.wall + 100000);
    f.Sign(valid);
    Check(p.Admit(valid, Channel::Direct).dispatch,
          "inclusive configured time boundaries and lower fresh seq accepted");
    auto stop = f.Command(true);
    stop.command.timeout_ms = UINT32_MAX;
    stop.command.ts = "2099-01-01T00:00:00Z";
    f.Sign(stop);
    Check(p.Admit(stop, Channel::Relay).dispatch, "authorized estop bypasses both new time caps");
    stop.command.command_type = "motion.stop";
    stop.command.priority = 2;
    stop.command.params = {{"target_id", "climb.main"}};
    stop.estop = false;
    f.Sign(stop);
    Check(p.Admit(stop, Channel::Relay).dispatch, "authorized motion.stop bypasses both new time caps");
    auto report = f.Status();
    auto long_dispatch = valid.command;
    long_dispatch.timeout_ms = 1001;
    Check(!ValidateOrdinaryDispatch(long_dispatch, report, f.clock.mono, f.clock,
                                   report.boot_id(), 1000, 100).ok(),
          "ordinary dispatch rechecks configured timeout after persistence");
    auto future_dispatch = valid.command;
    future_dispatch.ts = FormatRfc3339(f.clock.wall + 101000);
    Check(!ValidateOrdinaryDispatch(future_dispatch, report, f.clock.mono, f.clock,
                                   report.boot_id(), 1000, 100).ok(),
          "ordinary dispatch rechecks configured future skew after persistence");
}
void TestPrivateKeyOwnership() {
    static_assert(!std::is_copy_constructible<DeviceKey>::value, "secret must not be copied");
    static_assert(!std::is_copy_assignable<DeviceKey>::value, "secret must not be copied");
    std::vector<uint8_t> bytes(64, 0x5a);
    const auto* original = bytes.data();
    DeviceKey key(std::move(bytes));
    DeviceKey moved(std::move(key));
    Check(key.Bytes().empty() && moved.Bytes().size() == 64 && moved.Bytes().data() == original,
          "move-only key transfers storage without a secret copy");
    moved.Clear();
    Check(moved.Bytes().empty() && std::all_of(original, original + 64, [](uint8_t b) { return b == 0; }),
          "explicit key clear zeroes live allocated storage immediately");
    char pattern[] = "/tmp/km3-private-key-reject-XXXXXX";
    const auto* dir = ::mkdtemp(pattern);
    Check(dir != nullptr, "private key rejection fixture created");
    if (!dir) return;
    const auto path = std::filesystem::path(dir) / "key";
    { std::ofstream file(path, std::ios::binary); const std::string zeros(64, '\0'); file.write(zeros.data(), zeros.size()); }
    ::chmod(path.c_str(), 0600);
    Check(!LoadDeviceKey(path.string()), "private key rejects writable /tmp ancestor and user-owned path");
    std::filesystem::create_symlink(path, std::filesystem::path(dir) / "link");
    Check(!LoadDeviceKey((std::filesystem::path(dir) / "link").string()), "private key refuses symlink");
    Check(!LoadDeviceKey("relative/key") && !LoadDeviceKey(path.string() + "/../key"),
          "private key refuses relative and noncanonical paths");
    std::filesystem::remove_all(dir);
}
void TestPendingBudget() {
    Fixture f;
    CommandProcessor p("fixture-device", f.Keys(), f.clock, f.store, 1);
    Check(p.Open().ok(), "bounded pending fixture open");
    p.SetStatus(f.Status());
    Check(p.Admit(f.Command(), Channel::Direct).dispatch,
          "first ordinary command fits pending budget");
    Rejected(p, f.Command(), Channel::Direct, "ordinary pending budget full", "EDEVICE_BUSY");
    const auto stop = p.Admit(f.Command(true), Channel::Relay);
    Check(stop.dispatch && stop.estop, "P1 bypasses full ordinary pending budget");
}
void TestStatusOrdering() {
    Fixture f;
    CommandProcessor p("fixture-device", f.Keys(), f.clock, f.store);
    Check(p.Open().ok(), "status fixture open");
    auto first = f.Status();
    Check(p.SetStatus(first), "valid source metadata accepted");
    f.clock.mono += 1000;
    Check(!p.SetStatus(first), "duplicate source seq cannot refresh freshness");
    auto future = f.Status();
    future.set_sample_mono_us(f.clock.mono + 1);
    future.set_received_mono_us(f.clock.mono + 1);
    Check(!p.SetStatus(future), "future source timestamp rejected");
    auto reboot = f.Status();
    reboot.set_boot_id(NewUuidV4());
    reboot.set_sample_seq(1);
    Check(p.SetStatus(reboot), "new source boot accepted without comparing old seq");
    Check(!p.SetStatus(first), "retired boot cannot overwrite current source");
    f.clock.mono += 3000001U;
    reboot.set_sample_seq(2);
    Check(p.SetStatus(reboot), "delayed source report retains original timestamps");
    Rejected(p, f.Command(), Channel::Direct, "delayed old sample cannot become fresh on receive",
             "EDEVICE_OFFLINE");
}
void TestRootTrustPolicy() {
    Check(IsRootOwnedTrustEntry(0, S_IFREG | 0640, 1, false),
          "root:km3 0640 regular trust metadata allowed");
    Check(IsRootOwnedTrustEntry(0, S_IFREG | 0600, 1, false), "root 0600 trust metadata allowed");
    Check(!IsRootOwnedTrustEntry(1001, S_IFREG | 0600, 1, false),
          "runtime UID owned trust metadata rejected");
    Check(!IsRootOwnedTrustEntry(0, S_IFREG | 0660, 1, false), "root trust group write rejected");
    Check(!IsRootOwnedTrustEntry(0, S_IFREG | 0644, 1, false), "root trust other read rejected");
    Check(!IsRootOwnedTrustEntry(0, S_IFLNK | 0600, 1, false), "trust symlink metadata rejected");
    Check(!IsRootOwnedTrustEntry(0, S_IFREG | 0640, 2, false), "trust hardlink rejected");
    Check(IsRootOwnedTrustEntry(0, S_IFDIR | 0755, 2, true), "root 0755 ancestor allowed");
    Check(IsRootOwnedTrustEntry(0, S_IFDIR | 0750, 2, true), "root:km3 0750 ancestor allowed");
    Check(!IsRootOwnedTrustEntry(1001, S_IFDIR | 0755, 2, true), "user owned ancestor rejected");
    Check(!IsRootOwnedTrustEntry(0, S_IFDIR | 0775, 2, true), "group writable ancestor rejected");
    Check(!IsRootOwnedTrustEntry(0, S_IFDIR | 01777, 2, true),
          "world writable sticky ancestor rejected");
}
void TestFileStore() {
    char directory[] = "/tmp/km3-core-security-XXXXXX";
    const auto* created = ::mkdtemp(directory);
    Check(created != nullptr, "private fixture dir");
    if (!created)
        return;
    const auto root = std::filesystem::path(created);
    const auto file = (root / "state.json").string();
    AtomicFileStore store(file);
    Check(!store.Load().ok(), "runtime missing state cannot initialize silently");
    Check(AtomicFileStore::Initialize(file).ok(), "explicit O_EXCL state initialization");
    Check(!AtomicFileStore::Initialize(file).ok(), "initialization cannot overwrite state");
    Check(store.Save(R"({"version":1,"keys":{},"commands":{}})").ok() && store.Load().ok(),
          "atomic write/fsync/reload");
    const auto before_capacity = store.Load().value();
    Check(!store.Save(std::string(64U * 1024U * 1024U + 1U, ' ')).ok(),
          "oversize state rejected before replacement");
    Check(store.Load().ok() && store.Load().value() == before_capacity,
          "capacity failure preserves reloadable prior state");
    ::chmod(file.c_str(), 0640);
    Check(!store.Load().ok(), "state group-readable rejected");
    ::chmod(file.c_str(), 0600);
    ::unlink(file.c_str());
    Check(!store.Save("{}").ok(), "missing initialized state refuses recreate");
    std::ofstream original(root / "original.json");
    original << "{}";
    original.close();
    ::chmod((root / "original.json").c_str(), 0600);
    ::symlink((root / "original.json").c_str(), file.c_str());
    Check(!store.Load().ok() && !store.Save("{}").ok(), "state symlink rejected");
    ::unlink(file.c_str());
    Fixture fixture;
    const auto trust_path = (root / "authorized.json").string();
    const nlohmann::json trust = {
        {"version", 1},
        {"keys",
         nlohmann::json::array({{{"key_id", fixture.key_id},
                                 {"spki_der_base64", security::EncodeBase64(fixture.spki)}}})}};
    {
        std::ofstream trust_file(trust_path);
        trust_file << trust.dump();
    }
    ::chmod(trust_path.c_str(), 0640);
    Check(!LoadAuthorizedUsers(trust_path).ok(),
          "production trust rejects user-owned fixture or writable /tmp ancestor");
    ::chmod(trust_path.c_str(), 0660);
    Check(!LoadAuthorizedUsers(trust_path).ok(), "group-writable trust rejected");
    ::chmod(trust_path.c_str(), 0644);
    Check(!LoadAuthorizedUsers(trust_path).ok(), "other-readable trust rejected");
    ::chmod(trust_path.c_str(), 0600);
    {
        auto duplicate = trust;
        duplicate["keys"].push_back(duplicate["keys"][0]);
        std::ofstream trust_file(trust_path);
        trust_file << duplicate.dump();
    }
    Check(!LoadAuthorizedUsers(trust_path).ok(), "duplicate trusted key ID rejected");
    ::unlink(trust_path.c_str());
    ::unlink((root / "original.json").c_str());
    ::rmdir(created);
}
void TestFailSafeStopsAndBounds() {
    Fixture f;
    CommandProcessor p("fixture-device", f.Keys(), f.clock, f.store, 1, 6, 16384, 1);
    Check(p.Open().ok(), "bounded replay opens");
    p.SetStatus(f.Status());
    auto moving = f.Command();
    Check(p.Admit(moving, Channel::Direct).dispatch,"ordinary occupies sole pending slot");
    p.SetDirectOnline(true);
    f.clock.synced = false;
    auto stop = f.Command(true);
    stop.command.ts = "2020-01-01T00:00:00Z";
    stop.command.command_seq = "1";
    f.Sign(stop);
    const auto before = f.store.writes;
    for (unsigned i=0;i<3;++i) {
        const auto a=p.Admit(stop,Channel::Relay);
        Check(a.dispatch && a.estop && a.ack.command_ack().accepted(),
              "old expired signed stop re-dispatches despite NTP/authority/pending gates");
        Check(f.store.writes==before,"stop dispatch has zero pre-dispatch persistence");
    }
    p.NoteStopDispatched(stop);
    Check(nlohmann::json::parse(f.store.data)["keys"][f.key_id]["high_seq"]=="1",
          "old stop cannot lower highwater");
    stop.command.command_seq="500"; f.Sign(stop);
    Check(p.Admit(stop,Channel::Relay).dispatch,"new high stop first dispatches");
    p.NoteStopDispatched(stop);
    const auto high=nlohmann::json::parse(f.store.data);
    Check(high["keys"][f.key_id]["high_seq"]=="500" &&
          high["keys"][f.key_id]["recent"].back()=="500","stop updates ascending highwater after dispatch");
    f.store.fail=true;
    stop.command.command_seq="501"; f.Sign(stop);
    Check(p.Admit(stop,Channel::Relay).dispatch,"stop dispatch survives impending store failure");
    p.NoteStopDispatched(stop);
    Check(!p.Healthy() && p.Admit(stop,Channel::Direct).dispatch,"poisoned store leaves STOP usable");
    Rejected(p,f.Command(),Channel::Direct,"poisoned ordinary stays denied","EINTERNAL");
    auto tampered=stop; tampered.sig="broken";
    Rejected(p,tampered,Channel::Direct,"STOP still requires valid signature","EUNAUTHORIZED");
    auto wrong=stop; wrong.command.device_id="wrong-device";f.Sign(wrong);
    Rejected(p,wrong,Channel::Direct,"STOP still checks device envelope","EINVALID_REQUEST");
    auto malformed=stop;malformed.command.params={{"target_id","extra"}};f.Sign(malformed);
    Rejected(p,malformed,Channel::Direct,"STOP still checks exact params","EINVALID_REQUEST");
    auto targeted=f.Command();targeted.command.command_type="motion.stop";
    targeted.command.params={{"target_id","climb.main"}};targeted.command.ts="2020-01-01T00:00:00Z";f.Sign(targeted);
    const auto target=p.Admit(targeted,Channel::Relay);
    Check(target.dispatch && !target.estop,"targeted STOP bypasses poisoned storage without global estop");
    Fixture bounded;
    CommandProcessor q("fixture-device",bounded.Keys(),bounded.clock,bounded.store,1,6,16384,0);
    Check(q.Open().ok(),"small bounded ledger opens");
    for(unsigned i=0;i<30;++i) {
        q.SetStatus(bounded.Status());
        auto c=bounded.Command();c.command.timeout_ms=1;bounded.Sign(c);
        Check(q.Admit(c,Channel::Direct).dispatch,"expired terminal records pruned");
        Check(q.MarkUnknown(c.command.command_id,ErrorCode::ECommandTimeout).ok(),"terminal persists");
        bounded.clock.wall+=2000;bounded.clock.mono+=2000;
    }
    Check(nlohmann::json::parse(bounded.store.data)["commands"].size()<=1 && bounded.store.data.size()<16384,
          "record count and serialized bytes stay bounded");
    CommandProcessor restart("fixture-device",bounded.Keys(),bounded.clock,bounded.store,1,6,16384,0);
    Check(restart.Open().ok(),"bounded v2 ledger reopens");restart.SetStatus(bounded.Status());
    auto replay=bounded.Command();replay.command.command_seq="1";bounded.Sign(replay);
    Rejected(restart,replay,Channel::Direct,"pruned records retain durable sequence replay rejection","ECOMMAND_REJECTED");
    auto latched=bounded.Status();latched.set_mode("stop_unknown");restart.SetStatus(latched);
    Rejected(restart,bounded.Command(),Channel::Direct,"stop_unknown ordinary ACK rejected","ECOMMAND_REJECTED");
    Fixture capped;
    CommandProcessor cap("fixture-device",capped.Keys(),capped.clock,capped.store,1,6,16384,0);
    Check(cap.Open().ok(),"hard cap opens");cap.SetStatus(capped.Status());
    for(unsigned i=0;i<6;++i) { auto c=capped.Command();Check(cap.Admit(c,Channel::Direct).dispatch,"cap fill");cap.MarkUnknown(c.command.command_id,ErrorCode::EInternal); }
    Rejected(cap,capped.Command(),Channel::Direct,"unexpired cap rejects ordinary safely","EDEVICE_BUSY");
    Check(cap.Healthy() && cap.Admit(capped.Command(true),Channel::Direct).dispatch,"full record ledger still handles stop");
    auto legacy=nlohmann::json::parse(capped.store.data);legacy["version"]=1;
    for(auto& entry:legacy["commands"])entry.erase("expires_us");
    capped.store.data=legacy.dump();
    CommandProcessor migration("fixture-device",capped.Keys(),capped.clock,capped.store,1,6,16384,0);
    Check(migration.Open().ok(),"legacy records migrate to v2 without guessed expiry");
    capped.clock.wall+=1000000000; capped.clock.mono+=1000000000;migration.SetStatus(capped.Status());
    Rejected(migration,capped.Command(),Channel::Direct,"unknown-expiry legacy cap stays conservative","EDEVICE_BUSY");
}
void TestDispatchGuardRevalidation() {
    Fixture f;auto command=f.Command();auto status=f.Status();const auto boot=status.boot_id();
    const auto wall=f.clock.wall,mono=f.clock.mono;
    Check(ValidateOrdinaryDispatch(command.command,status,mono,f.clock,boot).ok(),"fresh durable ordinary dispatch guard");
    f.clock.wall+=10000000;
    Check(ValidateOrdinaryDispatch(command.command,status,mono,f.clock,boot).code()==ErrorCode::ECommandTimeout,
          "post-save wall jump cannot dispatch expired ordinary");
    f.clock.wall=wall;f.clock.synced=false;
    Check(ValidateOrdinaryDispatch(command.command,status,mono,f.clock,boot).code()==ErrorCode::ECommandRejected,
          "post-save clock synchronization loss blocks motion");
    f.clock.synced=true;f.clock.mono+=3000001;
    Check(ValidateOrdinaryDispatch(command.command,status,mono,f.clock,boot).code()==ErrorCode::EDeviceOffline,
          "post-save source age is checked against actual sample");
    f.clock.mono=mono;status.mutable_capabilities()->mutable_targets(0)->set_available(false);
    Check(ValidateOrdinaryDispatch(command.command,status,mono,f.clock,boot).code()==ErrorCode::ECommandRejected,
          "post-save unavailable capability blocks motion");
    status=f.Status();status.mutable_capabilities()->mutable_targets(0)->mutable_ranges(0)->set_max_value("0.1");
    Check(ValidateOrdinaryDispatch(command.command,status,mono,f.clock,boot).code()==ErrorCode::EInvalidRequest,
          "post-save narrowed range revalidates parameters");
    status=f.Status();status.set_boot_id("550e8400-e29b-41d4-a716-446655440001");
    Check(ValidateOrdinaryDispatch(command.command,status,mono,f.clock,boot).code()==ErrorCode::ECommandRejected,
          "post-save RT boot transition invalidates old permission");
}
struct MeasuredStore final : StateStore {
    AtomicFileStore file;
    std::vector<uint64_t> save_us;
    size_t max_size=0;
    explicit MeasuredStore(std::string path):file(std::move(path)) {}
    Result<std::string> Load() override{return file.Load();}
    Status Save(const std::string& bytes) override {
        const auto begin=std::chrono::steady_clock::now();
        const auto result=file.Save(bytes);
        save_us.push_back(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now()-begin).count()));
        max_size=std::max(max_size,bytes.size());
        return result;
    }
};
void BenchmarkReplay() {
    Fixture f;
    std::string pattern="/home/zakiu/km3-artifacts/M7/replay-100k-XXXXXX";
    std::vector<char> name(pattern.begin(),pattern.end());name.push_back(0);
    const auto* dir=::mkdtemp(name.data());
    Check(dir!=nullptr,"benchmark private disk directory");if(!dir)return;
    const auto path=std::string(dir)+"/replay.json";
    Check(AtomicFileStore::Initialize(path).ok(),"benchmark actual atomic file initialized");
    MeasuredStore store(path);
    CommandProcessor p("fixture-device",f.Keys(),f.clock,store,128,1024,1048576,30000);
    Check(p.Open().ok(),"benchmark opens");
    protocol::SignedCommand last;
    size_t max_actual=0,max_records=0;
    for(unsigned i=0;i<100000;++i) {
        p.SetStatus(f.Status());
        auto c=f.Command();c.command.timeout_ms=500;f.Sign(c);
        if(!p.Admit(c,Channel::Direct).dispatch || !p.MarkUnknown(c.command.command_id,ErrorCode::ECommandTimeout)) {
            Check(false,"benchmark command lifecycle");break;
        }
        f.clock.wall+=500000;f.clock.mono+=500000;
        if(i%1000==0 || i==99999) {
            max_actual=std::max(max_actual,static_cast<size_t>(std::filesystem::file_size(path)));
            auto state=nlohmann::json::parse(store.Load().value());
            max_records=std::max(max_records,state["commands"].size());
        }
        last=std::move(c);
    }
    CommandProcessor restart("fixture-device",f.Keys(),f.clock,store);
    Check(restart.Open().ok(),"100k actual file restart opens");restart.SetStatus(f.Status());
    last.command.ts=FormatRfc3339(f.clock.wall);f.Sign(last);
    Rejected(restart,last,Channel::Direct,"100k restart rejects old ordinary sequence","ECOMMAND_REJECTED");
    std::sort(store.save_us.begin(),store.save_us.end());
    auto percentile=[&](size_t n){return store.save_us[(store.save_us.size()-1)*n/100];};
    std::cout<<"REPLAY_BENCH commands=100000 saves="<<store.save_us.size()<<" max_serialized_bytes="<<store.max_size
        <<" max_actual_file_bytes="<<max_actual<<" max_records="<<max_records<<" save_us_p50="<<percentile(50)
        <<" p95="<<percentile(95)<<" p99="<<percentile(99)<<" measured_max="<<store.save_us.back()
        <<" file="<<path<<"\n";
    Check(store.save_us.size()==200001 && store.max_size<=1048576 && max_actual<=1048576 && max_records<=1024,
          "100k count/byte caps and actual save population");
}

void TestV2CommandAdmission() {
    Fixture f;
    auto status = f.Status();
    auto* lift = status.mutable_capabilities()->add_targets();
    lift->set_target_id("lift.main"); lift->set_kind("lift"); lift->set_available(true);
    lift->add_supported_commands(protocol::CMD_SET_LIFT); lift->add_position_units("mm");
    auto* range = lift->add_ranges(); range->set_parameter("position");
    range->set_unit("mm"); range->set_min_value("-10"); range->set_max_value("100");
    auto* relay = status.mutable_capabilities()->add_targets();
    relay->set_target_id("relay.main"); relay->set_kind("relay"); relay->set_available(true);
    relay->add_supported_commands(protocol::CMD_SET_RELAY); relay->add_supported_commands(protocol::CMD_SET_BRUSH);
    relay->add_channels(17); relay->set_deprecated_brush_channel(17);
    auto command = f.Command();
    auto verify = [&](const std::string& type, std::map<std::string,std::string> params, ErrorCode expected) {
        command.command.command_type = type; command.command.params = std::move(params);
        const auto outcome = ValidateOrdinaryDispatch(command.command,status,f.clock.mono,f.clock,status.boot_id(),10000,500);
        Check(outcome.code() == expected, "v2 admission " + type + " " + ToString(expected));
    };
    verify("lift.set_position", {{"target_id","lift.main"},{"position","-2.5"},{"unit","mm"}}, ErrorCode::Ok);
    verify("lift.set_position", {{"target_id","lift.main"},{"position","1"}}, ErrorCode::EInvalidRequest);
    verify("lift.set_position", {{"target_id","lift.main"},{"position_steps","1"}}, ErrorCode::EInvalidRequest);
    verify("lift.set_position", {{"target_id","lift.main"},{"position","1"},{"unit","MM"}}, ErrorCode::EInvalidRequest);
    verify("lift.set_position", {{"target_id","lift.main"},{"position","1"},{"unit","deg"}}, ErrorCode::ECommandRejected);
    verify("lift.set_position", {{"target_id","lift.main"},{"position","nan"},{"unit","mm"}}, ErrorCode::EInvalidRequest);
    verify("lift.set_position", {{"target_id","lift.main"},{"position","101"},{"unit","mm"}}, ErrorCode::EInvalidRequest);
    verify("relay.set_channel", {{"target_id","relay.main"},{"channel","17"},{"enabled","true"}}, ErrorCode::Ok);
    for (const auto* channel : {"0","256","1.5","-1","99999999999999999999999"})
        verify("relay.set_channel", {{"target_id","relay.main"},{"channel",channel},{"enabled","true"}}, ErrorCode::EInvalidRequest);
    verify("relay.set_channel", {{"target_id","relay.main"},{"channel","18"},{"enabled","true"}}, ErrorCode::ECommandRejected);
    verify("relay.set_channel", {{"target_id","relay.main"},{"channel","17"},{"enabled","1"}}, ErrorCode::EInvalidRequest);
    verify("relay.set_channel", {{"target_id","relay.main"},{"channel","17"},{"enabled","true"},{"extra","x"}}, ErrorCode::EInvalidRequest);
    verify("brush.set_enabled", {{"target_id","relay.main"},{"enabled","false"}}, ErrorCode::Ok);
    relay->clear_deprecated_brush_channel();
    verify("brush.set_enabled", {{"target_id","relay.main"},{"enabled","false"}}, ErrorCode::ECommandRejected);
    relay->set_deprecated_brush_channel(18);
    verify("brush.set_enabled", {{"target_id","relay.main"},{"enabled","false"}}, ErrorCode::ECommandRejected);
    CommandProcessor processor("fixture-device",f.Keys(),f.clock,f.store);
    Check(processor.Open().ok() && processor.SetStatus(status), "v2 processor opens");
    auto legacy=f.Command(); legacy.command.command_type="lift.set_position";
    legacy.command.params={{"target_id","lift.main"},{"position_steps","10"}}; f.Sign(legacy);
    const auto rejected=processor.Admit(legacy,Channel::Direct);
    Check(!rejected.dispatch && rejected.ack.command_ack().error_code()=="EINVALID_REQUEST" &&
          rejected.ack.command_ack().message()=="改用 position + unit", "legacy lift gives migration message");
    auto wire=f.Command(); wire.command.command_type="relay.set_channel";
    wire.command.params={{"target_id","relay.main"},{"channel","17"},{"enabled","true"}}; f.Sign(wire);
    const auto encoded=EncodeCommandMessage(wire,f.clock);
    Check(encoded.ok() && encoded.value().command().type()==protocol::CMD_SET_RELAY, "relay encodes wire12");
    if(encoded) {
        const auto decoded=DecodeCommandMessage(encoded.value(),protocol::COMMAND);
        Check(decoded.ok() && decoded.value().command.command_type=="relay.set_channel" &&
              security::VerifyCommand(decoded.value().command,decoded.value().sig,f.Keys()).ok(),
              "relay wire roundtrip preserves valid signature");
    }
}
}  // namespace
int main(int argc, char** argv) {
    if(argc==2 && std::string(argv[1])=="--benchmark-replay") { BenchmarkReplay(); return failures?1:0; }
    TestV2CommandAdmission();
    TestEstopClear();
    TestAdmission();
    TestPersistenceAndResults();
    TestSequenceWindowAndAdapters();
    TestFutureDeadlineBudget();
    TestOrdinaryTimeCaps();
    TestPrivateKeyOwnership();
    TestPendingBudget();
    TestStatusOrdering();
    TestFailSafeStopsAndBounds();
    TestDispatchGuardRevalidation();
    TestRootTrustPolicy();
    TestFileStore();
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
