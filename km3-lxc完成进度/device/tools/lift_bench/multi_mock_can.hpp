#pragma once
#include "mock_can.hpp"
#include <array>
#include <deque>
#include <memory>
#include <vector>

namespace km3::lift_bench {
// Only an offline peer. Constructs no SDK object, socket or helper process.
// Every configured peer receives its own slot/object dictionary independently.
class MultiMockCan final : public ICanDevice {
public:
    MultiMockCan(bool fd, const std::vector<std::uint8_t>& ids) : fd_(fd) {
        for (const auto id : ids)
            if (id > 0 && id <= (fd ? 6 : 127) && !peers_[id])
                peers_[id] = std::make_unique<MockCan>(fd, id);
    }
    const std::string& LogicalName() const noexcept override { return name_; }
    CanBackend Backend() const noexcept override { return CanBackend::UsbCan; }
    CanCapabilities Capabilities() const override { return {fd_, 1000000, true, false}; }
    Status Open() noexcept override {
        open_ = true;
        for (auto& peer : peers_)
            if (peer)
                (void)peer->Open();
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
    void DropReplies(std::uint8_t id, bool drop = true) { dropped_[id] = drop; }
    void FaultNode(std::uint8_t id, bool warning_only = false) {
        if (peers_[id]) {
            peers_[id]->Fault(warning_only);
            // Explicit injected feedback is available even in silent startup;
            // it is not spontaneous polling or a hardware request.
            auto reply = peers_[id]->Receive(0);
            if (reply && !dropped_[id])
                received_.push_back(reply.value());
        }
    }
    // Realistic FD startup: no unsolicited state before OR after open. Only
    // actual sent requests generate responses; explicit all-joint FD acquisition
    // is necessary when the physical motors are similarly silent.
    void Silent(bool silent = true) { silent_ = silent; }
    void DelayNode(std::uint8_t id, std::uint64_t us) {
        if (peers_[id])
            peers_[id]->Delay(us);
    }
    void FailSendAt(std::size_t ordinal) { fail_send_at_ = ordinal; }
    void Inject(const CanFrame& frame) { received_.push_back(frame); }
    const std::vector<CanFrame>& Sent() const { return sent_; }
    Status Send(const CanFrame& frame) noexcept override {
        sent_.push_back(frame);
        ++stats_.tx_frames;
        // Model an uncertain send: peers MAY have received even if caller sees failure.
        Status result = Status::Ok();
        if (fd_) {
            for (unsigned id = 1; id <= 6; ++id)
                if (peers_[id])
                    result = peers_[id]->Send(frame);
        } else {
            const auto id = frame.id > 0x600 ? frame.id - 0x600 : 0;
            if (id > 0 && id <= 127 && peers_[id])
                result = peers_[id]->Send(frame);
            // Absent node: controller TX succeeds but no motor response arrives.
        }
        // Pull request-generated replies immediately; subsequent Receive must
        // not manufacture unsolicited state in silent mode.
        for (unsigned id = 1; id <= (fd_ ? 6u : 127u); ++id) {
            if (!peers_[id])
                continue;
            auto reply = peers_[id]->Receive(0);
            if (reply && !dropped_[id])
                received_.push_back(reply.value());
        }
        if (fail_send_at_ && sent_.size() == fail_send_at_)
            return Status(ErrorCode::EDeviceError);
        return result;
    }
    Result<CanFrame> Receive(int timeout_ms) override {
        const auto deadline = MonotonicUs() + std::uint64_t(std::max(0, timeout_ms)) * 1000;
        do {
            if (!received_.empty()) {
                auto result = received_.front();
                received_.pop_front();
                ++stats_.rx_frames;
                return Result<CanFrame>::Ok(result);
            }
            for (unsigned n = 0; !silent_ && n < 127; ++n) {
                const auto id = (next_peer_++ % 127) + 1;
                if (!peers_[id])
                    continue;
                auto result = peers_[id]->Receive(0);
                if (result && !dropped_[id]) {
                    ++stats_.rx_frames;
                    return result;
                }
            }
            if (timeout_ms <= 0)
                break;
            SleepUntilMonotonic(std::min(deadline, MonotonicUs() + 100));
        } while (MonotonicUs() < deadline);
        return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
    }

private:
    bool fd_ = false, open_ = false, silent_ = false;
    std::string name_ = "离线多电机模拟总线";
    std::array<std::unique_ptr<MockCan>, 128> peers_{};
    std::array<bool, 128> dropped_{};
    std::deque<CanFrame> received_;
    std::vector<CanFrame> sent_;
    std::size_t next_peer_ = 0, fail_send_at_ = 0;
    CanBusStats stats_{};
};
}  // namespace km3::lift_bench
