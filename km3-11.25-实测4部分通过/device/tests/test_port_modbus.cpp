#include "km3/drivers/modbus_rtu.hpp"
#include "km3/hal/serial_rs485_device.hpp"
#include "port_pty_fixture.hpp"
#include "test_harness.hpp"
using namespace km3;
using namespace km3test::port;
namespace {
SerialConfig Config() {
    SerialConfig c;
    c.baudrate = 9600;
    c.read_timeout_ms = 50;
    c.direction_delay_us = 0;
    return c;
}
}  // namespace
KM3_TEST(register_manual_golden_and_coil_pty) {
    PtyServer peer;
    peer.Start([](const Bytes& q) {
        if (q[1] == 3)
            return Bytes{1, 3, 4, 0, 0, 0, 1, 59, 243};  // L7P manual p394 fixed raw response.
        if (q[1] == 1 || q[1] == 2) {
            Bytes r{1, q[1], 2, 0x55, 1};
            Crc(r);
            return r;
        }
        if (q[1] == 16) {
            Bytes r(q.begin(), q.begin() + 6);
            Crc(r);
            return r;
        }
        return q;
    });
    SerialRs485Device serial("offline", peer.Path(), Rs485Backend::UsbSerial, Config(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    drivers::modbus::Client client(serial, 1);
    auto words = client.ReadHolding(0, 2);
    KM3_REQUIRE(words.ok());
    KM3_CHECK_EQ(words.value().registers, (std::vector<std::uint16_t>{0, 1}));
    KM3_CHECK(client.WriteSingle(1, 1).ok());  // L7P manual p395 fixed request below.
    auto coils = client.ReadCoils(0, 10);
    KM3_REQUIRE(coils.ok());
    KM3_CHECK_EQ(coils.value(), (std::vector<bool>{true, false, true, false, true, false, true,
                                                   false, true, false}));
    KM3_CHECK(client.ReadDiscreteInputs(0, 10).ok());
    KM3_CHECK(client.WriteCoil(9, true).ok());
    KM3_CHECK(client.WriteCoil(9, false).ok());
    KM3_CHECK(client.WriteMultiple(20, {5, 6}).ok());
    const auto requests = peer.Requests();
    KM3_REQUIRE(requests.size() == 7);
    KM3_CHECK_EQ(requests[0], (Bytes{1, 3, 0, 0, 0, 2, 196, 11}));
    KM3_CHECK_EQ(requests[1], (Bytes{1, 6, 0, 1, 0, 1, 25, 202}));
    KM3_CHECK_EQ(requests[4][1], 5);
    KM3_CHECK_EQ(requests[4][4], 255);
    KM3_CHECK_EQ(requests[4][5], 0);
    KM3_CHECK_EQ(requests[5][4], 0);
    KM3_CHECK_EQ(requests[5][5], 0);
    KM3_CHECK(peer.Healthy());
}
KM3_TEST(invalid_ranges_have_zero_tx) {
    PtyServer peer;
    SerialRs485Device serial("offline", peer.Path(), Rs485Backend::UsbSerial, Config(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    drivers::modbus::Client client(serial, 1), broadcast(serial, 0);
    KM3_CHECK(!client.ReadCoils(0, 0).ok());
    KM3_CHECK(!client.ReadDiscreteInputs(65535, 2).ok());
    KM3_CHECK(!client.ReadHolding(0, 126).ok());
    KM3_CHECK(!client.WriteMultiple(65535, {1, 2}).ok());
    KM3_CHECK(!broadcast.WriteCoil(0, true).ok());
    KM3_CHECK_EQ(serial.Stats().tx_transactions, 0U);
}
KM3_TEST(raw_failures_poison_without_retry) {
    for (int fault = 0; fault < 5; ++fault) {
        PtyServer peer;
        peer.Start([fault](const Bytes&) {
            if (fault == 0)
                return Bytes{};
            Bytes response{1, 1, 1, 1};
            if (fault == 2)
                response[0] = 2;
            if (fault == 3)
                response[1] = 2;
            if (fault == 4)
                response[3] = 128;  // Padding bits set on one-bit read.
            Crc(response);
            if (fault == 1)
                response.back() ^= 1;
            return response;
        });
        SerialRs485Device serial("offline", peer.Path(), Rs485Backend::UsbSerial, Config(),
                                 SerialDirectionMode::PseudoTerminal);
        KM3_REQUIRE(serial.Open().ok());
        drivers::modbus::Client client(serial, 1);
        auto response = client.ReadCoils(0, 1);
        KM3_CHECK(!response.ok());
        KM3_CHECK(client.IsPoisoned());
        KM3_CHECK(!client.WriteCoil(0, false).ok());
        KM3_CHECK_EQ(serial.Stats().tx_transactions, 1U);
        if (fault == 0)
            KM3_CHECK_EQ(response.code(), ErrorCode::ECommandTimeout);
        else
            KM3_CHECK_EQ(response.code(), ErrorCode::EVerifyFailed);
    }
}
KM3_TEST(register_exception_rejected_and_write_echo_mismatch_poisoned) {
    PtyServer peer;
    peer.Start([](const Bytes& q) {
        if (q[1] == 3) {
            Bytes r{1, 131, 2};
            Crc(r);
            return r;
        }
        Bytes r(q.begin(), q.begin() + 6);
        r[5] ^= 1;
        Crc(r);
        return r;
    });
    SerialRs485Device serial("offline", peer.Path(), Rs485Backend::UsbSerial, Config(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    drivers::modbus::Client client(serial, 1);
    KM3_CHECK_EQ(client.ReadHolding(0, 1).code(), ErrorCode::ECommandRejected);
    KM3_CHECK(!client.IsPoisoned());
    KM3_CHECK_EQ(client.WriteSingle(1, 1).code(), ErrorCode::EVerifyFailed);
    KM3_CHECK(client.IsPoisoned());
    KM3_CHECK_EQ(serial.Stats().tx_transactions, 2U);
}
KM3_TEST(baud_before_after_host_only_no_parameter_write) {
    for (const auto baud : {9600U, 115200U}) {
        PtyServer peer;
        peer.Start([](const Bytes&) { return Bytes{1, 3, 4, 0, 0, 0, 1, 59, 243}; });
        auto config = Config();
        config.baudrate = baud;
        SerialRs485Device serial("offline", peer.Path(), Rs485Backend::UsbSerial, config,
                                 SerialDirectionMode::PseudoTerminal);
        KM3_REQUIRE(serial.Open().ok());
        KM3_CHECK_EQ(peer.Baud(), baud == 9600 ? B9600 : B115200);
        drivers::modbus::Client client(serial, 1);
        KM3_CHECK(client.ReadHolding(0, 2).ok());
        KM3_REQUIRE(peer.Requests().size() == 1);
        KM3_CHECK_EQ(peer.Requests()[0][1], 3);
    }
}
KM3_TEST_MAIN()
