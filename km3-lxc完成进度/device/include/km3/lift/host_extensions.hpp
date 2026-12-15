#pragma once
// Internal additive Host seam; the frozen driver API and factory ABI stay intact.
#include "km3/driver_api.hpp"
#include <array>
#include <memory>
#include <type_traits>
namespace km3::lift {
struct IpcGeneration {
    std::array<std::uint8_t, 16> boot{};
    std::uint64_t module = 0, helper = 0;
    bool HasBoot() const noexcept {
        for (auto byte : boot)
            if (byte)
                return true;
        return false;
    }
    bool operator==(const IpcGeneration& other) const noexcept {
        return boot == other.boot && module == other.module && helper == other.helper;
    }
    bool operator!=(const IpcGeneration& other) const noexcept { return !(*this == other); }
};
enum class ReceiveOwnership : std::uint8_t { Host, Delegated };
struct CommandDetail {
    driver::CommandTicket ticket = 0;
    driver::InstanceId instance_id = 0;
    char message[192]{};
};
static_assert(std::is_trivially_copyable<CommandDetail>::value);
class ICommandDetailSource {
public:
    virtual ~ICommandDetailSource() = default;
    // Advisory detail for the exact ticket; false means absent, never success.
    virtual bool ReadCommandDetail(driver::CommandTicket, CommandDetail&) const noexcept = 0;
};
// Model adapters only need this generic mailbox interface, never either model's
// native headers/configuration or the combined runtime library.
class Binding : public driver::IDriver, public ICommandDetailSource {
public:
    virtual driver::InstanceId Instance() const noexcept = 0;
    virtual IpcGeneration Generation() const noexcept = 0;
    virtual bool Ready() const noexcept = 0;
};
struct EndpointReadiness {
    bool transport_open = false;
    bool owner_ready = false;
    bool cleanup_complete = false;
    ErrorCode error = ErrorCode::EDeviceOffline;
    std::uint64_t physical_open_count = 0;
};
class IDelegatedLiftEndpoint {
public:
    virtual ~IDelegatedLiftEndpoint() = default;
    virtual ReceiveOwnership Ownership() const noexcept = 0;
    virtual Result<std::shared_ptr<Binding>> BorrowBinding(driver::InstanceId) const noexcept = 0;
    virtual EndpointReadiness Readiness() const noexcept = 0;
};
}  // namespace km3::lift
