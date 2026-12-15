#include "km3/drivers/oid_ei08_tamagawa.hpp"
#include "km3/hal/serial_rs485_device.hpp"
#include "test_harness.hpp"

#include <array>
#include <chrono>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <thread>
#include <unistd.h>

using namespace km3;
using namespace km3::drivers::oid_ei08_tamagawa;
using Frame = std::vector<std::uint8_t>;

namespace {

// Prior field frame, recorded on an independent USB/RS485 reader.
const Frame kFieldFrame = {0x1A, 0, 0xE6, 0x55, 1, 0x11, 7, 0, 0, 0, 0xBE};

SerialConfig Line(int timeout_ms = 100) {
    SerialConfig config;
    config.baudrate = 2500000;
    config.read_timeout_ms = timeout_ms;
    return config;
}

class Pty {
public:
    Pty() : master(posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC)) {
        if (master >= 0 && grantpt(master) == 0 && unlockpt(master) == 0) {
            const char* name = ptsname(master);
            if (name) {
                path = name;
            }
        }
    }
    ~Pty() {
        if (master >= 0) {
            close(master);
        }
    }
    int master;
    std::string path;
};

bool RequestIsRead(int peer) {
    pollfd input{peer, POLLIN, 0};
    std::uint8_t request[16]{};
    return poll(&input, 1, 300) == 1 && (input.revents & POLLIN) != 0 &&
           read(peer, request, sizeof(request)) == 1 && request[0] == 0x1A;
}

bool NoRequest(int peer) {
    pollfd input{peer, POLLIN, 0};
    return poll(&input, 1, 0) == 0;
}

}  // namespace

KM3_TEST(literal_field_sample_and_manual_other_variant) {
    const auto sample = DecodePosition(kFieldFrame);
    KM3_REQUIRE(sample.ok());
    KM3_CHECK_EQ(sample.value().single_turn, 87526U);
    KM3_CHECK_EQ(sample.value().multi_turn, 7U);
    KM3_CHECK_EQ(sample.value().total_count, 1005030ULL);
    KM3_CHECK_EQ(sample.value().status_flags, 0U);
    KM3_CHECK_EQ(sample.value().alarm_flags, 0U);
    KM3_CHECK(sample.value().position_healthy);

    // EI08 V1.0 p. 20 literal ID3 frame is 23-bit with a correct XOR, not this model.
    const Frame manual_23_bit = {0x1A, 0, 0x20, 0x33, 0x2C, 0x17, 2, 0, 0, 0, 0x30};
    KM3_CHECK_EQ(DecodePosition(manual_23_bit).code(), ErrorCode::EVerifyFailed);
}

KM3_TEST(unsigned_counter_wrap_edges) {
    const Frame maximum = {0x1A, 0, 0xFF, 0xFF, 1, 0x11, 0xFF, 0xFF, 0, 0, 0x0A};
    const Frame zero = {0x1A, 0, 0, 0, 0, 0x11, 0, 0, 0, 0, 0x0B};
    const auto high = DecodePosition(maximum);
    const auto low = DecodePosition(zero);
    KM3_REQUIRE(high.ok());
    KM3_REQUIRE(low.ok());
    KM3_CHECK_EQ(high.value().single_turn, 131071U);
    KM3_CHECK_EQ(high.value().multi_turn, 65535U);
    KM3_CHECK_EQ(high.value().total_count, 8589934591ULL);
    KM3_CHECK_EQ(low.value().total_count, 0U);
    KM3_CHECK_EQ(high.value().total_count + 1, kCounterModulus);
}

KM3_TEST(reject_length_checksum_and_malformed_fields_even_with_correct_xor) {
    auto invalid = kFieldFrame;
    invalid.pop_back();
    KM3_CHECK_EQ(DecodePosition(invalid).code(), ErrorCode::EVerifyFailed);
    invalid = kFieldFrame;
    invalid.push_back(0);
    KM3_CHECK_EQ(DecodePosition(invalid).code(), ErrorCode::EVerifyFailed);
    invalid = kFieldFrame;
    invalid[10] ^= 1;
    KM3_CHECK_EQ(DecodePosition(invalid).code(), ErrorCode::EVerifyFailed);

    const std::array<std::pair<std::size_t, std::uint8_t>, 6> changes = {
        {{0, 1}, {1, 2}, {4, 3}, {5, 4}, {8, 1}, {9, 8}}};
    for (const auto& change : changes) {
        invalid = kFieldFrame;
        invalid[change.first] ^= change.second;
        invalid[10] ^= change.second;
        KM3_CHECK_EQ(DecodePosition(invalid).code(), ErrorCode::EVerifyFailed);
    }
}

KM3_TEST(all_documented_alarms_remain_valid_but_inhibit_position) {
    const std::array<std::pair<std::size_t, std::uint8_t>, 7> bits = {
        {{1, 0x10}, {1, 0x20}, {9, 0x01}, {9, 0x04}, {9, 0x20}, {9, 0x40}, {9, 0x80}}};
    for (const auto& bit : bits) {
        auto alarm = kFieldFrame;
        alarm[bit.first] ^= bit.second;
        alarm[10] ^= bit.second;
        const auto decoded = DecodePosition(alarm);
        KM3_REQUIRE(decoded.ok());
        KM3_CHECK_EQ(decoded.value().status_flags, alarm[1]);
        KM3_CHECK_EQ(decoded.value().alarm_flags, alarm[9]);
        KM3_CHECK(!decoded.value().position_healthy);
        KM3_CHECK_EQ(decoded.value().total_count, 1005030ULL);
    }
}

KM3_TEST(pty_fragmented_response_and_only_one_literal_read_request) {
    Pty peer;
    KM3_REQUIRE(!peer.path.empty());
    SerialRs485Device port("encoder-test", peer.path, Rs485Backend::UsbSerial, Line(200),
                           SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(port.Open().ok());
    KM3_CHECK_EQ(port.ModbusRead(1, ModbusFunction::ReadHoldingRegisters, 0, 1).code(),
                 ErrorCode::EInvalidRequest);
    KM3_CHECK_EQ(port.ModbusWrite(1, ModbusFunction::WriteSingleRegister, 0, {0}).code(),
                 ErrorCode::EInvalidRequest);
    KM3_CHECK_EQ(port.WriteOnly({0x1A}).code(), ErrorCode::EInvalidRequest);
    KM3_CHECK_EQ(port.Transact({0xBA}, 11).code(), ErrorCode::EInvalidRequest);
    KM3_CHECK_EQ(port.Transact({0x62}, 11).code(), ErrorCode::EInvalidRequest);
    KM3_CHECK_EQ(port.Transact({0xC2}, 11).code(), ErrorCode::EInvalidRequest);
    KM3_CHECK_EQ(port.Transact({0x1A}, 10).code(), ErrorCode::EInvalidRequest);
    KM3_CHECK(NoRequest(peer.master));

    bool request_ok = false;
    std::thread responder([&] {
        request_ok = RequestIsRead(peer.master);
        if (request_ok) {
            write(peer.master, kFieldFrame.data(), 4);
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            write(peer.master, kFieldFrame.data() + 4, 7);
        }
    });
    const auto sample = ReadPosition(port);
    responder.join();
    KM3_CHECK(request_ok);
    KM3_REQUIRE(sample.ok());
    KM3_CHECK_EQ(sample.value().total_count, 1005030ULL);
    KM3_CHECK_EQ(port.Stats().tx_transactions, 1U);
    KM3_CHECK(NoRequest(peer.master));
}

KM3_TEST(pty_rejects_overlength_and_local_echo) {
    for (const bool echo : {false, true}) {
        Pty peer;
        SerialRs485Device port("encoder-test", peer.path, Rs485Backend::UsbSerial, Line(),
                               SerialDirectionMode::PseudoTerminal);
        KM3_REQUIRE(port.Open().ok());
        auto response = kFieldFrame;
        response.insert(echo ? response.begin() : response.end(), 0x1A);
        std::thread responder([&] {
            if (RequestIsRead(peer.master)) {
                write(peer.master, response.data(), response.size());
            }
        });
        const auto sample = ReadPosition(port);
        responder.join();
        KM3_CHECK_EQ(sample.code(), ErrorCode::EVerifyFailed);
        KM3_CHECK(port.IsPoisoned());
        KM3_CHECK_EQ(ReadPosition(port).code(), ErrorCode::ECommandRejected);
        KM3_CHECK_EQ(port.Stats().tx_transactions, 1U);
        KM3_CHECK(NoRequest(peer.master));
    }
}

KM3_TEST(pty_trailing_byte_arrives_after_complete_read) {
    Pty peer;
    SerialRs485Device port("encoder-test", peer.path, Rs485Backend::UsbSerial, Line(),
                           SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(port.Open().ok());
    const auto inject_extra = [](void* context, bool tx, const std::uint8_t*, std::size_t size,
                                 std::uint64_t) noexcept {
        if (!tx && size == kFieldFrame.size()) {
            const std::uint8_t extra = 0x55;
            write(*static_cast<int*>(context), &extra, 1);
        }
    };
    port.SetByteObserver(inject_extra, &peer.master);
    std::thread responder([&] {
        if (RequestIsRead(peer.master)) {
            write(peer.master, kFieldFrame.data(), kFieldFrame.size());
        }
    });
    const auto sample = ReadPosition(port);
    responder.join();
    KM3_CHECK_EQ(sample.code(), ErrorCode::EVerifyFailed);
    KM3_CHECK(port.IsPoisoned());
}

KM3_TEST(pty_timeout_and_late_response_prevent_next_read) {
    Pty peer;
    SerialRs485Device port("encoder-test", peer.path, Rs485Backend::UsbSerial, Line(30),
                           SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(port.Open().ok());
    bool request_ok = false;
    std::thread responder([&] {
        request_ok = RequestIsRead(peer.master);
        if (request_ok) {
            write(peer.master, kFieldFrame.data(), 4);
            std::this_thread::sleep_for(std::chrono::milliseconds(65));
            write(peer.master, kFieldFrame.data() + 4, 7);
        }
    });
    const auto sample = ReadPosition(port);
    responder.join();
    KM3_CHECK(request_ok);
    KM3_CHECK_EQ(sample.code(), ErrorCode::ECommandTimeout);
    KM3_CHECK(port.IsPoisoned());
    KM3_CHECK_EQ(ReadPosition(port).code(), ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(port.Stats().tx_transactions, 1U);
    KM3_CHECK(NoRequest(peer.master));
}

KM3_TEST(pty_unsolicited_input_rejects_before_first_transmit) {
    Pty peer;
    SerialRs485Device port("encoder-test", peer.path, Rs485Backend::UsbSerial, Line(),
                           SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(port.Open().ok());
    KM3_REQUIRE(write(peer.master, kFieldFrame.data(), kFieldFrame.size()) == 11);
    KM3_CHECK_EQ(ReadPosition(port).code(), ErrorCode::EVerifyFailed);
    KM3_CHECK(port.IsPoisoned());
    KM3_CHECK_EQ(port.Stats().tx_transactions, 0U);
    KM3_CHECK(NoRequest(peer.master));
}

KM3_TEST(reject_wrong_line_before_sending) {
    Pty peer;
    auto wrong = Line();
    wrong.baudrate = 9600;
    SerialRs485Device port("encoder-test", peer.path, Rs485Backend::UsbSerial, wrong,
                           SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(port.Open().ok());
    KM3_CHECK_EQ(ReadPosition(port).code(), ErrorCode::EInvalidConfig);
    KM3_CHECK_EQ(port.Stats().tx_transactions, 0U);
    KM3_CHECK(NoRequest(peer.master));
}

KM3_TEST_MAIN()
