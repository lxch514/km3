#pragma once
// LYS userspace backend. Single owner per instance, SCHED_OTHER only; never RT.
// All SDK calls share one process-global mutex because thread safety is undocumented.
// Admission is bounded; vendor call execution is NOT cancellable or deadline bounded.
#include "km3/hal/can_device.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <lyscan.h>
#include <memory>
#include <vector>

namespace km3 {
enum class LysIdentitySource : std::uint8_t {
    SdkBoardInfo,
    UsbSerialDescriptor,
    UniqueDevice,
    Unavailable
};
const char* LysIdentitySourceName(LysIdentitySource source) noexcept;
enum class LysMode : std::uint8_t { Classic, Fd };
// Capacity and identity are separate facts. UserConfiguredFd2 is an explicit
// standalone bench setting, never a measured BoardInfo channel count.
enum class LysCapabilitySource : std::uint8_t { SdkBoardInfo, UserConfiguredFd2 };
const char* LysCapabilitySourceName(LysCapabilitySource source) noexcept;
enum class LysTraceDirection : std::uint8_t { Tx, Rx };
enum class LysTracePhase : std::uint8_t { Attempt, Returned };
struct LysTraceRecord {
    std::uint64_t monotonic_us = 0;
    std::array<char, 64> serial{};
    std::uint32_t device_index = 0, id = 0, sdk_result = 0, sdk_timestamp = 0;
    std::uint8_t dlc = 0, raw_flags = 0, send_type = 0, extended = 0, remote = 0, time_flag = 0;
    bool fd = false, sdk_invoked = false, overrun = false;
    LysTraceDirection direction = LysTraceDirection::Tx;
    LysTracePhase phase = LysTracePhase::Returned;
    std::array<std::uint8_t, 64> data{};
};
// Called synchronously on the non-RT device owner, OUTSIDE the SDK mutex. TX has
// Attempt (not proof of SDK entry) and Returned events; RX emits every raw frame
// before validation/filtering, including ESI. Exceptions are caught, never retried.
using LysTraceCallback = void (*)(void* context, const LysTraceRecord& record);
struct LysConfig {
    std::string logical = "usb-can";
    std::string serial;
    // Existing private directory shared by ALL cooperating processes/versions,
    // e.g. /data/km3/hwtools/lys-ownership. Never use a session-specific path.
    // Empty is permitted for injected fake SDK tests only.
    std::string ownership_directory;
    LysCapabilitySource capability_source = LysCapabilitySource::SdkBoardInfo;
    // Required in UserConfiguredFd2 mode: Linux USB topology, e.g. "5-1.2".
    // A physical location is not a unique device identifier.
    std::string fixed_fd2_physical_port;
    LysTraceCallback trace_callback = nullptr;
    void* trace_context = nullptr;
    std::uint32_t device_type = 43;
    std::uint32_t channel = 0;
    LysMode mode = LysMode::Classic;
    std::uint32_t nominal_bitrate = 1000000;
    std::uint32_t data_bitrate = 5000000;
    std::uint32_t nominal_timing = 0x01400106;
    std::uint32_t data_timing = 0x00800001;
    std::uint32_t scan_limit = 16;  // scan indices [0, limit), including holes; maximum 64
    std::uint32_t lock_timeout_us = 2000;
    std::uint32_t call_budget_us = 2000;  // measured overrun => Unknown; no hard SDK deadline
};
enum class LysUsbIdentityFailure : std::uint8_t {
    None,
    Precondition,
    NoCapture,
    UnexpectedCaller,
    RepeatedOpen,
    ConcurrentOpen,
    DeviceDescriptor,
    PhysicalPath,
    PhysicalLease,
    UsbOpen,
    HandleDevice,
    SerialDescriptor,
    SerialMismatch,
    LeaseChanged,
    SdkOpenFailedAfterHandoff
};
const char* LysUsbIdentityFailureName(LysUsbIdentityFailure failure) noexcept;
struct LysUsbIdentityDiagnostic {
    LysUsbIdentityFailure failure = LysUsbIdentityFailure::None;
    std::uint32_t sdk_open_status = 0;
    std::uint32_t open_attempts = 0, open_successes = 0, other_thread_opens = 0;
    int usb_open_status = 0;
    bool sdk_open_invoked = false, usb_open_invoked = false;
    bool handed_off = false, valid = false;
};
// The table is copied; it must outlive no device. Fake functions may use test-owned state.
// A null table from RealLysSdk() on non-ARM builds never touches USB.
struct LysSdk {
    decltype(&LCAN_OpenDevice) open = nullptr;
    decltype(&LCAN_CloseDevice) close = nullptr;
    decltype(&LCAN_BoardInfoGet) board_info = nullptr;
    decltype(&LCAN_InitCANFD) init = nullptr;  // fdEn=0 selects classic on type 43
    decltype(&LCAN_Start) start = nullptr;
    decltype(&LCAN_Stop) stop = nullptr;
    decltype(&LCAN_Transmit) transmit = nullptr;
    decltype(&LCAN_TransmitFD) transmit_fd = nullptr;
    decltype(&LCAN_Receive) receive = nullptr;
    decltype(&LCAN_ReceiveFD) receive_fd = nullptr;
    bool requires_ownership = false;  // RealLysSdk sets true; fake tables may opt in.
    // Optional genuine identity provider, read under the SDK mutex BEFORE Close.
    // It replaces the unsupported BoardInfo getter, never writes serialNumber.
    bool (*identity)(UINT type, UINT index, char* serial, std::size_t capacity,
                     LysIdentitySource* source) = nullptr;
    // Real USB provider owns physical topology leases. devIndex is process-local
    // SDK state, never a stable cross-process hardware ownership key.
    bool (*configure_ownership)(int validated_directory_fd) = nullptr;
    // Metadata-only preflight: no LCAN_OpenDevice and no USB reset. Checks all
    // physical leases, counts candidates, and binds exactly one physical path.
    // The later SDK-opened handle remains authoritative; no ordinal mapping.
    // serial==nullptr checks all port leases for listing without selecting one.
    UINT (*prepare_selection)(UINT type, const char* serial, UINT* candidate_count) = nullptr;
    // Snapshot captured under the same SDK mutex as Open, before mandatory Close.
    bool (*identity_diagnostic)(UINT type, UINT index, LysUsbIdentityDiagnostic* out) = nullptr;
    // Configure the explicit single FD2 bench mode after ownership setup and
    // before any selection/Open. nullptr restores strict serial/BoardInfo mode.
    bool (*configure_fixed_fd2)(const char* physical_port) = nullptr;
};
LysSdk RealLysSdk() noexcept;
struct LysModule {
    std::uint32_t index = 0;
    std::string serial;
    LysIdentitySource source = LysIdentitySource::SdkBoardInfo;
    std::uint32_t device_type = 43;
    std::uint8_t channel_count = 0;  // actual BoardInfo can_Num, zero if unavailable
    LysCapabilitySource capability_source = LysCapabilitySource::SdkBoardInfo;
    bool board_info_invoked = false;
    std::uint32_t board_info_status = 0;
};
enum class LysEnumerationStage : std::uint8_t {
    Validation,
    SdkAvailability,
    Ownership,
    Selection,
    Open,
    UsbIdentity,
    BoardInfo,
    Close,
    Serial,
    CandidateCount,
    Complete
};
const char* LysEnumerationStageName(LysEnumerationStage stage) noexcept;
struct LysEnumerationDiagnostic {
    LysEnumerationStage stage = LysEnumerationStage::Validation;
    std::uint32_t device_type = 0, device_index = 0, raw_status = 0;
    // Identity/configuration adapters return bool normalized to 0/1; Open,
    // Selection, BoardInfo and Close retain their actual adapter/SDK UINT.
    bool invoked = false;
    std::uint32_t open_status = 0, close_status = 0;
    bool open_invoked = false, close_invoked = false;
    LysUsbIdentityDiagnostic usb{};
};
// Opens + genuine identity read (or legacy BoardInfoGet) + closes only; no CAN
// init/start/stop/TX. Type41 may report an unavailable serial; no identity is
// fabricated. Close failure rejects the entire result. Owned modules => busy.
Result<std::vector<LysModule>> EnumerateLysModules(const LysConfig& config,
                                                   const LysSdk& sdk = RealLysSdk(),
                                                   LysEnumerationDiagnostic* diagnostic = nullptr);
// Accepted means SDK queue acceptance, NOT wire completion or motor acknowledgement.
enum class LysTxOutcome : std::uint8_t { NotSent, AcceptedBySdk, Unknown };
struct LysSdkTiming {
    std::uint64_t calls = 0, admission_timeouts = 0, overruns = 0, max_hold_us = 0;
    // <=1, <=10, <=50, <=100, <=500, <=1000, <=2000, >2000 us.
    std::array<std::uint64_t, 8> hold_histogram{};
};
LysSdkTiming GetLysSdkTiming() noexcept;
class LysCanDevice final : public ICanDevice {
public:
    explicit LysCanDevice(LysConfig config, LysSdk sdk = RealLysSdk());
    // Internal factory constructor; callers normally use MakeSharedLysChannels.
    LysCanDevice(LysConfig config, LysSdk sdk, std::shared_ptr<struct LysSharedState> shared,
                 std::size_t slot);
    ~LysCanDevice() override;
    const std::string& LogicalName() const noexcept override { return config_.logical; }
    CanBackend Backend() const noexcept override { return CanBackend::UsbCan; }
    CanCapabilities Capabilities() const override;
    Status Open() noexcept override;
    Status Close() noexcept override;
    bool IsOpen() const noexcept override { return opened_ && initialized_; }
    DeviceStatus StatusOf() const override;
    Status Send(const CanFrame& frame) noexcept override;
    Result<CanFrame> Receive(int timeout_ms) override;
    Status SetFilters(const std::vector<CanFilter>& filters) override;
    CanBusStats Stats() const override { return stats_; }
    Status RecoverFromBusOff() override;  // no automatic reset/retransmission
    LysTxOutcome LastTxOutcome() const noexcept { return tx_outcome_; }
    const LysConfig& Config() const noexcept { return config_; }
    std::uint32_t DeviceIndex() const noexcept { return index_; }
    LysIdentitySource IdentitySource() const noexcept { return identity_source_; }
    std::uint64_t TraceFailures() const noexcept { return trace_failures_; }

private:
    friend std::array<std::unique_ptr<ICanDevice>, 2>
        MakeSharedLysChannels(std::array<LysConfig, 2>, LysSdk);
    Status OpenShared() noexcept;
    Status CloseShared() noexcept;
    std::shared_ptr<struct LysSharedState> shared_;
    std::size_t shared_slot_ = 0;
    LysConfig config_;
    LysSdk sdk_;
    LysIdentitySource identity_source_ = LysIdentitySource::SdkBoardInfo;
    std::uint32_t index_ = 0;
    bool opened_ = false, initialized_ = false, started_ = false;
    LysTxOutcome tx_outcome_ = LysTxOutcome::NotSent;
    CanBusStats stats_{};
    std::vector<CanFilter> filters_;
    std::uint64_t last_ok_us_ = 0;
    ErrorCode last_error_ = ErrorCode::Ok;
    std::uint64_t trace_failures_ = 0;
    // Successful SDK Close releases these leases. Failed Close retains them;
    // process death releases kernel flock ownership, even after destructor failure.
    int ownership_dir_fd_ = -1, serial_lease_fd_ = -1, index_lease_fd_ = -1;
    void Trace(LysTraceRecord record) noexcept;
};
std::unique_ptr<ICanDevice> MakeLysCanDevice(LysConfig config, LysSdk sdk = RealLysSdk());
// One physical device, two independent logical channels in caller order. Open
// the channels before handing them to workers; close after workers have joined.
// Both configs must agree on physical identity and ownership, with distinct
// legal channels. The first Open initializes BOTH; final Close stops BOTH.
std::array<std::unique_ptr<ICanDevice>, 2> MakeSharedLysChannels(std::array<LysConfig, 2> configs,
                                                                 LysSdk sdk = RealLysSdk());
}  // namespace km3
