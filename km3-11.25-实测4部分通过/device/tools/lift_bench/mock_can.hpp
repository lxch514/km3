#pragma once
#include "km3/clock.hpp"
#include "km3/hal/can_device.hpp"
#include "od_access_generated.hpp"
#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>
#include <map>

namespace km3::lift_bench {
// Independent simulated peer, never a second motion implementation in Python.
// The production C++ driver emits every SDO/FD frame through this HAL unchanged.
class MockCan final : public ICanDevice {
public:
    MockCan(bool fd, std::uint8_t node) : fd_(fd), node_(node) {
        od_[{0x1000, 0}] = 0x20192;
        od_[{0x200C, 2}] = node;
        od_[{0x1010, 1}] = 1;
        od_[{0x6041, 0}] = 0x440;
        od_[{0x6061, 0}] = 1;
        od_[{0x608F, 1}] = 131072;
        od_[{0x608F, 2}] = 1;
        od_[{0x6091, 1}] = 1;
        od_[{0x6091, 2}] = 1;
        od_[{0x607D, 1}] = static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::min());
        od_[{0x607D, 2}] = static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max());
        od_[{0x607F, 0}] = 10000000;
        od_[{0x6080, 0}] = 3000;
        od_[{0x2002, 0}] = 1;
        od_[{0x2006, 0x12}] = 1;
        od_[{0x60C5, 0}] = 2147483647;
        od_[{0x60C6, 0}] = 2147483647;
    }
    const std::string& LogicalName() const noexcept override { return name_; }
    CanBackend Backend() const noexcept override { return CanBackend::UsbCan; }
    CanCapabilities Capabilities() const override { return {fd_, 1000000, true, false}; }
    Status Open() noexcept override {
        open_ = true;
        return Status::Ok();
    }
    Status Close() noexcept override {
        open_ = false;
        return Status::Ok();
    }
    bool IsOpen() const noexcept override { return open_; }
    DeviceStatus StatusOf() const override { return {}; }
    Status SetFilters(const std::vector<CanFilter>&) override { return Status::Ok(); }
    CanBusStats Stats() const override { return stats_; }
    Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }
    void Fault(bool warning_only = false) {
        fault_ = true;
        od_[{0x6041, 0}] = warning_only ? 0x02C0 : 8;
        od_[{0x603F, 0}] = warning_only ? 0x2312 : 0x2310;
        od_[{0x1001, 0}] = 1;
        if (fd_) {
            enabled_ = false;
            QueueFd(0);
        }
    }
    void Delay(std::uint64_t us) { delay_us_ = us; }
    Status Send(const CanFrame& frame) noexcept override {
        ++stats_.tx_frames;
        if (fd_) {
            const auto* p = frame.data.data() + 2 + 10 * (node_ - 1);
            if (p[0] == 0xFF && p[1] == 0xFF && p[8] == 0xFF) {
                if (p[9] == 0xFC) {
                    enabled_ = true;
                    fault_ = false;  // Explicit FC recovery per vendor3.3.3, mock only.
                }
                if (p[9] == 0xFD)
                    enabled_ = false;
                if (p[9] == 0xEF)
                    rad_ = 0;
            } else {
                const auto code = static_cast<std::uint16_t>(p[0] | (std::uint16_t{p[1]} << 8));
                rad_ = (static_cast<double>(code) - 32768) / (code < 32768 ? 32768 : 32767) * 12.5;
            }
            QueueFd(
                static_cast<std::uint16_t>(frame.data[0] | (std::uint16_t{frame.data[1]} << 8)));
            return Status::Ok();
        }
        if (delay_us_) {
            SleepUntilMonotonic(MonotonicUs() + delay_us_);
            delay_us_ = 0;
        }
        if (frame.id != 0x600u + node_ || frame.dlc != 8)
            return Status(ErrorCode::EInvalidRequest);
        const auto index =
            static_cast<std::uint16_t>(frame.data[1] | (std::uint16_t{frame.data[2]} << 8));
        const auto sub = frame.data[3];
        const auto key = std::make_pair(index, sub);
        Advance();
        CanFrame reply;
        reply.id = 0x580u + node_;
        reply.dlc = 8;
        std::copy_n(frame.data.begin(), 4, reply.data.begin());
        if (frame.data[0] == 0x40) {
            unsigned width = 4;
            if (index == 0x6041 || index == 0x6040 || index == 0x603F || index == 0x2002)
                width = 2;
            if (index == 0x6060 || index == 0x6061)
                width = 1;
            for (const auto& object : pmp4010::od::kAccess)
                if (object.index == index && object.sub == sub)
                    width = object.width;
            reply.data[0] = static_cast<std::uint8_t>(0x43 | ((4 - width) << 2));
            auto v = od_[key];
            for (unsigned i = 0; i < 4; ++i)
                reply.data[4 + i] = static_cast<std::uint8_t>(v >> (8 * i));
        } else {
            std::uint32_t value = 0;
            for (unsigned i = 0; i < 4; ++i) value |= std::uint32_t{frame.data[4 + i]} << (8 * i);
            od_[key] = value;
            // Capability readback only; mock does not simulate power-loss retention.
            if (index == 0x1010 && sub == 1 && value == 0x65766173u) od_[key] = 1;
            reply.data[0] = 0x60;
            if (index == 0x6060)
                od_[{0x6061, 0}] = value;
            if (index == 0x6040) {
                auto& sw = od_[{0x6041, 0}];
                if (value == 6)
                    sw = 0x421;
                else if (value == 7)
                    sw = 0x423;
                else if (value == 15)
                    sw = 0x427;
                else if (value == 31 && od_[{0x6061, 0}] == 6 && od_[{0x6098, 0}] == 35) {
                    od_[{0x6064, 0}] = 0;
                    od_[{0x606C, 0}] = 0;
                    moving_ = false;
                    sw = 0x1427;
                } else if (value == 31 || value == 0x3F) {
                    sw = 0x1027;
                    goal_ = static_cast<std::int32_t>(od_[{0x607A, 0}]);
                    moving_ = true;
                } else if (value == 2) {
                    sw = 0x407;
                    moving_ = false;
                    od_[{0x606C, 0}] = 0;
                } else if (value == 0) {
                    sw = 0x440;
                    moving_ = false;
                    od_[{0x606C, 0}] = 0;
                } else if (value == 0x80) {
                    sw = 0x440;
                    fault_ = false;
                    od_[{0x1001, 0}] = 0;
                    od_[{0x603F, 0}] = 0;
                }
            }
        }
        queue_.push_back(reply);
        return Status::Ok();
    }
    Result<CanFrame> Receive(int) override {
        if (fd_ && queue_.empty() && MonotonicUs() - last_unsolicited_ > 20000) {
            last_unsolicited_ = MonotonicUs();
            QueueFd(0);
        }
        if (queue_.empty())
            return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
        auto f = queue_.front();
        queue_.pop_front();
        ++stats_.rx_frames;
        return Result<CanFrame>::Ok(f);
    }

private:
    void QueueFd(std::uint16_t id) {
        CanFrame f;
        f.id = node_;
        f.fd = true;
        f.dlc = 12;
        f.data[0] = static_cast<std::uint8_t>(id);
        f.data[1] = static_cast<std::uint8_t>(id >> 8);
        auto n = static_cast<std::uint16_t>(
            std::lround(32768 + rad_ / 12.5 * (rad_ < 0 ? 32768 : 32767)));
        f.data[2] = static_cast<std::uint8_t>(n);
        f.data[3] = static_cast<std::uint8_t>(n >> 8);
        f.data[5] = f.data[7] = 0x80;
        f.data[8] = 65;
        f.data[9] = static_cast<std::uint8_t>((enabled_ ? 1 : 0) | (fault_ ? 2 : 0));
        f.data[10] = 48;
        queue_.push_back(f);
    }
    void Advance() {
        const auto now = MonotonicUs();
        const double dt = last_ ? static_cast<double>(now - last_) / 1000000 : 0;
        last_ = now;
        if (!moving_)
            return;
        auto pos = static_cast<std::int32_t>(od_[{0x6064, 0}]);
        const auto speed = std::max(1u, od_[{0x6081, 0}]);
        const auto step = static_cast<std::int64_t>(std::max(1.0, dt * speed));
        const auto difference = static_cast<std::int64_t>(goal_) - pos;
        if (std::abs(difference) <= step) {
            pos = goal_;
            moving_ = false;
            od_[{0x6041, 0}] |= 0x400;
            od_[{0x606C, 0}] = 0;
        } else {
            pos = static_cast<std::int32_t>(pos + (difference > 0 ? step : -step));
            od_[{0x606C, 0}] = difference > 0
                                   ? speed
                                   : static_cast<std::uint32_t>(-static_cast<std::int32_t>(speed));
        }
        od_[{0x6064, 0}] = static_cast<std::uint32_t>(pos);
    }
    bool fd_, open_ = false, enabled_ = false, fault_ = false, moving_ = false;
    std::uint8_t node_;
    std::string name_ = "mock-usb-can";
    std::map<std::pair<std::uint16_t, std::uint8_t>, std::uint32_t> od_;
    std::deque<CanFrame> queue_;
    CanBusStats stats_{};
    double rad_ = 0;
    std::int32_t goal_ = 0;
    std::uint64_t last_ = 0, last_unsolicited_ = 0, delay_us_ = 0;
};
}  // namespace km3::lift_bench
