// 设备端配置：加载、校验、以及"文档约束变成可执行规则"的验证。
//
// 这些断言的分量比普通单测重：校验规则里有 7 条直接对应现场事故——
// 把日志写进只剩 4.2 GiB 的根分区、漏掉 /api/v1 导致 404、
// 看门狗阈值层级颠倒导致中转通道被误判超时，等等。
// 规则一旦被放松，这里必须失败。
#include <string>
#include <filesystem>
#include <fstream>
#include <cstdlib>
#include <limits>
#include <nlohmann/json.hpp>
#include <type_traits>

#include "km3/config.hpp"
#include "km3/config_snapshot.hpp"
#include "km3/error_code.hpp"
#include "test_harness.hpp"

using km3::DeviceConfig;
using km3::ErrorCode;
using km3::LoadConfigFile;
using km3::LoadConfigText;
using km3::RtParams;
using km3::ValidateConfig;

namespace {

// 一份最小可用配置。各用例在此基础上改一个字段，隔离被测规则。
std::string BaseJson() {
    return R"({
      "device":  { "id": "km3-prod-001", "name": "robot", "model": "km3" },
      "network": {
        "server_url": "wss://api.example.com/api/v1/device/ws",
        "g30_ip": "192.168.1.100", "g30_port": 8888,
        "iface_uplink": "eth0", "iface_g30": "eth1",
        "watchdog_direct_us": 500000, "watchdog_relay_us": 3000000
      },
      "storage": {
        "data_root": "/data",
        "log_retention_days": 30,
        "sensor_data_retention_days": 30,
        "recording_enabled": false
      },
      "bus": {
        "rs485":     [ { "logical": "rs485-1", "device": "/dev/ttyS3", "baudrate": 115200 } ],
        "usb_can":   [ { "logical": "usb-can-1", "iface": "can2", "bitrate": 500000, "protocol": "canfd" } ]
      },
      "motion": { "climb_speed_max_mps": 0.8 },
      "time":   { "require_sync_before_signed_ops": true }
    })";
}

// 按需要替换 BaseJson 中的一段
std::string WithField(const std::string& find, const std::string& replace_with) {
    std::string j = BaseJson();
    const auto pos = j.find(find);
    if (pos == std::string::npos) {
        return j;
    }
    return j.replace(pos, find.size(), replace_with);
}

bool Valid(const std::string& json) {
    auto r = LoadConfigText(json);
    return r.ok() && ValidateConfig(r.value()).ok();
}

}  // namespace

// ===================== 加载 =====================

KM3_TEST(loads_a_valid_config) {
    auto r = LoadConfigText(BaseJson());
    KM3_CHECK(r.ok());
    const DeviceConfig& c = r.value();

    KM3_CHECK_EQ(c.device_id, std::string("km3-prod-001"));
    KM3_CHECK_EQ(c.model, std::string("km3"));
    KM3_CHECK_EQ(c.g30_port, std::uint16_t{8888});
    KM3_CHECK_EQ(c.rt.control_period_us, std::uint64_t{1000});   // 默认 1 kHz
    KM3_CHECK_EQ(c.rt.watchdog_direct_us, std::uint64_t{500000});
    KM3_CHECK_EQ(c.rt.watchdog_relay_us, std::uint64_t{3000000});
    KM3_CHECK(ValidateConfig(c).ok());
}

KM3_TEST(rejects_malformed_json_with_a_specific_code) {
    auto r = LoadConfigText("{ this is not json ");
    KM3_CHECK(!r.ok());
    KM3_CHECK(r.code() == ErrorCode::EInvalidConfig);

    // 顶层不是对象同样拒绝，而不是静默当成空配置
    auto r2 = LoadConfigText("[1, 2, 3]");
    KM3_CHECK(!r2.ok());
    KM3_CHECK(r2.code() == ErrorCode::EInvalidConfig);
}

KM3_TEST(missing_file_is_not_found_not_invalid) {
    auto r = LoadConfigFile("/nonexistent/km3/device.json");
    KM3_CHECK(!r.ok());
    // 区分"文件不存在"与"文件内容非法"：前者是部署问题，后者是配置问题
    KM3_CHECK(r.code() == ErrorCode::ENotFound);
}

KM3_TEST(accepts_can_iface_alias_and_serial_device) {
    // CAN 端点写 "iface"，串口端点写 "device"，两者统一落到 BusEndpoint::device
    auto r = LoadConfigText(BaseJson());
    KM3_CHECK(r.ok());
    KM3_CHECK_EQ(r.value().rs485.size(), std::size_t{1});
    KM3_CHECK_EQ(r.value().rs485[0].device, std::string("/dev/ttyS3"));
    KM3_CHECK_EQ(r.value().usb_can.size(), std::size_t{1});
    KM3_CHECK_EQ(r.value().usb_can[0].device, std::string("can2"));
    KM3_CHECK_EQ(r.value().usb_can[0].protocol, std::string("canfd"));
}

// ===================== 校验规则 =====================

KM3_TEST(rejects_unreplaced_placeholder_device_id) {
    // 出厂模板用 km3-REPLACE-001 占位，必须替换后才能通过。
    // 这条规则是"故意让模板校验失败"，防止带着占位 ID 上现场。
    // 注意 REPLACE 不在环境取值域里，所以它同时也被下面的规则 8 拦下。
    auto r = LoadConfigText(WithField("\"id\": \"km3-prod-001\"", "\"id\": \"km3-REPLACE-001\""));
    KM3_CHECK(r.ok());
    KM3_CHECK(!ValidateConfig(r.value()).ok());
    KM3_CHECK(ValidateConfig(r.value()).code() == ErrorCode::EInvalidConfig);
}

KM3_TEST(rejects_device_id_whose_env_segment_is_not_a_known_environment) {
    // 编号规则 <前缀>-<env>-<seq>，其中 env 必须取自 environments.code
    // （server/migrations/0001_init.sql 的种子：test / demo / prod）。
    // 写错 env 的表现是"设备出现在后台列表里但谁也连不上"——要跨服务器、
    // 管理端、前端三端才能反查，因此在加载期就拦下。
    for (const char* env : {"test", "demo", "prod"}) {
        const std::string j = WithField("\"id\": \"km3-prod-001\"",
                                        std::string("\"id\": \"km3-") + env + "-001\"");
        KM3_CHECK(Valid(j));
    }

    // 未知环境：大小写也不放过（environments.code 是小写）
    for (const char* bad : {"staging", "dev", "production", "TEST", "Prod", "replace"}) {
        const std::string j = WithField("\"id\": \"km3-prod-001\"",
                                        std::string("\"id\": \"km3-") + bad + "-001\"");
        KM3_CHECK(!Valid(j));
    }
}

KM3_TEST(rejects_device_id_with_a_malformed_prefix_or_seq) {
    // 少于三段拆不出 env；空前缀 / 空 seq / 字母 seq 都让编号规则失去意义。
    for (const char* bad : {"km3-001", "km3", "km3-test", "-test-001", "km3--001",
                            "km3-test-", "km3-test-foo", "km3-test-1a"}) {
        const std::string j = WithField("\"id\": \"km3-prod-001\"",
                                        std::string("\"id\": \"") + bad + "\"");
        KM3_CHECK(!Valid(j));
    }

    // 多段前缀也接受：<前缀> 取设备型号时可能自带连字符
    KM3_CHECK(Valid(WithField("\"id\": \"km3-prod-001\"",
                              "\"id\": \"km3-wcr-prod-007\"")));
}

KM3_TEST(shipped_template_must_not_validate_as_is) {
    // 直接读仓库里的模板文件：它**应当**校验失败（含 REPLACE 占位）。
    // 若这条断言开始失败，说明有人放松了规则或替换了模板，需要人工确认。
    //
    // 路径由 CMake 在编译期以绝对路径注入（KM3_REPO_ROOT），
    // 这样无论从哪个目录运行测试，结果都一致 —— 之前用相对路径，
    // 从仓库根跑通过、从构建目录跑失败，属于测试自身依赖环境 CWD 的缺陷。
#ifdef KM3_REPO_ROOT
    const std::string path = std::string(KM3_REPO_ROOT) + "/device/config/device.json";
#else
    const std::string path = "device/config/device.json";   // 未注入时的退化路径
#endif

    auto r = LoadConfigFile(path);
    KM3_CHECK(r.ok());                                   // 语法合法
    KM3_CHECK(!ValidateConfig(r.value()).ok());          // 但语义不达标
}

KM3_TEST(rejects_server_url_without_api_version_prefix) {
    // 真实发生过的缺陷：配置漏掉 /api/v1，连接返回 404。
    auto r = LoadConfigText(
        WithField("wss://api.example.com/api/v1/device/ws",
                  "wss://api.example.com/device/ws"));
    KM3_CHECK(r.ok());
    KM3_CHECK(!ValidateConfig(r.value()).ok());
}

KM3_TEST(rejects_data_root_on_the_root_partition) {
    // 根分区实测仅剩 4.2 GiB。数据目录不允许是 "/" 或挂在 /opt/km3 之下。
    KM3_CHECK(!Valid(WithField("\"data_root\": \"/data\"", "\"data_root\": \"/\"")));
    KM3_CHECK(!Valid(WithField("\"data_root\": \"/data\"", "\"data_root\": \"/opt/km3/data\"")));
    // 相对路径同样拒绝
    KM3_CHECK(!Valid(WithField("\"data_root\": \"/data\"", "\"data_root\": \"data\"")));
    // 正常值仍通过
    KM3_CHECK(Valid(WithField("\"data_root\": \"/data\"", "\"data_root\": \"/srv/km3\"")));
}

KM3_TEST(rejects_recording_root_outside_data_root) {
    // 录像目录必须落在数据盘内，否则会悄悄写到别处（例如根分区）
    const std::string j = WithField(
        "\"recording_enabled\": false",
        "\"recording_enabled\": true, \"recording_root\": \"/var/recordings\"");
    KM3_CHECK(!Valid(j));
}

KM3_TEST(derives_recording_root_when_omitted) {
    auto r = LoadConfigText(BaseJson());
    KM3_CHECK(r.ok());
    // 未配置时应推导为 data_root + "/recordings"，而不是留空
    KM3_CHECK_EQ(r.value().storage.recording_root, std::string("/data/recordings"));
}

KM3_TEST(rejects_inverted_watchdog_thresholds) {
    // 直连阈值必须小于中转阈值。反了会让中转通道永远超时。
    const std::string bad = WithField("\"watchdog_direct_us\": 500000",
                                      "\"watchdog_direct_us\": 5000000");
    KM3_CHECK(!Valid(bad));

    // 相等同样拒绝：两个通道语义不同，不该共用同一阈值
    const std::string same = WithField("\"watchdog_direct_us\": 500000",
                                       "\"watchdog_direct_us\": 3000000");
    KM3_CHECK(!Valid(same));

    KM3_CHECK(Valid(BaseJson()));
}

KM3_TEST(rejects_absurd_control_period) {
    // 100us 以下的周期在 RK3588 上没有意义，属于配置错误而非"更实时"
    const std::string bad = WithField("\"g30_port\": 8888",
                                      "\"g30_port\": 8888, \"control_period_us\": 10");
    KM3_CHECK(!Valid(bad));

    const std::string ok = WithField("\"g30_port\": 8888",
                                     "\"g30_port\": 8888, \"control_period_us\": 2000");
    KM3_CHECK(Valid(ok));
}

KM3_TEST(rejects_inverted_lift_limits) {
    // 行程上下限颠倒会让安全监控的边界判断失去意义
    const std::string bad = WithField(
        "\"motion\": { \"climb_speed_max_mps\": 0.8 }",
        "\"motion\": { \"climb_speed_max_mps\": 0.8, \"lift_position_min_mm\": 900, \"lift_position_max_mm\": 100 }");
    KM3_CHECK(!Valid(bad));
}

KM3_TEST(rejects_duplicate_or_empty_logical_names) {
    // 逻辑名是业务代码识别总线的唯一身份，重复会导致指令发到错误的总线
    const std::string dup = WithField(
        "[ { \"logical\": \"rs485-1\", \"device\": \"/dev/ttyS3\", \"baudrate\": 115200 } ]",
        "[ { \"logical\": \"rs485-1\", \"device\": \"/dev/ttyS3\", \"baudrate\": 115200 },"
        "  { \"logical\": \"rs485-1\", \"device\": \"/dev/ttyS5\", \"baudrate\": 115200 } ]");
    KM3_CHECK(!Valid(dup));

    const std::string empty = WithField(
        "[ { \"logical\": \"rs485-1\", \"device\": \"/dev/ttyS3\", \"baudrate\": 115200 } ]",
        "[ { \"logical\": \"\", \"device\": \"/dev/ttyS3\", \"baudrate\": 115200 } ]");
    KM3_CHECK(!Valid(empty));

    // 同一逻辑名不得跨总线类型重复（rs485 与 usb_can 之间也不允许）
    const std::string cross = WithField(
        "[ { \"logical\": \"usb-can-1\", \"iface\": \"can2\", \"bitrate\": 500000, \"protocol\": \"canfd\" } ]",
        "[ { \"logical\": \"rs485-1\", \"iface\": \"can2\", \"bitrate\": 500000 } ]");
    KM3_CHECK(!Valid(cross));
}

KM3_TEST(direction_mode_defaults_to_kernel_and_rejects_unknown_values) {
    // 缺省是内核 485 状态机：老配置不带这个键，打开行为必须完全不变。
    const auto plain = LoadConfigText(BaseJson());
    KM3_REQUIRE(plain.ok());
    KM3_CHECK(plain.value().rs485[0].direction_mode == km3::SerialDirectionMode::KernelRs485);

    // 只有显式写 transceiver_auto 才换档。
    const std::string auto_mode = WithField(
        "{ \"logical\": \"rs485-1\", \"device\": \"/dev/ttyS3\", \"baudrate\": 115200 }",
        "{ \"logical\": \"rs485-1\", \"device\": \"/dev/ttyS3\", \"baudrate\": 115200,"
        " \"direction_mode\": \"transceiver_auto\" }");
    const auto switched = LoadConfigText(auto_mode);
    KM3_REQUIRE(switched.ok());
    KM3_CHECK(switched.value().rs485[0].direction_mode == km3::SerialDirectionMode::TransceiverAuto);

    // 值写错、类型写错都必须报错，不能静默退化成 kernel——档位选错就是收发卡死。
    for (const char* bad : {"\"kernel_rs485\"", "\"\"", "\"KernelRs485\"", "1", "true"}) {
        const std::string json = WithField(
            "{ \"logical\": \"rs485-1\", \"device\": \"/dev/ttyS3\", \"baudrate\": 115200 }",
            std::string("{ \"logical\": \"rs485-1\", \"device\": \"/dev/ttyS3\", \"baudrate\": 115200,"
                        " \"direction_mode\": ") + bad + " }");
        KM3_CHECK(!LoadConfigText(json).ok());
    }
}

KM3_TEST(direction_mode_on_a_non_serial_endpoint_is_rejected_not_ignored) {
    const auto base = LoadConfigText(BaseJson());
    KM3_REQUIRE(base.ok());
    KM3_CHECK(km3::ValidateDriverConfig(base.value()).ok());
    // 解析层只认值域；"这个字段放在 CAN 端点里没有意义"由驱动配置校验判定。
    const std::string bad = WithField(
        "{ \"logical\": \"usb-can-1\", \"iface\": \"can2\", \"bitrate\": 500000, \"protocol\": \"canfd\" }",
        "{ \"logical\": \"usb-can-1\", \"iface\": \"can2\", \"bitrate\": 500000, \"protocol\": \"canfd\","
        " \"direction_mode\": \"transceiver_auto\" }");
    const auto loaded = LoadConfigText(bad);
    KM3_REQUIRE(loaded.ok());
    KM3_CHECK(!km3::ValidateDriverConfig(loaded.value()).ok());
}

// ===================== 实时快照桥接 =====================

KM3_TEST(rt_params_are_pod_suitable_for_the_snapshot) {
    // RtParams 会被放进 ConfigSnapshot，由实时线程无锁读取。
    // 因此它必须是平凡可拷贝且不含任何会分配内存的成员。
    static_assert(std::is_trivially_copyable<RtParams>::value,
                  "RtParams must be trivially copyable: it goes into the RT snapshot");
    static_assert(std::is_default_constructible<RtParams>::value,
                  "RtParams must be default constructible");

    // 体积可控：实时路径上不该出现大对象拷贝
    KM3_CHECK(sizeof(RtParams) <= 128);

    auto r = LoadConfigText(BaseJson());
    KM3_CHECK(r.ok());
    km3::ConfigSnapshot<RtParams> snap(r.value().rt);
    KM3_CHECK_EQ(snap.Get().control_period_us, std::uint64_t{1000});
    KM3_CHECK_EQ(snap.PublishedCount(), std::uint64_t{0});
}

KM3_TEST(cameras_are_absent_by_default_and_params_not_invented) {
    // 实测中摄像头未接入、参数未定案。默认配置不应凭空造出 6 路 1080p。
    auto r = LoadConfigText(BaseJson());
    KM3_CHECK(r.ok());
    KM3_CHECK_EQ(r.value().cameras.size(), std::size_t{0});
}

// ===================== 结构与取值边界的加固（2026-10-14）=====================
// 以下四组用例对应 config.cpp 的四处修复。它们的共同背景是：配置文件里写错的
// 东西，必须在**加载期**变成一个可报告的错误码，既不能把进程打崩，也不能静默
// 退化成"看起来正常"的配置——后者会让错误滑到现场，以"电机不动"这种最难反查
// 的形式暴露。

KM3_TEST(wrong_typed_section_is_reported_not_crashed) {
  // 段存在但不是对象时，旧实现会让内层 .value() 抛 nlohmann type_error 并
  // SIGABRT（视频段与总线段都实测过）。这与文件顶部"配置文件的错误应由
  // ValidateConfig 统一报告，而不是在解析途中崩掉"的承诺直接矛盾。
  // 现在必须返回一个错误码，而不是终止进程。
  for (const char* bad : {"null", "[]", "\"x\"", "42", "true"}) {
    const std::string j = WithField("\"bus\": {", std::string("\"bus\": ") + bad + ", \"bus_unused\": {");
    auto r = LoadConfigText(j);
    // 只要求"有结果、不崩"，且不允许它被当成合法配置放行
    KM3_CHECK(!(r.ok() && ValidateConfig(r.value()).ok()));
  }

  // video 段在 BaseJson 里不存在，因此注入点选在 time 段之前
  const std::string v = WithField("\"time\":", "\"video\": [], \"time\":");
  auto r = LoadConfigText(v);
  KM3_CHECK(!(r.ok() && ValidateConfig(r.value()).ok()));

  // 正常对象仍通过
  KM3_CHECK(Valid(BaseJson()));
}

KM3_TEST(wrong_typed_bus_subarray_is_reported) {
  // 总线段的子数组类型写错（例如 "can" 写成对象而不是数组），同样必须报错。
  // 静默退化的后果特别隐蔽：变成"零条总线"，而没有总线的配置能通过校验。
  // BaseJson 的 bus 段没有 "can" 子数组，注入点选在 rs485 之前
  const std::string j = WithField(
      "\"rs485\":", "\"can\": { \"unused\": [] }, \"rs485\":");
  auto r = LoadConfigText(j);
  KM3_CHECK(!(r.ok() && ValidateConfig(r.value()).ok()));

  // 子数组类型错写成字符串，同样必须报错
  const std::string j2 = WithField(
      "\"rs485\":", "\"can\": \"oops\", \"rs485\":");
  auto r2 = LoadConfigText(j2);
  KM3_CHECK(!(r2.ok() && ValidateConfig(r2.value()).ok()));
}

KM3_TEST(rejects_recording_root_sharing_a_string_prefix_but_not_a_path) {
  // 规则本意是"录像目录必须位于数据盘之内"，否则会悄悄写到根分区
  // （实测根分区仅剩 4.2 GiB）。旧实现用裸字符串 rfind 做前缀判断，
  // 于是 data_root="/data" 时 "/database_evil" 与 "/dataX" 都被放行——
  // 它们与数据盘只是共享字符串前缀，并不是它的子路径。
  for (const char* evil : {"/database_evil", "/dataX", "/data2", "/data_old"}) {
    const std::string j = WithField(
        "\"recording_enabled\": false",
        std::string("\"recording_enabled\": true, \"recording_root\": \"") + evil + "\"");
    KM3_CHECK(!Valid(j));
  }

  // 真正的子路径仍要通过
  const std::string ok = WithField(
      "\"recording_enabled\": false",
      "\"recording_enabled\": true, \"recording_root\": \"/data/recordings\"");
  KM3_CHECK(Valid(ok));

  // data_root 本身也允许（等价于"整个数据盘"）
  const std::string same = WithField(
      "\"recording_enabled\": false",
      "\"recording_enabled\": true, \"recording_root\": \"/data\"");
  KM3_CHECK(Valid(same));
}

KM3_TEST(rejects_out_of_range_g30_port) {
  // g30_port 读作 uint32 后直接 static_cast<uint16>，65536 会静默变成 0。
  // 端口号是配置里最容易被手抖改错的一项，且没有任何运行时读者兜底。
  KM3_CHECK(!Valid(WithField("\"g30_port\": 8888", "\"g30_port\": 0")));
  KM3_CHECK(!Valid(WithField("\"g30_port\": 8888", "\"g30_port\": 65536")));
  KM3_CHECK(!Valid(WithField("\"g30_port\": 8888", "\"g30_port\": 100000")));

  // 边界内的仍要通过
  KM3_CHECK(Valid(WithField("\"g30_port\": 8888", "\"g30_port\": 1")));
  KM3_CHECK(Valid(WithField("\"g30_port\": 8888", "\"g30_port\": 65535")));
}

KM3_TEST(sync_period_is_defaulted_overridable_and_strictly_validated) {
    const auto defaults = LoadConfigText(BaseJson());
    KM3_REQUIRE(defaults.ok());
    KM3_CHECK_EQ(defaults.value().rt.sync_period_us, 4000u);
    for (const char* good : {"1", "8000", "1000000"}) {
        const auto cfg = LoadConfigText(WithField("\"g30_port\": 8888",
            std::string("\"g30_port\": 8888, \"sync_period_us\": ") + good));
        KM3_REQUIRE(cfg.ok());
        KM3_CHECK(ValidateConfig(cfg.value()).ok());
        KM3_CHECK_EQ(cfg.value().rt.sync_period_us, std::stoull(good));
    }
    for (const char* bad : {"0", "-1", "-18446744073709551616", "1000001", "1.5", "4000.0",
                           "true", "false", "null", "\"4000\"", "[]", "{}", "1e100", "1e1000",
                           "18446744073709551615", "18446744073709551616"}) {
        const auto cfg = LoadConfigText(WithField("\"g30_port\": 8888",
            std::string("\"g30_port\": 8888, \"sync_period_us\": ") + bad));
        KM3_CHECK(!cfg.ok());
        KM3_CHECK(cfg.code() == ErrorCode::EInvalidConfig);
    }
    auto cfg = defaults.value();
    for (auto bad : {std::uint64_t{0}, km3::kMaxSyncPeriodUs + 1, UINT64_MAX}) {
        cfg.rt.sync_period_us = bad;
        KM3_CHECK(ValidateConfig(cfg).code() == ErrorCode::EInvalidConfig);
    }
}

KM3_TEST(socketcan_identity_and_rate_must_not_silently_fall_back) {
    for (const char* bad : {"{\"logical\":\"can-2\",\"iface\":3,\"bitrate\":1000000,\"protocol\":\"canopen\"}",
         "{\"logical\":\"can-2\",\"iface\":\"testcan\",\"bitrate\":-1,\"protocol\":\"canopen\"}",
         "{\"logical\":\"can-2\",\"iface\":\"testcan\",\"bitrate\":1000000.0,\"protocol\":\"canopen\"}",
         "{\"logical\":\"can-2\",\"iface\":\"testcan\",\"device\":\"other\",\"bitrate\":1000000,\"protocol\":\"canopen\"}"}) {
        const auto cfg = LoadConfigText(WithField("\"rs485\":", std::string("\"can\": [") + bad + "], \"rs485\":"));
        KM3_CHECK(!cfg.ok());
    }
}

KM3_TEST(sync_cob_id_is_defaulted_overridable_and_strict) {
    KM3_CHECK_EQ(km3::RtParams{}.sync_cob_id, km3::canopen::wire::COB_SYNC);
    for (const auto* bad : {"0", "-1", "2048", "128.0", "null", "true", "\"128\""}) {
        const auto cfg = km3::LoadConfigText(std::string("{\"network\":{\"sync_cob_id\":") + bad + "}}");
        KM3_CHECK(!cfg.ok());
    }
    const auto cfg = km3::LoadConfigText("{\"network\":{\"sync_cob_id\":129}}");
    KM3_REQUIRE(cfg.ok());
    KM3_CHECK_EQ(cfg.value().rt.sync_cob_id, 129u);
}

// ============ 仓库模板的总线分配（硬件清单 V2，2026-11-04 revision=2）============
// 用户 2026-11-11 更正为一块 USBCANFD-2 的两个物理口；节点号仍不在库存中猜测。
// LYS 专用元数据只存在原始 JSON，不能误称其已接入运行时工厂。
KM3_TEST(shipped_template_bus_allocation_matches_inventory_v2) {
#ifdef KM3_REPO_ROOT
    const std::string path = std::string(KM3_REPO_ROOT) + "/device/config/device.json";
#else
    const std::string path = "device/config/device.json";
#endif
    auto r = LoadConfigFile(path);
    KM3_REQUIRE(r.ok());
    const DeviceConfig& c = r.value();

    // can-2：主板 CAN 第 2 口（内核 can1），经典 CAN 1 Mbps，CANopen。
    // V2 后它挂 5 项（吊点位置电机×1 + 灵足 RS10P×4），不再是 PMP4010×4 + YZ-AIM×4。
    std::size_t can2_count = 0;
    for (const auto& ep : c.can) {
        if (ep.logical != "can-2") {
            continue;
        }
        ++can2_count;
        KM3_CHECK_EQ(ep.device, std::string("can1"));
        KM3_CHECK_EQ(ep.baudrate, std::uint32_t{1000000});
        KM3_CHECK_EQ(ep.protocol, std::string("canopen"));
    }
    KM3_CHECK_EQ(can2_count, std::size_t{1});

    // usb-can-1：物理 1 口，P65MAX-S CAN FD 1M/5M。
    // usb-can-2：同一卡物理 2 口，PMMP4010B CANopen 经典 CAN 1M。
    // 两条是同一卡的逻辑通道，不是主板口，因此必须留在 bus.usb_can[] 里：
    // 混进 bus.can[] 会重演「CAN-x 与内核接口名差一位」那个坑。
    std::size_t usb_can_1 = 0, usb_can_2 = 0;
    for (const auto& ep : c.usb_can) {
        if (ep.logical == "usb-can-1") {
            ++usb_can_1;
            KM3_CHECK_EQ(ep.device, std::string("lys:usb-can-1"));
            KM3_CHECK_EQ(ep.baudrate, std::uint32_t{1000000});
            KM3_CHECK_EQ(ep.protocol, std::string("canfd"));
        } else if (ep.logical == "usb-can-2") {
            ++usb_can_2;
            KM3_CHECK_EQ(ep.device, std::string("lys:usb-can-2"));
            KM3_CHECK_EQ(ep.baudrate, std::uint32_t{1000000});
            KM3_CHECK_EQ(ep.protocol, std::string("canopen"));
        }
    }
    KM3_CHECK_EQ(usb_can_1, std::size_t{1});
    KM3_CHECK_EQ(usb_can_2, std::size_t{1});

    std::ifstream raw_file(path);
    KM3_REQUIRE(raw_file.good());
    const auto raw = nlohmann::json::parse(raw_file);
    const auto& modules = raw.at("bus").at("usb_can");
    KM3_REQUIRE(modules.size() == 2);
    for (const auto& module : modules) {
        KM3_CHECK_EQ(module.at("transport"), "lys");
        KM3_CHECK_EQ(module.at("device_type"), 41);
        KM3_CHECK_EQ(module.at("serial"), "");
    }
    KM3_CHECK_EQ(modules.at(0).at("channel"), 0);
    KM3_CHECK_EQ(modules.at(1).at("channel"), 1);
    KM3_CHECK(modules.at(0).at("channel") != modules.at(1).at("channel"));
    KM3_CHECK_EQ(modules.at(0).at("device_type"), modules.at(1).at("device_type"));
    KM3_CHECK_EQ(modules.at(0).at("serial"), modules.at(1).at("serial"));
    KM3_CHECK_EQ(modules.at(0).at("data_bitrate"), 5000000);
    KM3_CHECK_EQ(modules.at(0).at("brs"), true);

    for (const auto& ep : c.can) {
        KM3_CHECK(ep.logical != "usb-can-2");
    }
}

namespace {
nlohmann::json RuntimeJson() {
    auto j = nlohmann::json::parse(BaseJson());
    j["schema_version"] = 2;
    j["network"]["server_url"] = "";
    j["network"]["listen_address"] = "127.0.0.1";
    j["network"]["direct_allowed_peers"] = {"127.0.0.1"};
    j["network"]["listen_port"] = 30001;
    j["ipc"] = {{"command_endpoint","ipc:///tmp/fixture-command.sock"},{"state_endpoint","ipc:///tmp/fixture-state.sock"},{"video_endpoint","ipc:///tmp/fixture-video.sock"}};
    j["security"] = {{"authorized_users_file","/tmp/fixture-users.json"},{"device_key_file","/tmp/fixture-device.key"},{"replay_state_file","/data/fixture-replay.json"}};
    j["bus"]["mock"] = nlohmann::json::array({{{"logical","fixture.bus"},{"device","software:fixture"},{"protocol","software"}}});
    j["instances"] = nlohmann::json::array({{{"instance_id",1},{"runtime_id","thruster.left"},{"inventory_id","fixture.thruster"},{"model","mock_thruster"},{"bus","fixture.bus"},{"address",1},{"limits",{{"max_percent",80},{"max_climb_speed_mps",1}}},{"max_age_ms",1000},{"stop_policy_approved",true},{"completion_basis","feedback_reached"}}});
    return j;
}
bool RuntimeValid(const nlohmann::json& j) { auto loaded=LoadConfigText(j.dump());return loaded.ok() && km3::ValidateRuntimeConfig(loaded.value()).ok(); }
}
KM3_TEST(runtime_schema_is_explicit_and_no_server_is_required_for_local_a) {
    auto j=RuntimeJson();KM3_CHECK(RuntimeValid(j));
    auto old=LoadConfigText(BaseJson());KM3_REQUIRE(old.ok());KM3_CHECK(!km3::ValidateRuntimeConfig(old.value()).ok());
    j["network"]["server_url"]="ws://fixture.invalid/api/v1/device/ws";KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["network"]["listen_address"]="";KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["network"]["listen_address"]="0.0.0.0";KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["network"]["listen_port"]=0;KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["time"]["require_sync_before_signed_ops"]=false;KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["network"]["sync_enabled"]=true;KM3_CHECK(!RuntimeValid(j));
}
KM3_TEST(runtime_ipc_replay_paths_and_cpu_sets_are_not_ambiguous) {
    auto j=RuntimeJson();j["ipc"]["state_endpoint"]=j["ipc"]["command_endpoint"];KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["ipc"]["command_endpoint"]="tcp://127.0.0.1:30";KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["ipc"]["command_endpoint"]="ipc:///tmp/../fixture.sock";KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["security"]["replay_state_file"]="/database/not-data.json";KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["runtime"]["rt_cpus"]={0};j["runtime"]["boundary_cpus"]={0};KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["runtime"]["rt_priority"]=100;KM3_CHECK(!RuntimeValid(j));
}
KM3_TEST(driver_instance_identity_address_limits_and_shapes_fail_closed) {
    auto j=RuntimeJson();j["instances"].push_back(j["instances"][0]);KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["instances"][0]["instance_id"]=65536;KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["instances"][0]["runtime_id"]="abcdefghijklmnopqrstuvwx";KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["instances"][0].erase("limits");KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["instances"][0]["limits"]["max_percent"]=101;KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["instances"][0]["completion_basis"]="guess_success";KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["instances"][0]["bus"]="absent";KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["instances"]="wrong";KM3_CHECK(!RuntimeValid(j));
}
KM3_TEST(serial_aliases_and_incompatible_serial_fields_are_rejected) {
    auto j=RuntimeJson();auto alias=j["bus"]["rs485"][0];alias["logical"]="other.logical";j["bus"]["rs485"].push_back(alias);KM3_CHECK(!RuntimeValid(j));
    for(int bad:{0,4,9,264}) {j=RuntimeJson();j["bus"]["rs485"][0]["data_bits"]=bad;KM3_CHECK(!RuntimeValid(j));}
    j=RuntimeJson();j["bus"]["rs485"][0]["parity"]="wrong";KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["bus"]["rs485"][0]["read_timeout_ms"]=-1;KM3_CHECK(!RuntimeValid(j));
    char name[]="/tmp/km3-config-alias-XXXXXX";char* directory=mkdtemp(name);KM3_REQUIRE(directory!=nullptr);
    const std::string file=std::string(directory)+"/file";std::ofstream(file).put('x');
    std::filesystem::create_symlink(file,std::string(directory)+"/alias");
    j=RuntimeJson();j["bus"]["rs485"][0]["device"]=file;alias=j["bus"]["rs485"][0];alias["logical"]="other.logical";alias["device"]=std::string(directory)+"/alias";
    j["bus"]["rs485"].push_back(alias);KM3_CHECK(!RuntimeValid(j));std::filesystem::remove_all(directory);
}
KM3_TEST(programmatic_nonfinite_limits_cannot_bypass_configuration_validation) {
    auto loaded=LoadConfigText(RuntimeJson().dump());KM3_REQUIRE(loaded.ok());
    auto c=loaded.value();c.instances[0].limits.max_percent=std::numeric_limits<float>::quiet_NaN();KM3_CHECK(!ValidateConfig(c).ok());
    c=loaded.value();c.rt.climb_speed_max_mps=std::numeric_limits<float>::infinity();KM3_CHECK(!ValidateConfig(c).ok());
}
KM3_TEST(p0_latch_replay_and_log_limits_have_strict_finite_configuration) {
    auto j=RuntimeJson();auto defaults=LoadConfigText(j.dump());KM3_REQUIRE(defaults.ok());
    KM3_CHECK(defaults.value().estop_latch_file==defaults.value().storage.data_root+"/state/estop-latch.json");
    KM3_CHECK_EQ(defaults.value().replay_max_records,std::size_t{1024});
    KM3_CHECK_EQ(defaults.value().replay_max_bytes,std::size_t{1048576});
    for(const auto* key:{"replay_max_records","replay_max_bytes","replay_expiry_skew_ms"}) {
        j=RuntimeJson();j["security"][key]=-1;KM3_CHECK(!RuntimeValid(j));
        j=RuntimeJson();j["security"][key]=1.5;KM3_CHECK(!RuntimeValid(j));
    }
    j=RuntimeJson();j["security"]["replay_max_records"]=5;KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["security"]["replay_max_bytes"]=4095;KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["security"]["estop_latch_file"]="/elsewhere/latch";KM3_CHECK(!RuntimeValid(j));
    for(const auto* key:{"log_max_bytes","log_archive_max_bytes"}) {
        j=RuntimeJson();j["storage"][key]=1048576.5;KM3_CHECK(!RuntimeValid(j));
        j=RuntimeJson();j["storage"][key]="wrong";KM3_CHECK(!RuntimeValid(j));
    }
    j=RuntimeJson();j["storage"]["log_max_bytes"]=4095;KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["storage"]["log_archive_max_bytes"]=4096;KM3_CHECK(!RuntimeValid(j));
    j=RuntimeJson();j["storage"]["log_retention_days"]=0;KM3_CHECK(!RuntimeValid(j));
}
KM3_TEST(command_time_caps_and_direct_peer_configuration_are_strict) {
    auto config = RuntimeJson();
    config["command"] = {{"timeout_max_ms", 1000}, {"future_skew_ms", 0}};
    auto parsed = km3::LoadConfigText(config.dump());
    KM3_REQUIRE(parsed.ok());
    KM3_CHECK_EQ(parsed.value().timeout_max_ms, std::uint32_t{1000});
    KM3_CHECK_EQ(parsed.value().future_skew_ms, std::uint32_t{0});
    KM3_CHECK_EQ(parsed.value().direct_allowed_peers.size(), std::size_t{1});
    KM3_CHECK(RuntimeValid(config));
    for (const auto& bad : {nlohmann::json(-1), nlohmann::json(0), nlohmann::json(1.5),
                            nlohmann::json(true), nlohmann::json("1000"), nlohmann::json(4294967296ULL)}) {
        config = RuntimeJson(); config["command"]["timeout_max_ms"] = bad;
        KM3_CHECK(!RuntimeValid(config));
    }
    for (const auto& bad : {nlohmann::json(-1), nlohmann::json(1.5), nlohmann::json(true),
                            nlohmann::json("1000"), nlohmann::json(4294967296ULL)}) {
        config = RuntimeJson(); config["command"]["future_skew_ms"] = bad;
        KM3_CHECK(!RuntimeValid(config));
    }
    for (const auto& peer : {"0.0.0.0", "255.255.255.255", "224.0.0.1", "::1", "localhost", "127.1", "127.0.0.01", "127.0.0.1/32"}) {
        config = RuntimeJson(); config["network"]["direct_allowed_peers"] = {peer};
        KM3_CHECK(!RuntimeValid(config));
    }
    config = RuntimeJson(); config["network"]["direct_allowed_peers"] = {"127.0.0.1", "127.0.0.1"};
    KM3_CHECK(!RuntimeValid(config));
    config = RuntimeJson(); config["network"]["direct_allowed_peers"] = "127.0.0.1";
    KM3_CHECK(!RuntimeValid(config));
    config = RuntimeJson(); config["network"]["direct_allowed_peers"] = nlohmann::json::array();
    KM3_CHECK(RuntimeValid(config)); // Empty is a valid inactive template; ingress denies all.
    config = RuntimeJson(); config["network"]["direct_takeover_idle_ms"] = 1;
    KM3_CHECK(!RuntimeValid(config));
    config = RuntimeJson(); config["network"]["direct_takeover_idle_ms"] = 30001;
    KM3_CHECK(!RuntimeValid(config));
    config = RuntimeJson(); config["network"]["direct_takeover_idle_ms"] = 15000;
    KM3_CHECK(RuntimeValid(config));
    config = RuntimeJson(); config["runtime"] = nlohmann::json::object();
    parsed = km3::LoadConfigText(config.dump());
    KM3_REQUIRE(parsed.ok());
    KM3_CHECK(parsed.value().runtime.default_rt_priority && parsed.value().runtime.default_rt_cpus);
    KM3_CHECK_EQ(parsed.value().runtime.rt_priority, std::uint32_t{90});
    KM3_CHECK(parsed.value().runtime.rt_cpus == std::vector<int>({4, 5, 6, 7}));
}
namespace {
nlohmann::json LiftModelOptions() {
    return {{"lift", {{"reduction_ratio", 10.0}, {"direction", -1},
        {"mm", {{"range_min", -20.0}, {"range_max", 300.0}, {"tolerance", 0.5}}},
        {"deg", {{"range_min", -180.0}, {"range_max", 180.0}, {"tolerance", 0.1}}}}}};
}
nlohmann::json PressureModelOptions() {
    return {{"pressure", {{"reference", "gauge"}, {"scale", 0.1}, {"range_min", -100000.0}, {"range_max", 50000.0}}}};
}
nlohmann::json RelayModelOptions() {
    return {{"relay", {{"channels", {2, 4, 255}}, {"brush_channel", 4}}}};
}
nlohmann::json WithModelOptions(const nlohmann::json& options) {
    auto config = RuntimeJson(); config["instances"][0]["model_options"] = options;
    // The parser is independent of registry names; Host checks kind/model before HAL.
    config["instances"][0]["model"] = "fixture_model";
    return config;
}
void RejectModelOptions(const nlohmann::json& options) {
    const auto loaded = LoadConfigText(WithModelOptions(options).dump());
    KM3_CHECK(!loaded.ok()); KM3_CHECK(loaded.code() == ErrorCode::EInvalidConfig);
}
}
KM3_TEST(model_options_parse_into_separate_typed_objects_and_preserve_json) {
    auto loaded = LoadConfigText(WithModelOptions(LiftModelOptions()).dump()); KM3_REQUIRE(loaded.ok());
    const auto& instance = loaded.value().instances[0];
    KM3_CHECK(nlohmann::json::parse(instance.model_options_json) == LiftModelOptions());
    KM3_CHECK(instance.lift_options.present && !instance.pressure_options.present && !instance.relay_options.present);
    KM3_CHECK_EQ(instance.lift_options.reduction_ratio, 10.0);
    KM3_CHECK_EQ(instance.lift_options.direction, -1);
    KM3_CHECK(instance.lift_options.mm.present && instance.lift_options.deg.present);
    KM3_CHECK_EQ(instance.lift_options.mm.range_min, -20.0);
    KM3_CHECK_EQ(instance.lift_options.mm.range_max, 300.0);
    KM3_CHECK_EQ(instance.lift_options.mm.tolerance, 0.5);
    KM3_CHECK_EQ(instance.lift_options.deg.range_min, -180.0);
    KM3_CHECK_EQ(instance.lift_options.deg.range_max, 180.0);
    KM3_CHECK_EQ(instance.lift_options.deg.tolerance, 0.1);
    KM3_CHECK(km3::ValidateDriverConfig(loaded.value()).ok());
    auto options = LiftModelOptions(); options["lift"].erase("deg");
    loaded = LoadConfigText(WithModelOptions(options).dump()); KM3_REQUIRE(loaded.ok());
    KM3_CHECK(loaded.value().instances[0].lift_options.mm.present);
    KM3_CHECK(!loaded.value().instances[0].lift_options.deg.present);
    options = LiftModelOptions(); options["lift"].erase("mm");
    KM3_CHECK(LoadConfigText(WithModelOptions(options).dump()).ok());
    for (const auto* reference : {"gauge", "absolute", "differential"}) {
        options = PressureModelOptions(); options["pressure"]["reference"] = reference;
        loaded = LoadConfigText(WithModelOptions(options).dump()); KM3_REQUIRE(loaded.ok());
        KM3_CHECK(loaded.value().instances[0].pressure_options.present);
        KM3_CHECK(loaded.value().instances[0].pressure_options.reference != km3::driver::PressureReference::Unknown);
        KM3_CHECK_EQ(loaded.value().instances[0].pressure_options.scale, 0.1);
        KM3_CHECK_EQ(loaded.value().instances[0].pressure_options.range_min, -100000.0);
        KM3_CHECK_EQ(loaded.value().instances[0].pressure_options.range_max, 50000.0);
    }
    loaded = LoadConfigText(WithModelOptions(RelayModelOptions()).dump()); KM3_REQUIRE(loaded.ok());
    KM3_CHECK(loaded.value().instances[0].relay_options.channels == std::vector<std::uint16_t>({2, 4, 255}));
    KM3_CHECK_EQ(loaded.value().instances[0].relay_options.brush_channel, 4U);
    options = RelayModelOptions(); options["relay"].erase("brush_channel");
    loaded = LoadConfigText(WithModelOptions(options).dump()); KM3_REQUIRE(loaded.ok());
    KM3_CHECK_EQ(loaded.value().instances[0].relay_options.brush_channel, 0U);
    loaded = LoadConfigText(RuntimeJson().dump()); KM3_REQUIRE(loaded.ok());
    KM3_CHECK(loaded.value().instances[0].model_options_json.empty());
    KM3_CHECK(RuntimeValid(WithModelOptions(nlohmann::json::object())));
}
KM3_TEST(model_options_reject_unknown_sections_shapes_keys_and_missing_required_fields) {
    for (const auto& bad : {nlohmann::json(nullptr), nlohmann::json(true), nlohmann::json::array(),
                            nlohmann::json("lift"), nlohmann::json{{"unknown", nlohmann::json::object()}}}) RejectModelOptions(bad);
    auto options = LiftModelOptions(); options["pressure"] = PressureModelOptions()["pressure"]; RejectModelOptions(options);
    for (const auto* key : {"reduction_ratio", "direction"}) {
        options = LiftModelOptions(); options["lift"].erase(key); RejectModelOptions(options);
    }
    options = LiftModelOptions(); options["lift"].erase("mm"); options["lift"].erase("deg"); RejectModelOptions(options);
    options = LiftModelOptions(); options["lift"]["unexpected"] = 1; RejectModelOptions(options);
    options = LiftModelOptions(); options["lift"]["range_min"] = 0; RejectModelOptions(options);
    for (const auto* key : {"range_min", "range_max", "tolerance"}) {
        options = LiftModelOptions(); options["lift"]["mm"].erase(key); RejectModelOptions(options);
    }
    options = LiftModelOptions(); options["lift"]["mm"]["unknown"] = 0; RejectModelOptions(options);
    options = LiftModelOptions(); options["lift"]["deg"] = nullptr; RejectModelOptions(options);
    for (const auto* key : {"reference", "scale", "range_min", "range_max"}) {
        options = PressureModelOptions(); options["pressure"].erase(key); RejectModelOptions(options);
    }
    options = PressureModelOptions(); options["pressure"]["reference"] = "unknown"; RejectModelOptions(options);
    options = PressureModelOptions(); options["pressure"]["reference"] = 1; RejectModelOptions(options);
    options = PressureModelOptions(); options["pressure"]["extra"] = 1; RejectModelOptions(options);
    options = RelayModelOptions(); options["relay"].erase("channels"); RejectModelOptions(options);
    options = RelayModelOptions(); options["relay"]["extra"] = 1; RejectModelOptions(options);
}
KM3_TEST(lift_options_require_finite_positive_ratio_explicit_direction_and_per_unit_ranges) {
    for (const auto& bad : {nlohmann::json(0), nlohmann::json(-1), nlohmann::json(true),
                            nlohmann::json("10"), nlohmann::json(nullptr)}) {
        auto options = LiftModelOptions(); options["lift"]["reduction_ratio"] = bad; RejectModelOptions(options);
    }
    for (const auto& bad : {nlohmann::json(0), nlohmann::json(2), nlohmann::json(-2), nlohmann::json(1.0),
                            nlohmann::json(true), nlohmann::json(UINT64_MAX)}) {
        auto options = LiftModelOptions(); options["lift"]["direction"] = bad; RejectModelOptions(options);
    }
    for (const auto* unit : {"mm", "deg"}) {
        for (double bad : {0.0, -1.0, 1000.0}) {
            auto options = LiftModelOptions(); options["lift"][unit]["tolerance"] = bad; RejectModelOptions(options);
        }
        auto options = LiftModelOptions(); options["lift"][unit]["range_max"] = options["lift"][unit]["range_min"]; RejectModelOptions(options);
        options = LiftModelOptions(); options["lift"][unit]["range_max"] = -1000; RejectModelOptions(options);
        options = LiftModelOptions(); options["lift"][unit]["range_min"] = -1.7e308;
        options["lift"][unit]["range_max"] = 1.7e308; RejectModelOptions(options);
        for (const auto* field : {"range_min", "range_max", "tolerance"}) {
            options = LiftModelOptions(); options["lift"][unit][field] = "1"; RejectModelOptions(options);
        }
    }
    auto options = LiftModelOptions(); options["lift"]["mm"]["tolerance"] = 320.0;
    KM3_CHECK(RuntimeValid(WithModelOptions(options))); // Inclusive width boundary.
}
KM3_TEST(pressure_options_require_positive_scale_ordered_ranges_and_typed_reference) {
    for (const auto& bad : {nlohmann::json(0), nlohmann::json(-1), nlohmann::json(true), nlohmann::json("1")}) {
        auto options = PressureModelOptions(); options["pressure"]["scale"] = bad; RejectModelOptions(options);
    }
    auto options = PressureModelOptions(); options["pressure"]["range_max"] = -100000; RejectModelOptions(options);
    options = PressureModelOptions(); options["pressure"]["range_min"] = -1.7e308;
    options["pressure"]["range_max"] = 1.7e308; RejectModelOptions(options);
    options = PressureModelOptions(); options["pressure"]["range_min"] = nullptr; RejectModelOptions(options);
}
KM3_TEST(relay_options_require_unique_nonzero_integer_channels_and_explicit_alias_membership) {
    for (const auto& bad : {nlohmann::json::array(), nlohmann::json::array({0}), nlohmann::json::array({1, 1}),
                            nlohmann::json::array({-1}), nlohmann::json::array({256}),
                            nlohmann::json::array({1.0}), nlohmann::json::array({true}),
                            nlohmann::json::array({UINT64_MAX}), nlohmann::json("1,2")}) {
        auto options = RelayModelOptions(); options["relay"]["channels"] = bad; RejectModelOptions(options);
    }
    for (const auto& bad : {nlohmann::json(0), nlohmann::json(3), nlohmann::json(-1), nlohmann::json(256),
                            nlohmann::json(4.0), nlohmann::json(true), nlohmann::json(UINT64_MAX)}) {
        auto options = RelayModelOptions(); options["relay"]["brush_channel"] = bad; RejectModelOptions(options);
    }
    auto options = RelayModelOptions(); options["relay"]["channels"] = {1, 255}; options["relay"]["brush_channel"] = 255;
    KM3_CHECK(RuntimeValid(WithModelOptions(options)));
    // nlohmann parses beyond-uint64 integers as float; source type validation must still reject.
    auto text = WithModelOptions(RelayModelOptions()).dump();
    const auto position = text.find("[2,4,255]"); KM3_REQUIRE(position != std::string::npos);
    text.replace(position, 9, "[18446744073709551616]");
    const auto loaded = LoadConfigText(text); KM3_CHECK(!loaded.ok()); KM3_CHECK(loaded.code() == ErrorCode::EInvalidConfig);
}
KM3_TEST(programmatic_model_options_cannot_bypass_nonfinite_enum_and_range_validation) {
    auto loaded = LoadConfigText(WithModelOptions(LiftModelOptions()).dump()); KM3_REQUIRE(loaded.ok());
    auto config = loaded.value(); config.instances[0].lift_options.reduction_ratio = std::numeric_limits<double>::infinity();
    KM3_CHECK(km3::ValidateDriverConfig(config).code() == ErrorCode::EInvalidConfig);
    config = loaded.value(); config.instances[0].lift_options.deg.range_min = std::numeric_limits<double>::quiet_NaN();
    KM3_CHECK(km3::ValidateDriverConfig(config).code() == ErrorCode::EInvalidConfig);
    config = loaded.value(); config.instances[0].lift_options.mm.tolerance = std::numeric_limits<double>::infinity();
    KM3_CHECK(km3::ValidateDriverConfig(config).code() == ErrorCode::EInvalidConfig);
    config = loaded.value(); config.instances[0].pressure_options.present = true;
    KM3_CHECK(km3::ValidateDriverConfig(config).code() == ErrorCode::EInvalidConfig);
    loaded = LoadConfigText(WithModelOptions(PressureModelOptions()).dump()); KM3_REQUIRE(loaded.ok());
    for (auto reference : {km3::driver::PressureReference::Unknown, static_cast<km3::driver::PressureReference>(255)}) {
        config = loaded.value(); config.instances[0].pressure_options.reference = reference;
        KM3_CHECK(km3::ValidateDriverConfig(config).code() == ErrorCode::EInvalidConfig);
    }
    config = loaded.value(); config.instances[0].pressure_options.scale = std::numeric_limits<double>::quiet_NaN();
    KM3_CHECK(km3::ValidateDriverConfig(config).code() == ErrorCode::EInvalidConfig);
    loaded = LoadConfigText(WithModelOptions(RelayModelOptions()).dump()); KM3_REQUIRE(loaded.ok());
    config = loaded.value(); config.instances[0].relay_options.channels = {65535};
    KM3_CHECK(km3::ValidateDriverConfig(config).code() == ErrorCode::EInvalidConfig);
}

namespace {
nlohmann::json M36ConfigJson(bool p65 = false) {
    using J = nlohmann::json;
    J endpoints = J::array();
    for (int ch : {0, 1}) endpoints.push_back({{"logical", ch == 0 ? "lift.b" : "lift.a"},
        {"device", ch == 0 ? "lys:b" : "lys:a"}, {"protocol", ch == 0 ? "canfd" : "canopen"},
        {"transport", "lys"}, {"device_type", 41}, {"channel", ch}, {"serial", "TEST-ONLY-ID"},
        {"bitrate", 1000000}, {"data_bitrate", ch == 0 ? 5000000 : 0}, {"brs", ch == 0},
        {"ownership_directory", "/data/km3/lys-ownership"}});
    if (p65) endpoints[0]["powered_joint_ids"] = {1};
    J runtime = p65 ? J{{"p65", {{"kp", 3.0}, {"kd", 0.3}, {"torque_limit_nm", 2.0}}}}
                       : J{{"pmmp", {{"mm_per_motor_rev", 8.0}, {"speed_mm_s", 2.0},
                           {"acceleration_mm_s2", 3.0}, {"deceleration_mm_s2", 4.0}}}};
    J lift = {{"reduction_ratio", 1.0}, {"direction", 1}, {"runtime", runtime}};
    lift[p65 ? "deg" : "mm"] = {{"range_min", -10.0}, {"range_max", 10.0}, {"tolerance", 0.1}};
    return {{"bus", {{"usb_can", endpoints}}}, {"instances", J::array({{
        {"instance_id", 1}, {"runtime_id", "lift.test"}, {"inventory_id", "test-only"},
        {"model", p65 ? "p65max_s" : "pmp4010"}, {"bus", p65 ? "lift.b" : "lift.a"},
        {"address", 1}, {"max_age_ms", p65 ? 100 : 300},
        {"limits", {{"max_percent", 100}, {"max_climb_speed_mps", 1}}},
        {"model_options", {{"lift", lift}}}}})}};
}
bool M36Valid(const nlohmann::json& j) {
    auto parsed = LoadConfigText(j.dump());
    return parsed.ok() && km3::ValidateDriverConfig(parsed.value()).ok();
}
}
KM3_TEST(m36_valid_runtime_json_is_accepted_before_native_construction) {
    KM3_CHECK(M36Valid(M36ConfigJson()));
    KM3_CHECK(M36Valid(M36ConfigJson(true)));
}
KM3_TEST(m36_duplicate_members_are_rejected_before_dom_last_wins) {
    // Raw text is essential: dump() cannot retain duplicate object members.
    for (const char* raw : {R"({"device":{},"device":{}})", R"({"old":{"x":1,"x":2}})",
                            R"({"bus":{"usb_can":[{"channel":0,"channel":1}]}})"})
        KM3_CHECK(LoadConfigText(raw).code() == ErrorCode::EInvalidConfig);
    KM3_CHECK(LoadConfigText(R"({"old":[{"x":1},{"x":2}]})").ok());
}
KM3_TEST(m36_lys_new_fields_cannot_be_silently_ignored_or_coerced) {
    for (const auto& item : {std::pair<const char*, nlohmann::json>{"transport", "fake"},
            {"device_type", true}, {"channel", 0.0}, {"serial", 12}, {"data_bitrate", -1},
            {"brs", 1}, {"identity_policy", "ordinal"}, {"ownership_directory", 7},
            {"powered_joint_ids", nlohmann::json::array({true})}, {"typo_brs", true}}) {
        auto j = M36ConfigJson(); j.erase("instances");
        j["bus"]["usb_can"][0][item.first] = item.second;
        KM3_CHECK(!M36Valid(j));
    }
}

KM3_TEST(m36_runtime_required_fields_domains_types_and_defaults) {
    using J=nlohmann::json;
    for(bool b:{false,true}) {
        const auto base=M36ConfigJson(b);
        const char* model=b?"p65":"pmmp";
        const auto& params=base["instances"][0]["model_options"]["lift"]["runtime"][model];
        for(auto field=params.begin();field!=params.end();++field) {
            auto j=base;j["instances"][0]["model_options"]["lift"]["runtime"][model].erase(field.key());
            KM3_CHECK(!M36Valid(j));
            for(const auto& bad:{J(0),J(-1),J(true),J("1"),J(nullptr),J::array(),J::object()}) {
                j=base;j["instances"][0]["model_options"]["lift"]["runtime"][model][field.key()]=bad;
                KM3_CHECK(!M36Valid(j));
            }
        }
        for(const char* field:{"enable_policy","allow_initial_disable_probe"}) {
            auto j=base;j["instances"][0]["model_options"]["lift"]["runtime"][field]=1;
            KM3_CHECK(!M36Valid(j));
        }
        for(const auto& bad:{J(nullptr),J(1),J("runtime"),J::array(),J::object()}) {
            auto j=base;j["instances"][0]["model_options"]["lift"]["runtime"]=bad;KM3_CHECK(!M36Valid(j));
        }
        for(const char* bad:{"always","startup","restart",""}) {
            auto j=base;j["instances"][0]["model_options"]["lift"]["runtime"]["enable_policy"]=bad;KM3_CHECK(!M36Valid(j));
        }
        auto j=base;j["instances"][0]["model_options"]["lift"]["runtime"]["allow_initial_disable_probe"]=true;KM3_CHECK(!M36Valid(j));
        j=base;j["instances"][0]["model_options"]["lift"]["runtime"]["enable_policy"]="on_position";KM3_CHECK(M36Valid(j));
        j=base;j["instances"][0]["model_options"]["lift"]["runtime"]["unknown"]=1;KM3_CHECK(!M36Valid(j));
        j=base;j["instances"][0]["model_options"]["lift"]["runtime"][model]["unknown"]=1;KM3_CHECK(!M36Valid(j));
        j=base;j["instances"][0]["model_options"]["lift"]["runtime"][b?"pmmp":"p65"]=J::object();KM3_CHECK(!M36Valid(j));
        for(int bad:{0,b?101:301}) {j=base;j["instances"][0]["max_age_ms"]=bad;KM3_CHECK(!M36Valid(j));}
        for(int good:{1,b?100:300}) {j=base;j["instances"][0]["max_age_ms"]=good;KM3_CHECK(M36Valid(j));}
        for(const auto& bad:{J(0),J(-1),J(b?7:128),J(1.0),J(true),J(UINT64_MAX)}) {
            j=base;j["instances"][0]["address"]=bad;KM3_CHECK(!M36Valid(j));
        }
        for(const char* key:{"sdo_timeout_ms","arrival_timeout_ms"}) {
            if((b && std::string(key)=="sdo_timeout_ms") || (!b && std::string(key)=="arrival_timeout_ms")) continue;
            for(const auto& bad:{J(0),J(-1),J(b?999:51),J(b?600001:51),J(1.0),J(true),J("1"),J(UINT64_MAX)}) {
                j=base;j["instances"][0]["model_options"]["lift"]["runtime"][model][key]=bad;KM3_CHECK(!M36Valid(j));
            }
            for(int good:{b?1000:1,b?600000:50}) {j=base;j["instances"][0]["model_options"]["lift"]["runtime"][model][key]=good;KM3_CHECK(M36Valid(j));}
        }
    }
    auto b=M36ConfigJson(true);
    for(const char* field:{"kp","kd","torque_limit_nm"}) {
        auto j=b;j["instances"][0]["model_options"]["lift"]["runtime"]["p65"][field]=std::string(field)=="kp"?500.001:std::string(field)=="kd"?5.001:100.001;
        KM3_CHECK(!M36Valid(j));
    }
    for(const char* field:{"kp","kd"}) {auto j=b;j["instances"][0]["model_options"]["lift"]["runtime"]["p65"][field]=1e-20;KM3_CHECK(!M36Valid(j));}
    for(double good:{-2.0,0.0,2.0}) {auto j=b;j["instances"][0]["model_options"]["lift"]["runtime"]["p65"]["feedforward_nm"]=good;KM3_CHECK(M36Valid(j));}
    for(const auto& bad:{J(-2.01),J(2.01),J(true),J("0"),J(nullptr)}) {auto j=b;j["instances"][0]["model_options"]["lift"]["runtime"]["p65"]["feedforward_nm"]=bad;KM3_CHECK(!M36Valid(j));}
    for(const char* forbidden:{"speed_deg_s","max_velocity","period_us","reply_timeout_us"}) {auto j=b;j["instances"][0]["model_options"]["lift"]["runtime"]["p65"][forbidden]=1;KM3_CHECK(!M36Valid(j));}
}
KM3_TEST(m36_unit_model_ratio_and_module_binding_are_checked) {
    using J=nlohmann::json;
    for(bool b:{false,true}) {
        const auto base=M36ConfigJson(b);
        for(double bad:{0.5,2.0}) {auto j=base;j["instances"][0]["model_options"]["lift"]["reduction_ratio"]=bad;KM3_CHECK(!M36Valid(j));}
        auto j=base;auto& l=j["instances"][0]["model_options"]["lift"];l[b?"mm":"deg"]=l[b?"deg":"mm"];l.erase(b?"deg":"mm");KM3_CHECK(!M36Valid(j));
        j=base;j["instances"][0]["model_options"]["lift"][b?"mm":"deg"]={{"range_min",-1},{"range_max",1},{"tolerance",0.1}};KM3_CHECK(!M36Valid(j));
        for(const char* bad:{"mock_lift","fixture_model","p65","pmmp"}) {j=base;j["instances"][0]["model"]=bad;KM3_CHECK(!M36Valid(j));}
        j=base;j["instances"][0]["bus"]=b?"lift.a":"lift.b";KM3_CHECK(!M36Valid(j));
        j=base;j["bus"]["usb_can"].erase(b?1:0);KM3_CHECK(!M36Valid(j));
        for(const char* field:{"transport","device_type","channel","ownership_directory"}) {j=base;j["bus"]["usb_can"][b?0:1].erase(field);KM3_CHECK(!M36Valid(j));}
        for(const auto& item:{std::pair<const char*,J>{"device_type",43},{"bitrate",999999},{"serial",""},
                {"ownership_directory","relative"},{"ownership_directory","/"},{"ownership_directory","/data/../tmp"}}) {
            j=base;j["bus"]["usb_can"][b?0:1][item.first]=item.second;KM3_CHECK(!M36Valid(j));
        }
        j=base;j["bus"]["usb_can"][0]["serial"]="OTHER";KM3_CHECK(!M36Valid(j));
        j=base;j["bus"]["usb_can"][1]["ownership_directory"]="/data/other-private";KM3_CHECK(!M36Valid(j));
        j=base;auto ep=j["bus"]["usb_can"][0];ep["logical"]="duplicate.ch";ep["device"]="lys:other";j["bus"]["usb_can"].push_back(ep);KM3_CHECK(!M36Valid(j));
        // device is only a logical description for identified LYS ports.
        j=base;j["bus"]["usb_can"][1]["device"]=j["bus"]["usb_can"][0]["device"];KM3_CHECK(M36Valid(j));
        j=base;for(auto& ep2:j["bus"]["usb_can"]){ep2["serial"]="";ep2["identity_policy"]="fixed_fd2";ep2["physical_port"]="5-1.2";}KM3_CHECK(M36Valid(j));
        for(const char* port:{"","/5-1.2","5/1.2",".",".."}) {auto bad=j;bad["bus"]["usb_can"][0]["physical_port"]=port;KM3_CHECK(!M36Valid(bad));}
    }
    auto base=M36ConfigJson(true);
    for(const auto& bad:{J::array(),J::array({0}),J::array({7}),J::array({1,1}),J::array({1,2}),J::array({1,2,3,4,5}),J::array({1.0}),J::array({true}),J::array({UINT64_MAX})}) {
        auto j=base;j["bus"]["usb_can"][0]["powered_joint_ids"]=bad;KM3_CHECK(!M36Valid(j));
    }
    auto j=base;j["bus"]["usb_can"][0].erase("powered_joint_ids");KM3_CHECK(!M36Valid(j));
    j=base;j["bus"]["usb_can"][1]["powered_joint_ids"]={1};KM3_CHECK(!M36Valid(j));
    for(const auto& item:{std::pair<const char*,J>{"brs",false},{"data_bitrate",0},{"protocol","raw"}}) {j=base;j["bus"]["usb_can"][0][item.first]=item.second;KM3_CHECK(!M36Valid(j));}
    for(const auto& item:{std::pair<const char*,J>{"brs",true},{"data_bitrate",5000000},{"protocol","canfd"}}) {j=base;j["bus"]["usb_can"][1][item.first]=item.second;KM3_CHECK(!M36Valid(j));}
    for(const char* field:{"serial","physical_port","ownership_directory"}) {
        j=base;j["bus"]["usb_can"][0][field]=std::string("a\0b",3);KM3_CHECK(!M36Valid(j));
    }
    for(const char* field:{"serial","physical_port"}) {j=base;j["bus"]["usb_can"][0][field]=std::string(64,'a');KM3_CHECK(!M36Valid(j));}
}
KM3_TEST(m36_raw_overflow_and_nonfinite_programmatic_options_fail_closed) {
    for(const char* token:{"NaN","Infinity","-Infinity","1e1000","18446744073709551616"}) {
        auto text=M36ConfigJson().dump();
        // Add an integer field with raw token, preserving JSON number source type.
        const auto pos=text.find("\"speed_mm_s\":2.0");KM3_REQUIRE(pos!=std::string::npos);
        text.replace(pos,std::string("\"speed_mm_s\":2.0").size(),std::string("\"sdo_timeout_ms\":")+token+",\"speed_mm_s\":2.0");
        KM3_CHECK(!LoadConfigText(text).ok());
    }
    for(bool b:{false,true}) {
        auto loaded=LoadConfigText(M36ConfigJson(b).dump());KM3_REQUIRE(loaded.ok());
        for(double nonfinite:{std::numeric_limits<double>::quiet_NaN(),std::numeric_limits<double>::infinity(),-std::numeric_limits<double>::infinity()}) {
            for(unsigned field=0;field<4U;++field) {
                auto c=loaded.value();auto& r=c.instances[0].lift_options.runtime;
                double* values_a[]{&r.pmmp.mm_per_motor_rev,&r.pmmp.speed_mm_s,&r.pmmp.acceleration_mm_s2,&r.pmmp.deceleration_mm_s2};
                double* values_b[]{&r.p65.kp,&r.p65.kd,&r.p65.torque_limit_nm,&r.p65.feedforward_nm};
                *(b?values_b[field]:values_a[field])=nonfinite;KM3_CHECK(!km3::ValidateDriverConfig(c).ok());
            }
        }
        auto c=loaded.value();c.instances[0].lift_options.runtime.enable_policy=static_cast<km3::LiftEnablePolicy>(255);KM3_CHECK(!km3::ValidateDriverConfig(c).ok());
        c=loaded.value();c.usb_can[0].lys.identity_policy=static_cast<km3::LysIdentityPolicy>(255);KM3_CHECK(!km3::ValidateDriverConfig(c).ok());
        c=loaded.value();c.instances[0].lift_options.runtime.allow_initial_disable_probe=true;KM3_CHECK(!km3::ValidateDriverConfig(c).ok());
        c=loaded.value();c.usb_can[0].lys.channel_present=false;KM3_CHECK(!km3::ValidateDriverConfig(c).ok());
    }
    // M36 four-instance ceiling, distinct valid classic addresses, no ID alias.
    auto j=M36ConfigJson();for(int id=2;id<=5;++id){auto x=j["instances"][0];x["instance_id"]=id;x["runtime_id"]="lift."+std::to_string(id);x["address"]=id;j["instances"].push_back(x);}
    KM3_CHECK(!M36Valid(j));j["instances"].erase(4);KM3_CHECK(M36Valid(j));
}

KM3_TEST(m36_bound_identity_must_be_representable_by_existing_native_provider) {
    for(const auto& serial:{std::string("bad?"),std::string("bad\\"),std::string("bad\""),std::string("bad space"),std::string("测试")}) {
        auto j=M36ConfigJson();for(auto& ep:j["bus"]["usb_can"])ep["serial"]=serial;
        KM3_CHECK(!M36Valid(j));
    }
    for(const char* port:{"foo","0-1","1-0","256-1","1-256","01-1","1-01","1-1.","1--1","1-1.1.1.1.1.1.1.1.1.1.1.1.1.1.1.1.1"}) {
        auto j=M36ConfigJson();for(auto& ep:j["bus"]["usb_can"]){ep["serial"]="";ep["identity_policy"]="fixed_fd2";ep["physical_port"]=port;}
        KM3_CHECK(!M36Valid(j));
    }
}

KM3_TEST(review_fix001_ownership_syntax_matches_native_path_length_and_trailing_slash) {
    auto absolute_path=[](std::size_t bytes){
        std::string path="/data";
        while(path.size()+256<=bytes)path+="/"+std::string(255,'a');
        if(path.size()<bytes)path+="/"+std::string(bytes-path.size()-1,'a');
        return path;
    };
    auto original=LoadConfigText(M36ConfigJson().dump());KM3_REQUIRE(original.ok());
    for(const auto& path:{std::string("/data/km3/lys-ownership/"),absolute_path(4096)}) {
        auto json=M36ConfigJson();for(auto& ep:json["bus"]["usb_can"])ep["ownership_directory"]=path;
        const auto parsed=LoadConfigText(json.dump());KM3_REQUIRE(parsed.ok());
        KM3_CHECK(km3::ValidateDriverConfig(parsed.value()).code()==ErrorCode::EInvalidConfig);
        auto typed=original.value();for(auto& ep:typed.usb_can)ep.lys.ownership_directory=path;
        KM3_CHECK(km3::ValidateDriverConfig(typed).code()==ErrorCode::EInvalidConfig);
    }
    for(const auto& path:{std::string("/a"),std::string("/data/km3/lys-ownership"),absolute_path(4095)}) {
        auto json=M36ConfigJson();for(auto& ep:json["bus"]["usb_can"])ep["ownership_directory"]=path;
        KM3_CHECK(M36Valid(json));
        auto typed=original.value();for(auto& ep:typed.usb_can)ep.lys.ownership_directory=path;
        KM3_CHECK(km3::ValidateDriverConfig(typed).ok());
    }
}
KM3_TEST(item3_raw_throttle_optional_limit_is_typed_bounded_and_default_zero) {
    auto j = RuntimeJson(); auto loaded = LoadConfigText(j.dump()); KM3_REQUIRE(loaded.ok());
    KM3_CHECK_EQ(loaded.value().instances[0].limits.max_raw_throttle, 0U);
    KM3_CHECK(ValidateConfig(loaded.value()).ok());
    for (unsigned limit : {0U, 1U, 8191U}) {
        j = RuntimeJson(); j["instances"][0]["limits"]["max_raw_throttle"] = limit;
        loaded = LoadConfigText(j.dump()); KM3_REQUIRE(loaded.ok());
        KM3_CHECK_EQ(loaded.value().instances[0].limits.max_raw_throttle, limit);
        KM3_CHECK(ValidateConfig(loaded.value()).ok());
    }
    for (const nlohmann::json& bad : {nlohmann::json(true), nlohmann::json(false),
            nlohmann::json(nullptr), nlohmann::json(-1), nlohmann::json(0.5), nlohmann::json(1.0),
            nlohmann::json(8192), nlohmann::json(65535), nlohmann::json(65536),
            nlohmann::json(UINT64_MAX), nlohmann::json("1"), nlohmann::json::array(),
            nlohmann::json::object()}) {
        j = RuntimeJson(); j["instances"][0]["limits"]["max_raw_throttle"] = bad;
        KM3_CHECK(!LoadConfigText(j.dump()).ok());
    }
    // Larger-than-uint64 JSON tokens must be rejected before any narrowing cast.
    for (const char* bad : {"18446744073709551616", "-18446744073709551616", "1e100"}) {
        j = RuntimeJson(); j["instances"][0]["limits"]["max_raw_throttle"] = "overflow_marker";
        auto text = j.dump(); const auto pos = text.find("\"overflow_marker\""); KM3_REQUIRE(pos != std::string::npos);
        text.replace(pos, std::string("\"overflow_marker\"").size(), bad);
        KM3_CHECK(!LoadConfigText(text).ok());
    }
    loaded = LoadConfigText(RuntimeJson().dump()); KM3_REQUIRE(loaded.ok());
    for (std::uint16_t limit : {std::uint16_t{8192}, std::uint16_t{65535}}) {
        auto config = loaded.value(); config.instances[0].limits.max_raw_throttle = limit;
        KM3_CHECK(!km3::ValidateDriverConfig(config).ok());
        KM3_CHECK(!ValidateConfig(config).ok());
    }
}

KM3_TEST_MAIN()
