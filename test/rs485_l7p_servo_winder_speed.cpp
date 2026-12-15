/**
 * @file rs485_l7p_servo_winder_speed.cpp
 * @brief Leadshine L7P 爬绳器收线伺服 Modbus RTU 测试，支持命令行和交互菜单。
 * @hardware Leadshine L7P 伺服驱动器；默认 /dev/ttyUSB0，9600，8N1，站号2，可用参数覆盖
 * @note 编译：g++ -std=c++17 -Wall -Wextra -Wpedantic -O2 rs485_l7p_servo_winder_speed.cpp -o l7p_winder
 */
// 寄存器与数据格式来自 L7P 用户手册 V1.4；切换 8N1 或站号后需给驱动器断电重启。
// 抱闸 CN1：3=DO3+/BRK-OFF+，2=DO3-/BRK-OFF-，需独立24V与中间继电器，不能直接接 DO 输出。
//./l7p_winder fwd /dev/ttyUSB0 9600 2 8N1 30
//./l7p_winder rev /dev/ttyS9 9600 2 8N1 30

#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <limits>
#include <string>
#include <sys/select.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace reg {
constexpr uint16_t P00_01_CONTROL_MODE = 0x0003;  // 1 = speed; restart required
constexpr uint16_t P00_25_AUX = 0x0033;           // 0x2211 = save parameters
constexpr uint16_t P00_26_VIRTUAL_IO = 0x0035;    // bit0..7 XOR physical DI1..8

constexpr uint16_t P03_00_SPEED_SOURCE = 0x0301;  // 1 = internal speeds 1..8
constexpr uint16_t P03_01_DIRECTION = 0x0303;     // 0 = sign of speed value
constexpr uint16_t P03_04_SPEED_1 = 0x0309;       // signed rpm, -10000..10000
constexpr uint16_t P03_12_ACCEL = 0x0319;         // ms / 1000 rpm
constexpr uint16_t P03_13_DECEL = 0x031B;         // ms / 1000 rpm

constexpr uint16_t P04_00_DI1_FUNCTION = 0x0401;  // DI addresses advance by 2
constexpr uint16_t P04_12_DO3_FUNCTION = 0x0419;  // 0x03 = BRK-OFF
constexpr uint16_t P04_38_BRAKE_RELEASE_WAIT = 0x044D;  // ms

constexpr uint16_t P05_29_SERIAL_MODE = 0x053B;   // factory 5 = 8N2
constexpr uint16_t P05_30_BAUD = 0x053D;          // factory 4 = 38400
constexpr uint16_t P05_31_ID = 0x053F;            // 0..127; use 1..127

constexpr uint16_t P0B_03_ALARM = 0x0B03;
constexpr uint16_t P0B_04_NO_ROTATE_REASON = 0x0B04;
constexpr uint16_t P0B_05_RUN_STATE = 0x0B05;
constexpr uint16_t P0B_11_INPUT_IO_STATE = 0x0B11;
constexpr uint16_t P0B_12_PHYSICAL_DO = 0x0B12;
constexpr uint16_t P0B_24_POSITION_ENCODER = 0x0B1C; // 32-bit, high word first
constexpr uint16_t P0B_35_SPEED_FILTERED = 0x0B2C;   // 32-bit, 0.1 rpm
constexpr uint16_t P0B_36_TORQUE = 0x0B2E;           // signed, 0.1%
}

namespace value {
constexpr uint16_t CONTROL_MODE_SPEED = 1;
constexpr uint16_t SPEED_SOURCE_INTERNAL = 1;
constexpr uint16_t DIRECTION_FROM_SPEED_SIGN = 0;
constexpr uint16_t SAVE_ALL_PARAMETERS = 0x2211;
constexpr uint8_t DI_FUNCTION_SRV_ON = 0x03;
constexpr uint8_t DO_FUNCTION_BRK_OFF = 0x03;
}

static bool parse_long(const char* text, long& value_out) {
    if (text == nullptr || *text == '\0') return false;
    char* end = nullptr;
    errno = 0;
    const long value = std::strtol(text, &end, 0);
    if (errno != 0 || end == text || *end != '\0') return false;
    value_out = value;
    return true;
}

static int32_t join_s32_high_first(uint16_t high, uint16_t low) {
    const uint32_t raw = (static_cast<uint32_t>(high) << 16) | low;
    return static_cast<int32_t>(raw);
}

static void sleep_ms(int milliseconds) {
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
}

enum class SerialFormat {
    EightNOne,
    EightNTwo,
};

static bool parse_serial_format(const char* text, SerialFormat& format_out) {
    if (text == nullptr) return false;
    const std::string value(text);
    if (value == "8N1" || value == "8n1") {
        format_out = SerialFormat::EightNOne;
        return true;
    }
    if (value == "8N2" || value == "8n2") {
        format_out = SerialFormat::EightNTwo;
        return true;
    }
    return false;
}

class L7PWinder {
public:
    L7PWinder(std::string port, int baud, uint8_t id, SerialFormat serial_format)
        : port_(std::move(port)), baud_(baud), id_(id),
          serial_format_(serial_format) {}

    ~L7PWinder() {
        if (fd_ >= 0) ::close(fd_);
    }

    bool open_port() {
        fd_ = ::open(port_.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
        if (fd_ < 0) {
            std::cerr << "Failed to open serial port " << port_ << ": "
                      << std::strerror(errno) << "\n";
            return false;
        }
        return configure_serial();
    }

    bool setup() {
        // Make the selected internal speed zero before touching the enable input.
        if (!write_signed16(reg::P03_04_SPEED_1, 0)) return false;

        int srv_di = -1;
        bool normally_closed = false;
        if (!find_srv_on_di(srv_di, normally_closed)) return false;
        if (srv_di < 0) {
            std::cout << "No SRV-ON input was assigned; assigning DI5 (P04.04).\n";
            if (!write_reg(static_cast<uint16_t>(reg::P04_00_DI1_FUNCTION + 2 * 4),
                           value::DI_FUNCTION_SRV_ON)) {
                return false;
            }
            srv_di = 4;
            normally_closed = false;
        }

        // SRV-ON must be normally open. With a normally-closed assignment
        // (0x83), the drive interprets the reset IO state as enabled after each
        // power-up and releases the brake before any fwd/rev command arrives.
        if (normally_closed) {
            const uint16_t address = static_cast<uint16_t>(
                reg::P04_00_DI1_FUNCTION + 2 * srv_di);
            std::cout << "SRV-ON is normally closed; changing DI"
                      << (srv_di + 1) << " from 0x83 to 0x03 (normally open).\n";
            if (!write_reg(address, value::DI_FUNCTION_SRV_ON)) return false;
            normally_closed = false;
        }
        if (!set_di_function_active(srv_di, normally_closed, false)) return false;

        // DO3 is the L7P factory brake output and CN1 pins 3/2 are wired for it.
        if (!write_reg(reg::P04_12_DO3_FUNCTION, value::DO_FUNCTION_BRK_OFF) ||
            !write_reg(reg::P00_01_CONTROL_MODE, value::CONTROL_MODE_SPEED) ||
            !write_reg(reg::P03_00_SPEED_SOURCE, value::SPEED_SOURCE_INTERNAL) ||
            !write_reg(reg::P03_01_DIRECTION, value::DIRECTION_FROM_SPEED_SIGN) ||
            !write_reg(reg::P03_12_ACCEL, 100) ||
            !write_reg(reg::P03_13_DECEL, 1) ||
            !write_reg(reg::P00_25_AUX, value::SAVE_ALL_PARAMETERS)) {
            return false;
        }

        std::cout
            << "Setup written: speed mode, signed internal speed, accel=100 and "
               "decel=1 ms/1000rpm, DO3=BRK-OFF, servo disabled.\n"
            << "IMPORTANT: power-cycle the L7P now; P00.01 speed mode only takes "
               "effect after restart.\n";
        return true;
    }

    bool run(int rpm) {
        if (rpm == 0 || rpm < -10000 || rpm > 10000) {
            std::cerr << "Speed must be -10000..-1 or 1..10000 rpm.\n";
            return false;
        }

        uint16_t mode = 0;
        uint16_t source = 0;
        uint16_t alarm = 0;
        uint16_t run_state = 0;
        if (!read_reg(reg::P00_01_CONTROL_MODE, mode) ||
            !read_reg(reg::P03_00_SPEED_SOURCE, source) ||
            !read_reg(reg::P0B_03_ALARM, alarm) ||
            !read_reg(reg::P0B_05_RUN_STATE, run_state)) {
            return false;
        }
        if (mode != value::CONTROL_MODE_SPEED ||
            source != value::SPEED_SOURCE_INTERNAL) {
            std::cerr << "Drive is not configured for internal speed control. Run setup "
                         "and power-cycle the drive first.\n";
            return false;
        }
        if (alarm != 0 || (run_state & 0x0004U) != 0) {
            std::cerr << "Drive has an alarm: 0x" << std::hex << alarm << std::dec
                      << ". Clear the fault before enabling.\n";
            return false;
        }
        if ((run_state & 0x0001U) == 0) {
            std::cerr << "Drive is not ready (P0B.05.RDY=0).\n";
            return false;
        }

        int srv_di = -1;
        bool normally_closed = false;
        if (!find_srv_on_di(srv_di, normally_closed) || srv_di < 0) {
            std::cerr << "No DI is assigned to SRV-ON. Run setup first.\n";
            return false;
        }

        // Zero before enabling prevents an old retained command from starting motion.
        if (!write_signed16(reg::P03_04_SPEED_1, 0) ||
            !set_di_function_active(srv_di, normally_closed, true)) {
            return false;
        }

        uint16_t brake_wait_ms = 0;
        if (!read_reg(reg::P04_38_BRAKE_RELEASE_WAIT, brake_wait_ms)) {
            set_di_function_active(srv_di, normally_closed, false);
            return false;
        }
        sleep_ms(static_cast<int>(brake_wait_ms) + 10);

        if (!write_signed16(reg::P03_04_SPEED_1, static_cast<int16_t>(rpm))) {
            set_di_function_active(srv_di, normally_closed, false);
            return false;
        }
        std::cout << (rpm > 0 ? "Forward" : "Reverse") << " running at "
                  << std::abs(rpm) << " rpm; send stop to stop motion.\n";
        return true;
    }

    bool stop(int32_t counts_per_rev) {
        bool ok = write_signed16(reg::P03_04_SPEED_1, 0);

        // Wait up to 3 seconds for the commanded deceleration, but always disable.
        bool stopped = false;
        for (int elapsed = 0; elapsed <= 3000; elapsed += 20) {
            int32_t speed_tenth_rpm = 0;
            if (!read_s32(reg::P0B_35_SPEED_FILTERED, speed_tenth_rpm)) {
                ok = false;
                break;
            }
            if (std::abs(static_cast<int64_t>(speed_tenth_rpm)) <= 10) {
                stopped = true;
                break;
            }
            sleep_ms(20);
        }
        if (!stopped) {
            std::cerr << "Warning: speed did not fall below 1 rpm before disable.\n";
        }
        ok = disable() && ok;
        sleep_ms(50);
        return status(counts_per_rev) && ok;
    }

    bool disable() {
        // Remove the speed command before changing the enable state.
        bool ok = write_signed16(reg::P03_04_SPEED_1, 0);
        int srv_di = -1;
        bool normally_closed = false;
        if (!find_srv_on_di(srv_di, normally_closed) || srv_di < 0) {
            std::cerr << "Cannot disable over RS485: no DI is assigned to SRV-ON.\n";
            return false;
        }
        ok = set_di_function_active(srv_di, normally_closed, false) && ok;
        ok = wait_for_disabled_and_brake_closed(2500) && ok;
        if (ok) std::cout << "Servo disabled; BRK-OFF is closed.\n";
        return ok;
    }

    bool status(int32_t counts_per_rev) {
        int32_t speed_tenth_rpm = 0;
        int32_t position_counts = 0;
        uint16_t alarm = 0;
        uint16_t reason = 0;
        uint16_t state = 0;
        uint16_t input_io_state = 0;
        uint16_t virtual_io = 0;
        uint16_t physical_do = 0;
        uint16_t torque_raw = 0;
        if (!read_s32(reg::P0B_35_SPEED_FILTERED, speed_tenth_rpm) ||
            !read_s32(reg::P0B_24_POSITION_ENCODER, position_counts) ||
            !read_reg(reg::P0B_03_ALARM, alarm) ||
            !read_reg(reg::P0B_04_NO_ROTATE_REASON, reason) ||
            !read_reg(reg::P0B_05_RUN_STATE, state) ||
            !read_reg(reg::P0B_11_INPUT_IO_STATE, input_io_state) ||
            !read_reg(reg::P00_26_VIRTUAL_IO, virtual_io) ||
            !read_reg(reg::P0B_12_PHYSICAL_DO, physical_do) ||
            !read_reg(reg::P0B_36_TORQUE, torque_raw)) {
            return false;
        }

        const double speed_rpm = speed_tenth_rpm / 10.0;
        const double torque_percent = static_cast<int16_t>(torque_raw) / 10.0;
        std::cout << std::fixed << std::setprecision(1)
                  << "speed_rpm=" << speed_rpm
                  << " torque_percent=" << torque_percent
                  << " position_encoder_counts=" << position_counts;
        if (counts_per_rev > 0) {
            std::cout << std::setprecision(4)
                      << " turns=" << static_cast<double>(position_counts) /
                                         static_cast<double>(counts_per_rev);
        }
        std::cout << std::hex << std::uppercase << std::setfill('0')
                  << " alarm=0x" << std::setw(4) << alarm
                  << " run_state=0x" << std::setw(4) << state
                  << " no_rotate_reason=0x" << std::setw(4) << reason
                  << " input_io_state=0x" << std::setw(2)
                  << (input_io_state & 0xFFU)
                  << " virtual_io=0x" << std::setw(2) << (virtual_io & 0xFFU)
                  << " physical_do=0x" << std::setw(2) << (physical_do & 0xFFU)
                  << std::dec << std::nouppercase << std::setfill(' ') << "\n";
        return true;
    }

    bool read_id() {
        uint16_t id = 0;
        uint16_t serial_mode = 0;
        uint16_t baud_code = 0;
        if (!read_reg(reg::P05_31_ID, id) ||
            !read_reg(reg::P05_29_SERIAL_MODE, serial_mode) ||
            !read_reg(reg::P05_30_BAUD, baud_code)) {
            return false;
        }
        std::cout << "L7P communication: id=" << id
                  << " serial_mode_code=" << serial_mode
                  << " baud_code=" << baud_code << "\n";
        return true;
    }

    bool set_id(int new_id) {
        if (new_id < 1 || new_id > 127) {
            std::cerr << "L7P slave ID must be 1..127 for addressed communication.\n";
            return false;
        }
        if (!write_reg(reg::P05_31_ID, static_cast<uint16_t>(new_id)) ||
            !write_reg(reg::P00_25_AUX, value::SAVE_ALL_PARAMETERS)) {
            return false;
        }
        std::cout << "New ID " << new_id
                  << " saved. Power-cycle the drive, then use the new ID.\n";
        return true;
    }

    bool set_serial_format(SerialFormat new_format) {
        uint16_t run_state = 0;
        if (!read_reg(reg::P0B_05_RUN_STATE, run_state)) return false;
        if ((run_state & 0x0002U) != 0) {
            std::cerr << "Stop/disable the servo before changing its serial format.\n";
            return false;
        }

        const uint16_t mode = new_format == SerialFormat::EightNOne ? 4U : 5U;
        if (!write_reg(reg::P05_29_SERIAL_MODE, mode) ||
            !write_reg(reg::P00_25_AUX, value::SAVE_ALL_PARAMETERS)) {
            return false;
        }
        const char* name = new_format == SerialFormat::EightNOne ? "8N1" : "8N2";
        std::cout << "Serial format " << name
                  << " saved in P05.29. Power-cycle the drive to activate it.\n"
                  << "After restart, pass " << name
                  << " immediately after the slave ID in every command.\n";
        return true;
    }

private:
    std::string port_;
    int baud_;
    uint8_t id_;
    SerialFormat serial_format_;
    int fd_ = -1;

    bool configure_serial() {
        termios tio {};
        if (tcgetattr(fd_, &tio) != 0) {
            std::cerr << "tcgetattr failed: " << std::strerror(errno) << "\n";
            return false;
        }

        speed_t speed = B38400;
        switch (baud_) {
            case 2400: speed = B2400; break;
            case 4800: speed = B4800; break;
            case 9600: speed = B9600; break;
            case 19200: speed = B19200; break;
            case 38400: speed = B38400; break;
            case 57600: speed = B57600; break;
            case 115200: speed = B115200; break;
            default:
                std::cerr << "Unsupported baud rate: " << baud_ << "\n";
                return false;
        }

        cfsetispeed(&tio, speed);
        cfsetospeed(&tio, speed);
        tio.c_cflag &= ~CSIZE;
        tio.c_cflag |= CS8;
        tio.c_cflag &= ~PARENB;
        if (serial_format_ == SerialFormat::EightNTwo) {
            tio.c_cflag |= CSTOPB;   // P05.29=5
        } else {
            tio.c_cflag &= ~CSTOPB;  // P05.29=4
        }
        tio.c_cflag &= ~CRTSCTS;
        tio.c_cflag |= CREAD | CLOCAL;
        tio.c_lflag &= ~(ICANON | ECHO | ECHOE | ISIG);
        tio.c_iflag &= ~(IXON | IXOFF | IXANY);
        tio.c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP |
                         INLCR | IGNCR | ICRNL);
        tio.c_oflag &= ~OPOST;
        tio.c_cc[VMIN] = 0;
        tio.c_cc[VTIME] = 0;

        if (tcsetattr(fd_, TCSANOW, &tio) != 0) {
            std::cerr << "tcsetattr failed: " << std::strerror(errno) << "\n";
            return false;
        }
        tcflush(fd_, TCIOFLUSH);
        return true;
    }

    bool find_srv_on_di(int& di_index, bool& normally_closed) {
        di_index = -1;
        normally_closed = false;
        for (int index = 0; index < 8; ++index) {
            uint16_t function = 0;
            const uint16_t address = static_cast<uint16_t>(
                reg::P04_00_DI1_FUNCTION + 2 * index);
            if (!read_reg(address, function)) return false;
            if ((function & 0x7FU) == value::DI_FUNCTION_SRV_ON) {
                if (di_index >= 0) {
                    std::cerr << "SRV-ON is assigned to more than one DI. Fix the "
                                 "P04.00..P04.07 configuration.\n";
                    return false;
                }
                di_index = index;
                normally_closed = (function & 0x80U) != 0;
            }
        }
        return true;
    }

    bool set_di_function_active(int di_index, bool normally_closed, bool active) {
        if (di_index < 0 || di_index > 7) return false;
        // L7P test result: P00.26 is an assignment mask, not a toggle command.
        // Rewriting 0x0010 keeps DI5 ON; it does not turn DI5 back OFF. This
        // program owns the virtual IO mask, so run writes the SRV-ON bit and
        // stop/disable writes zero. setup normalizes SRV-ON to normally open,
        // but retain the normally-closed calculation for diagnostics/safety.
        const bool virtual_bit = normally_closed ? !active : active;
        const uint16_t virtual_mask = virtual_bit
            ? static_cast<uint16_t>(1U << di_index)
            : 0U;
        return write_reg(reg::P00_26_VIRTUAL_IO, virtual_mask);
    }

    bool wait_for_disabled_and_brake_closed(int timeout_ms) {
        for (int elapsed = 0; elapsed <= timeout_ms; elapsed += 20) {
            uint16_t run_state = 0;
            uint16_t output_state = 0;
            if (!read_reg(reg::P0B_05_RUN_STATE, run_state) ||
                !read_reg(reg::P0B_12_PHYSICAL_DO, output_state)) {
                return false;
            }
            const bool servo_running = (run_state & 0x0002U) != 0;
            const bool brake_released = (output_state & 0x0004U) != 0;
            if (!servo_running && !brake_released) return true;
            sleep_ms(20);
        }
        std::cerr << "Timed out waiting for servo disable/BRK-OFF closure.\n";
        return false;
    }

    bool read_reg(uint16_t address, uint16_t& value_out) {
        std::vector<uint16_t> values;
        if (!read_regs(address, 1, values)) return false;
        value_out = values[0];
        return true;
    }

    bool read_s32(uint16_t high_address, int32_t& value_out) {
        std::vector<uint16_t> values;
        if (!read_regs(high_address, 2, values)) return false;
        value_out = join_s32_high_first(values[0], values[1]);
        return true;
    }

    bool read_regs(uint16_t address, uint16_t count,
                   std::vector<uint16_t>& values_out) {
        if (count == 0 || count > 100) return false;
        std::vector<uint8_t> frame = {
            id_, 0x03,
            static_cast<uint8_t>(address >> 8), static_cast<uint8_t>(address),
            static_cast<uint8_t>(count >> 8), static_cast<uint8_t>(count)
        };
        append_crc(frame);

        for (int attempt = 1; attempt <= 3; ++attempt) {
            std::vector<uint8_t> response;
            if (transact(frame, response, static_cast<size_t>(5 + count * 2)) &&
                check_response(response, 0x03)) {
                if (response[2] != count * 2 ||
                    response.size() != static_cast<std::size_t>(5 + count * 2)) {
                    std::cerr << "Unexpected Modbus read byte count.\n";
                } else {
                    values_out.clear();
                    for (uint16_t index = 0; index < count; ++index) {
                        const size_t offset = 3 + index * 2;
                        values_out.push_back(static_cast<uint16_t>(
                            (static_cast<uint16_t>(response[offset]) << 8) |
                            response[offset + 1]));
                    }
                    return true;
                }
            }
            if (attempt < 3) {
                std::cerr << "Retrying Modbus read (attempt " << (attempt + 1)
                          << "/3).\n";
                sleep_ms(10);
            }
        }
        return false;
    }

    bool write_signed16(uint16_t address, int16_t value_to_write) {
        return write_reg(address, static_cast<uint16_t>(value_to_write));
    }

    bool write_reg(uint16_t address, uint16_t value_to_write) {
        std::vector<uint8_t> frame = {
            id_, 0x06,
            static_cast<uint8_t>(address >> 8), static_cast<uint8_t>(address),
            static_cast<uint8_t>(value_to_write >> 8),
            static_cast<uint8_t>(value_to_write)
        };
        append_crc(frame);

        for (int attempt = 1; attempt <= 3; ++attempt) {
            std::vector<uint8_t> response;
            if (transact(frame, response, 8) &&
                check_response(response, 0x06)) {
                if (response == frame) return true;
                std::cerr << "Modbus write echo does not match the request.\n";
            }
            if (attempt < 3) {
                std::cerr << "Retrying Modbus write (attempt " << (attempt + 1)
                          << "/3).\n";
                sleep_ms(10);
            }
        }
        return false;
    }

    bool transact(const std::vector<uint8_t>& request,
                  std::vector<uint8_t>& response, size_t normal_length) {
        response.clear();
        tcflush(fd_, TCIFLUSH);
        print_hex("TX", request);

        size_t total_written = 0;
        while (total_written < request.size()) {
            const ssize_t written = ::write(fd_, request.data() + total_written,
                                            request.size() - total_written);
            if (written > 0) {
                total_written += static_cast<size_t>(written);
            } else if (written < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                std::cerr << "Serial write failed: " << std::strerror(errno) << "\n";
                return false;
            } else {
                sleep_ms(1);
            }
        }
        if (tcdrain(fd_) != 0) {
            std::cerr << "tcdrain failed: " << std::strerror(errno) << "\n";
            return false;
        }

        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(1000);
        size_t expected_length = normal_length;
        while (std::chrono::steady_clock::now() < deadline) {
            fd_set read_set;
            FD_ZERO(&read_set);
            FD_SET(fd_, &read_set);
            timeval timeout {};
            timeout.tv_sec = 0;
            timeout.tv_usec = 50000;
            const int ready = select(fd_ + 1, &read_set, nullptr, nullptr, &timeout);
            if (ready < 0) {
                if (errno == EINTR) continue;
                std::cerr << "select failed: " << std::strerror(errno) << "\n";
                return false;
            }
            if (ready == 0) continue;

            uint8_t buffer[256];
            const ssize_t count = ::read(fd_, buffer, sizeof(buffer));
            if (count > 0) {
                response.insert(response.end(), buffer, buffer + count);
                if (response.size() >= 2 && (response[1] & 0x80U) != 0) {
                    expected_length = 5;
                }
                if (response.size() >= expected_length) break;
            } else if (count < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                std::cerr << "Serial read failed: " << std::strerror(errno) << "\n";
                return false;
            }
        }

        print_hex("RX", response);
        if (response.size() != expected_length) {
            std::cerr << "Modbus response timeout or unexpected length (got "
                      << response.size() << ", expected " << expected_length << ").\n";
            return false;
        }
        return true;
    }

    bool check_response(const std::vector<uint8_t>& response, uint8_t function) const {
        if (response.size() < 5 || response[0] != id_) {
            std::cerr << "Invalid Modbus response slave ID.\n";
            return false;
        }
        if (!verify_crc(response)) return false;
        if (response[1] == static_cast<uint8_t>(function | 0x80U)) {
            std::cerr << "Modbus exception code: 0x" << std::hex
                      << static_cast<unsigned>(response[2]) << std::dec << "\n";
            return false;
        }
        if (response[1] != function) {
            std::cerr << "Unexpected Modbus function code.\n";
            return false;
        }
        return true;
    }

    static uint16_t crc16(const uint8_t* data, size_t length) {
        uint16_t crc = 0xFFFF;
        for (size_t index = 0; index < length; ++index) {
            crc ^= data[index];
            for (int bit = 0; bit < 8; ++bit) {
                crc = (crc & 1U) != 0
                    ? static_cast<uint16_t>((crc >> 1) ^ 0xA001U)
                    : static_cast<uint16_t>(crc >> 1);
            }
        }
        return crc;
    }

    static void append_crc(std::vector<uint8_t>& frame) {
        const uint16_t crc = crc16(frame.data(), frame.size());
        frame.push_back(static_cast<uint8_t>(crc));
        frame.push_back(static_cast<uint8_t>(crc >> 8));
    }

    static bool verify_crc(const std::vector<uint8_t>& frame) {
        if (frame.size() < 2) return false;
        const uint16_t received = static_cast<uint16_t>(
            frame[frame.size() - 2] |
            (static_cast<uint16_t>(frame[frame.size() - 1]) << 8));
        const uint16_t calculated = crc16(frame.data(), frame.size() - 2);
        if (received != calculated) {
            std::cerr << "Modbus CRC mismatch.\n";
            return false;
        }
        return true;
    }

    static void print_hex(const char* tag, const std::vector<uint8_t>& data) {
        std::cout << tag << ":";
        for (const uint8_t byte : data) {
            std::cout << ' ' << std::hex << std::uppercase << std::setw(2)
                      << std::setfill('0') << static_cast<unsigned>(byte);
        }
        std::cout << std::dec << std::nouppercase << std::setfill(' ') << "\n";
    }
};


static bool parse_connection_args(int argc, char* argv[], int start,
                                  std::string& port, int& baud, uint8_t& id,
                                  SerialFormat& format) {
    port = "/dev/ttyUSB0";
    baud = 9600;
    id = 2;
    format = SerialFormat::EightNOne;
    int index = start;
    if (argc > index) port = argv[index++];
    if (argc > index) {
        long value = 0;
        if (!parse_long(argv[index++], value)) return false;
        baud = static_cast<int>(value);
    }
    if (argc > index) {
        long value = 0;
        if (!parse_long(argv[index++], value)) return false;
        id = static_cast<uint8_t>(value);
    }
    if (argc > index && !parse_serial_format(argv[index++], format)) return false;
    if (baud < 1 || baud > std::numeric_limits<int>::max() || id < 1 || id > 127) return false;
    return true;
}

static int run_menu(const std::string& port, int baud, uint8_t id, SerialFormat format) {
    std::cout << std::unitbuf;
    L7PWinder winder(port, baud, id, format);
    if (!winder.open_port()) return 1;

    const char* format_name = format == SerialFormat::EightNOne ? "8N1" : "8N2";
    std::cout << "L7P 爬绳器菜单测试\n"
              << "连接：" << port << " " << baud << " " << format_name
              << " 站号" << static_cast<int>(id) << "\n"
              << "1 正转 <速度rpm>\n"
              << "2 反转 <速度rpm>\n"
              << "3 停止\n"
              << "0 停止并退出\n";

    while (true) {
        std::cout << "请输入：";
        std::string line;
        if (!std::getline(std::cin, line)) {
            std::cout << "输入结束，停止并退出\n";
            winder.stop(8388608);
            return 0;
        }
        std::istringstream input(line);
        int choice = 0;
        if (!(input >> choice)) {
            std::cout << "请输入菜单数字\n";
            continue;
        }
        if (choice == 0) {
            winder.stop(8388608);
            std::cout << "已停止并退出\n";
            return 0;
        }
        if (choice == 3) {
            std::cout << (winder.stop(8388608) ? "已停止\n" : "停止失败\n");
            continue;
        }
        if (choice == 1 || choice == 2) {
            long rpm = 0;
            std::string extra;
            if (!(input >> rpm) || (input >> extra)) {
                std::cout << "请在菜单后输入速度，例如 1 30\n";
                continue;
            }
            if (rpm < 1 || rpm > 10000) {
                std::cout << "速度范围 1..10000 rpm\n";
                continue;
            }
            const int signed_rpm = choice == 1 ? static_cast<int>(rpm) : -static_cast<int>(rpm);
            std::cout << (winder.run(signed_rpm) ? "已执行" : "执行失败")
                      << "，速度 " << signed_rpm << " rpm\n";
            continue;
        }
        std::cout << "未知菜单：" << choice << "\n";
    }
}

static void usage(const char* program) {
    std::cout
        << "Usage:\n"
        << "  " << program << "                         交互菜单：1正转<速度rpm> 2反转<速度rpm> 3停止 0退出\n"
        << "  " << program << " menu [port] [baud] [id] [8N1|8N2]\n"
        << "  " << program << " setup    [port] [baud] [id] [8N1|8N2]\n"
        << "  " << program << " fwd      [port] [baud] [id] [8N1|8N2] [rpm]\n"
        << "  " << program << " rev      [port] [baud] [id] [8N1|8N2] [rpm]\n"
        << "  " << program << " stop     [port] [baud] [id] [8N1|8N2] [counts/rev]\n"
        << "  " << program << " status   [port] [baud] [id] [8N1|8N2] [counts/rev]\n"
        << "  " << program << " disable  [port] [baud] [id] [8N1|8N2]\n"
        << "  " << program << " read-id  [port] [baud] [id] [8N1|8N2]\n"
        << "  " << program << " set-id   [port] [baud] [current-id] [8N1|8N2] [new-id]\n"
        << "  " << program << " set-8n1  [port] [baud] [id] [current-format]\n"
        << "  " << program << " set-8n2  [port] [baud] [id] [current-format]\n\n"
        << "Defaults: port=/dev/ttyUSB0, baud=9600, id=2, format=8N1, "
           "counts/rev=8388608.\n"
        << "Example: " << program << " fwd /dev/ttyUSB0 9600 2 8N1 30\n";
}

int main(int argc, char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--help" || std::string(argv[i]) == "-h") {
            usage(argv[0]);
            return 0;
        }
    }
    if (argc < 2 || std::string(argv[1]) == "menu") {
        std::string menu_port;
        int menu_baud = 9600;
        uint8_t menu_id = 2;
        SerialFormat menu_format = SerialFormat::EightNOne;
        if (!parse_connection_args(argc, argv, 2, menu_port, menu_baud, menu_id, menu_format)) {
            usage(argv[0]);
            return 1;
        }
        return run_menu(menu_port, menu_baud, menu_id, menu_format);
    }

    const std::string command = argv[1];
    const std::string port = argc > 2 ? argv[2] : "/dev/ttyUSB0";
    long baud_value = 9600;
    long id_value = 2;
    if (argc > 3 && !parse_long(argv[3], baud_value)) {
        std::cerr << "Invalid baud rate.\n";
        return 1;
    }
    if (argc > 4 && !parse_long(argv[4], id_value)) {
        std::cerr << "Invalid slave ID.\n";
        return 1;
    }
    if (baud_value < 1 || baud_value > std::numeric_limits<int>::max() ||
        id_value < 1 || id_value > 127) {
        std::cerr << "Baud or slave ID is out of range (ID must be 1..127).\n";
        return 1;
    }

    SerialFormat serial_format = SerialFormat::EightNOne;
    int value_index = 5;
    if (argc > 5) {
        SerialFormat parsed_format = SerialFormat::EightNOne;
        if (parse_serial_format(argv[5], parsed_format)) {
            serial_format = parsed_format;
            value_index = 6;
        }
    }

    L7PWinder winder(port, static_cast<int>(baud_value),
                     static_cast<uint8_t>(id_value), serial_format);
    if (!winder.open_port()) return 1;

    long argument = 0;
    if (command == "setup") {
        return winder.setup() ? 0 : 1;
    }
    if (command == "fwd" || command == "rev") {
        if (argc <= value_index || !parse_long(argv[value_index], argument) ||
            argument < 1 || argument > 10000) {
            usage(argv[0]);
            return 1;
        }
        const int rpm = command == "fwd" ? static_cast<int>(argument)
                                          : -static_cast<int>(argument);
        return winder.run(rpm) ? 0 : 1;
    }
    if (command == "stop" || command == "status") {
        argument = 8388608;
        if (argc > value_index && !parse_long(argv[value_index], argument)) {
            usage(argv[0]);
            return 1;
        }
        if (argument < 0 || argument > std::numeric_limits<int32_t>::max()) {
            std::cerr << "counts/rev must be 0..2147483647.\n";
            return 1;
        }
        return (command == "stop"
                    ? winder.stop(static_cast<int32_t>(argument))
                    : winder.status(static_cast<int32_t>(argument)))
            ? 0 : 1;
    }
    if (command == "disable") return winder.disable() ? 0 : 1;
    if (command == "read-id") return winder.read_id() ? 0 : 1;
    if (command == "set-id") {
        if (argc <= value_index || !parse_long(argv[value_index], argument)) {
            usage(argv[0]);
            return 1;
        }
        return winder.set_id(static_cast<int>(argument)) ? 0 : 1;
    }
    if (command == "set-8n1") {
        return winder.set_serial_format(SerialFormat::EightNOne) ? 0 : 1;
    }
    if (command == "set-8n2") {
        return winder.set_serial_format(SerialFormat::EightNTwo) ? 0 : 1;
    }

    usage(argv[0]);
    return 1;
}
