// 隔离契约测试：只使用 MockCanDevice，不打开真实总线。
// M13 removes only the whole-dictionary gate; per-entry truth remains checked.
#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "../driver/pmp4010_driver.hpp"
#include "km3/hal/mock_devices.hpp"
#include "test_harness.hpp"

using km3::CanBackend;
using km3::ErrorCode;
using km3::MockCanDevice;
using km3::pmp4010::Direction;
using km3::pmp4010::kOdVerified;
using km3::pmp4010::DriverConfig;
using km3::pmp4010::NmtCommand;
using km3::pmp4010::Pmp4010Driver;
namespace od = km3::pmp4010::od;

namespace {

DriverConfig MakeConfig() {
    DriverConfig config;
    config.logical_bus = "can-2";
    // 仅为测试分配的合法地址，不是硬件节点号的默认值。
    for (std::size_t i = 0; i < config.nodes.size(); ++i) {
        config.nodes[i].node_id = static_cast<std::uint8_t>(i + 1);
    }
    return config;
}

struct Fixture {
    MockCanDevice device{"can-2", CanBackend::SocketCan};
    Pmp4010Driver driver{device, MakeConfig()};
};

// 用同一组 API 验证已打开 / 未打开 / 无效节点 / HAL 故障等场景。
// SDO 索引也故意无效：守卫必须在解析或收发任何请求前拒绝调用。

void CheckNoIo(const Fixture& fixture) {
    KM3_CHECK(fixture.device.SentFrames().empty());
    KM3_CHECK_EQ(fixture.device.Stats().tx_frames, std::uint64_t{0});
    KM3_CHECK_EQ(fixture.device.Stats().rx_frames, std::uint64_t{0});
    KM3_CHECK_EQ(fixture.device.Stats().tx_errors, std::uint64_t{0});
    KM3_CHECK_EQ(fixture.driver.Stats().tx_frames, std::uint64_t{0});
    KM3_CHECK_EQ(fixture.driver.Stats().rx_frames, std::uint64_t{0});
    KM3_CHECK_EQ(fixture.driver.Stats().sdo_timeouts, std::uint64_t{0});
    KM3_CHECK_EQ(fixture.driver.Stats().rejected_by_validation, std::uint64_t{0});
}

}  // namespace


KM3_TEST(od_metadata_and_lookup_preserve_verification_status) {
    std::size_t unverified_count = 0;
    std::size_t verified_indices = 0;
    std::size_t verified_metadata = 0;
    for (std::size_t i = 0; i < Pmp4010Driver::OdEntryCount(); ++i) {
        const auto& entry = od::kEntries[i];
        KM3_REQUIRE(entry.key != nullptr);
        KM3_REQUIRE(entry.cite != nullptr);
        KM3_CHECK(entry.key[0] != '\0');
        KM3_CHECK_EQ(entry.verified, entry.status == od::OdStatus::Verified);
        if (entry.verified) {
            KM3_CHECK(entry.cite[0] != '\0');
            // 位定义、标度、协议说明等已核对事实没有可寻址的 index。
            // 核对状态不等于存在对象索引，lookup 必须保留这个区别。
            KM3_CHECK_EQ(od::pmp4010_index(i), entry.index);
            if (entry.index == od::kIndexUnset) {
                ++verified_metadata;
            } else {
                ++verified_indices;
            }
        } else {
            KM3_CHECK_EQ(entry.index, od::kIndexUnset);
            KM3_CHECK_EQ(od::pmp4010_index(i), od::kIndexUnset);
            if (entry.status == od::OdStatus::Unverified) {
                KM3_CHECK(entry.cite[0] == '\0');
            } else {
                KM3_CHECK(entry.status == od::OdStatus::Assumed);
            }
            ++unverified_count;
        }
        for (std::size_t j = i + 1; j < Pmp4010Driver::OdEntryCount(); ++j) {
            KM3_CHECK(std::string(entry.key) != od::kEntries[j].key);
        }
    }
    KM3_CHECK(verified_indices > 0);
    KM3_CHECK(verified_metadata > 0);
    KM3_CHECK_EQ(unverified_count, Pmp4010Driver::UnverifiedOdCount());
    KM3_CHECK_EQ(unverified_count + verified_indices + verified_metadata,
                 Pmp4010Driver::OdEntryCount());
    KM3_CHECK_EQ(od::pmp4010_index(Pmp4010Driver::OdEntryCount()), od::kIndexUnset);
    KM3_CHECK_EQ(od::pmp4010_index(std::numeric_limits<std::size_t>::max()), od::kIndexUnset);
}

KM3_TEST(open_requires_an_open_backend) {
    Fixture fixture;
    KM3_CHECK(fixture.driver.Open().code() == ErrorCode::EDeviceOffline);
    KM3_CHECK(!fixture.driver.IsOpen());
    KM3_REQUIRE(fixture.device.Open().ok());
    KM3_CHECK(fixture.driver.Open().ok());
    KM3_CHECK(fixture.driver.IsOpen());
    CheckNoIo(fixture);
}

KM3_TEST(open_accepts_the_classic_usbcan_backend) {
    MockCanDevice device("usb-can-1", CanBackend::UsbCan);
    KM3_REQUIRE(device.Open().ok());
    auto config = MakeConfig();
    config.logical_bus = "usb-can-1";
    Pmp4010Driver driver(device, config);
    KM3_CHECK(driver.Open().ok());
    KM3_CHECK(driver.IsOpen());
    KM3_CHECK(device.SentFrames().empty());
}

KM3_TEST(open_requires_matching_nonempty_logical_names) {
    MockCanDevice device("can-2", CanBackend::SocketCan);
    KM3_REQUIRE(device.Open().ok());
    for (const std::string name : {"", "can-1"}) {
        auto config = MakeConfig();
        config.logical_bus = name;
        Pmp4010Driver driver(device, config);
        KM3_CHECK(driver.Open().code() == ErrorCode::EInvalidConfig);
        KM3_CHECK(!driver.IsOpen());
    }
    KM3_CHECK(device.SentFrames().empty());
}

KM3_TEST(open_rejects_invalid_and_duplicate_node_addresses) {
    MockCanDevice device("can-2", CanBackend::SocketCan);
    KM3_REQUIRE(device.Open().ok());
    for (const auto address : std::array<std::uint8_t, 3>{0, 128, 255}) {
        for (std::size_t i = 0; i < MakeConfig().nodes.size(); ++i) {
            auto config = MakeConfig();
            config.nodes[i].node_id = address;
            Pmp4010Driver driver(device, config);
            KM3_CHECK(driver.Open().code() == ErrorCode::EInvalidConfig);
            KM3_CHECK(!driver.IsOpen());
        }
    }
    for (std::size_t i = 1; i < MakeConfig().nodes.size(); ++i) {
        auto config = MakeConfig();
        config.nodes[i].node_id = config.nodes[0].node_id;
        Pmp4010Driver driver(device, config);
        KM3_CHECK(driver.Open().code() == ErrorCode::EInvalidConfig);
    }
    KM3_CHECK(device.SentFrames().empty());
}

KM3_TEST(open_accepts_the_highest_node_address) {
    MockCanDevice device("can-2", CanBackend::SocketCan);
    KM3_REQUIRE(device.Open().ok());
    auto config = MakeConfig();
    config.nodes.back().node_id = 127;
    Pmp4010Driver driver(device, config);
    KM3_CHECK(driver.Open().ok());
    KM3_CHECK(driver.IsOpen());
    KM3_CHECK(device.SentFrames().empty());
}

KM3_TEST(open_rechecks_a_backend_closed_by_its_owner) {
    Fixture fixture;
    KM3_REQUIRE(fixture.device.Open().ok());
    KM3_REQUIRE(fixture.driver.Open().ok());
    KM3_CHECK(fixture.driver.Open().ok());
    KM3_REQUIRE(fixture.device.Close().ok());
    KM3_CHECK(!fixture.driver.IsOpen());
    KM3_CHECK(fixture.driver.Open().code() == ErrorCode::EDeviceOffline);
    KM3_REQUIRE(fixture.device.Open().ok());
    KM3_CHECK(!fixture.driver.IsOpen());
    KM3_CHECK(fixture.driver.Open().ok());
    KM3_CHECK(fixture.driver.IsOpen());
    CheckNoIo(fixture);
}

KM3_TEST(close_and_destruction_preserve_the_callers_backend) {
    MockCanDevice device("can-2", CanBackend::SocketCan);
    KM3_REQUIRE(device.Open().ok());
    {
        Pmp4010Driver driver(device, MakeConfig());
        KM3_REQUIRE(driver.Open().ok());
        KM3_CHECK(driver.Close().ok());
        KM3_CHECK(driver.Close().ok());
        KM3_CHECK(!driver.IsOpen());
        KM3_CHECK(device.IsOpen());
        KM3_CHECK(driver.Open().ok());
    }
    KM3_CHECK(device.IsOpen());
    KM3_CHECK(device.SentFrames().empty());
}





KM3_TEST(configuration_is_a_snapshot_without_invented_runtime_parameters) {
    MockCanDevice device("can-2", CanBackend::SocketCan);
    auto config = MakeConfig();
    config.sdo_timeout_ms = 250;
    config.heartbeat_period_ms = 1000;
    Pmp4010Driver driver(device, config);
    config.logical_bus = "can-1";
    config.nodes[0].node_id = 99;
    KM3_CHECK_EQ(driver.LogicalBus(), std::string("can-2"));
    KM3_CHECK_EQ(driver.Config().nodes[0].node_id, std::uint8_t{1});
    KM3_CHECK_EQ(driver.Config().sdo_timeout_ms, std::uint32_t{250});
    KM3_CHECK_EQ(driver.Config().heartbeat_period_ms, std::uint32_t{1000});
    KM3_CHECK_EQ(driver.Config().nodes[0].counts_per_unit, 0.0);
    KM3_CHECK(&driver.Device() == &device);
}


KM3_TEST(partial_od_is_truthful_without_a_global_gate) {
    KM3_CHECK(!kOdVerified);
    KM3_CHECK_EQ(kOdVerified, od::kOdVerified);
    KM3_CHECK(Pmp4010Driver::UnverifiedOdCount() > 0);
    KM3_CHECK(Pmp4010Driver::UnverifiedOdCount() < Pmp4010Driver::OdEntryCount());
}
KM3_TEST(invalid_nodes_still_reject_before_io_and_preserve_output) {
    Fixture fixture;
    KM3_REQUIRE(fixture.device.Open().ok());
    KM3_REQUIRE(fixture.driver.Open().ok());
    for (const auto node : std::array<std::uint8_t,4>{0,99,128,255}) {
        const std::vector<std::uint8_t> expected{1,2,3}; auto output = expected;
        KM3_CHECK_EQ(fixture.driver.Enable(node).code(), ErrorCode::EInvalidRequest);
        KM3_CHECK_EQ(fixture.driver.MoveTo(node,0).code(), ErrorCode::EInvalidRequest);
        KM3_CHECK_EQ(fixture.driver.SdoRead(node,od::kIndexUnset,0,output).code(), ErrorCode::EInvalidRequest);
        KM3_CHECK(output == expected);
    }
    KM3_CHECK(fixture.device.SentFrames().empty());
    KM3_CHECK_EQ(fixture.driver.Stats().rejected_by_od_guard,std::uint64_t{0});
}
KM3_TEST(single_node_configuration_uses_only_the_active_prefix) {
    MockCanDevice device("can-2",CanBackend::SocketCan);
    KM3_REQUIRE(device.Open().ok());
    auto config=MakeConfig(); config.node_count=1; config.nodes[1].node_id=0;
    Pmp4010Driver one(device,config); KM3_CHECK(one.Open().ok());
    config.node_count=0; Pmp4010Driver zero(device,config); KM3_CHECK(!zero.Open().ok());
    config.node_count=5; Pmp4010Driver overflow(device,config); KM3_CHECK(!overflow.Open().ok());
}

KM3_TEST_MAIN()
