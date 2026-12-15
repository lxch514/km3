#include "km3/hal/lys_can_device.hpp"

#include "km3/clock.hpp"
#include "lys_usb_identity.hpp"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <sys/file.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace km3 {
namespace {
// The vendor also has internal threads. Serialization is a conservative API
// boundary, not a proof of SDK thread safety or a hard bound on libusb calls.
std::mutex sdk_mutex;
std::mutex lifecycle_mutex;
struct Claim {
    const LysCanDevice* owner = nullptr;
    std::string serial;
    LysIdentitySource source = LysIdentitySource::SdkBoardInfo;
};
std::array<Claim, 64> claims;
// A discovery Close failure must not release the index for another process.
// Keep its fd until process death; recovery requires restarting the failed helper.
std::array<int, 64> orphan_leases = [] {
    std::array<int, 64> fds{};
    fds.fill(-1);
    return fds;
}();
std::array<int, 64> orphan_serial_leases = [] {
    std::array<int, 64> fds{};
    fds.fill(-1);
    return fds;
}();
std::array<bool, 64> orphan_indices{};
class OwnedFd {
public:
    explicit OwnedFd(int fd = -1) : fd_(fd) {}
    ~OwnedFd() {
        if (fd_ >= 0)
            ::close(fd_);
    }
    OwnedFd(const OwnedFd&) = delete;
    OwnedFd& operator=(const OwnedFd&) = delete;
    OwnedFd(OwnedFd&& other) noexcept : fd_(other.Release()) {}
    OwnedFd& operator=(OwnedFd&& other) noexcept {
        if (this != &other) {
            if (fd_ >= 0)
                ::close(fd_);
            fd_ = other.Release();
        }
        return *this;
    }
    int Get() const { return fd_; }
    int Release() {
        const int fd = fd_;
        fd_ = -1;
        return fd;
    }

private:
    int fd_;
};
// Walk every component using openat/O_NOFOLLOW, never follow a symlink. Ancestors
// may be readable but not writable by others, except root-owned sticky /tmp.
int OpenOwnershipDirectory(const std::string& path) {
    if (path.size() < 2 || path.size() > 4095 || path.front() != '/' || path.back() == '/' ||
        path.find('\0') != std::string::npos)
        return -1;
    OwnedFd current(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (current.Get() < 0)
        return -1;
    std::size_t start = 1;
    while (start < path.size()) {
        const auto end = path.find('/', start);
        const auto component = path.substr(start, end == std::string::npos ? end : end - start);
        if (component.empty() || component == "." || component == "..")
            return -1;
        OwnedFd next(::openat(current.Get(), component.c_str(),
                              O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        struct stat info {};
        if (next.Get() < 0 || ::fstat(next.Get(), &info) != 0 || !S_ISDIR(info.st_mode))
            return -1;
        const bool last = end == std::string::npos;
        if (last) {
            if (info.st_uid != ::geteuid() || (info.st_mode & 0777) != 0700)
                return -1;
        } else if ((info.st_mode & 0022) != 0 && !(info.st_uid == 0 && (info.st_mode & S_ISVTX)))
            return -1;
        current = std::move(next);
        if (last)
            break;
        start = end + 1;
    }
    return current.Release();
}
bool SameDirectory(const std::string& path, int fd) {
    if (fd < 0)
        return path.empty();
    OwnedFd current(OpenOwnershipDirectory(path));
    struct stat held {
    }, actual{};
    return current.Get() >= 0 && ::fstat(fd, &held) == 0 && ::fstat(current.Get(), &actual) == 0 &&
           held.st_dev == actual.st_dev && held.st_ino == actual.st_ino;
}
constexpr char kLeaseMarker[] = "km3-lys-ownership-v1\n";
// Returns fd>=0 on success, -2 when another cooperating holder owns the lease,
// -1 for malformed/stale/unsafe files. Lock files persist; content is a version
// marker, never a PID whose staleness could be mistaken for kernel ownership.
int AcquireLease(const LysConfig& config, int dir_fd, const std::string& name) {
    if (dir_fd < 0)
        return -3;  // fake SDK with explicitly disabled filesystem leases
    if (!SameDirectory(config.ownership_directory, dir_fd))
        return -1;
    bool created = true;
    OwnedFd fd(
        ::openat(dir_fd, name.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (fd.Get() < 0 && errno == EEXIST) {
        created = false;
        fd = OwnedFd(::openat(dir_fd, name.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    }
    struct stat file {
    }, entry{};
    if (fd.Get() < 0 || ::fstat(fd.Get(), &file) != 0 || !S_ISREG(file.st_mode) ||
        file.st_uid != ::geteuid() || (file.st_mode & 0777) != 0600 || file.st_nlink != 1)
        return -1;
    if (::flock(fd.Get(), LOCK_EX | LOCK_NB) != 0)
        return errno == EWOULDBLOCK || errno == EAGAIN ? -2 : -1;
    if (created) {
        if (::write(fd.Get(), kLeaseMarker, sizeof(kLeaseMarker) - 1) != sizeof(kLeaseMarker) - 1)
            return -1;
    } else {
        char marker[sizeof(kLeaseMarker)]{};
        const auto length = ::pread(fd.Get(), marker, sizeof(marker), 0);
        if (length != sizeof(kLeaseMarker) - 1 ||
            std::memcmp(marker, kLeaseMarker, sizeof(kLeaseMarker) - 1) != 0)
            return -1;
    }
    // Reject an unlinked/replaced lock inode or renamed/replaced guard directory.
    if (::fstatat(dir_fd, name.c_str(), &entry, AT_SYMLINK_NOFOLLOW) != 0 ||
        entry.st_ino != file.st_ino || entry.st_dev != file.st_dev || entry.st_nlink != 1 ||
        !SameDirectory(config.ownership_directory, dir_fd))
        return -1;
    return fd.Release();
}
bool SameLease(int dir_fd, int lease_fd, const std::string& name) {
    if (dir_fd < 0)
        return lease_fd < 0;
    struct stat held {
    }, entry{};
    return lease_fd >= 0 && ::fstat(lease_fd, &held) == 0 &&
           ::fstatat(dir_fd, name.c_str(), &entry, AT_SYMLINK_NOFOLLOW) == 0 &&
           S_ISREG(entry.st_mode) && entry.st_uid == ::geteuid() &&
           (entry.st_mode & 0777) == 0600 && entry.st_nlink == 1 && held.st_ino == entry.st_ino &&
           held.st_dev == entry.st_dev;
}
std::string SerialLeaseName(const LysConfig& config) {
    constexpr char hex[] = "0123456789abcdef";
    std::string name = "serial-" + std::to_string(config.device_type) + "-";
    for (const char byte : config.serial) {
        name += hex[static_cast<unsigned char>(byte) >> 4];
        name += hex[static_cast<unsigned char>(byte) & 15];
    }
    return name + ".lock";
}
std::string IndexLeaseName(const LysConfig& config, UINT index) {
    return "index-" + std::to_string(config.device_type) + "-" + std::to_string(index) + ".lock";
}
ErrorCode LeaseError(int result) {
    return result == -2 ? ErrorCode::EDeviceBusy : ErrorCode::EInvalidConfig;
}
std::atomic<std::uint64_t> calls{0}, admission_timeouts{0}, overruns{0}, max_hold_us{0};
std::array<std::atomic<std::uint64_t>, 8> histogram{};
struct CallResult {
    UINT value = 0;
    bool invoked = false;
    bool overrun = false;
};
template <class Function>
CallResult Call(const LysConfig& config, Function fn) noexcept {
    std::unique_lock<std::mutex> lock(sdk_mutex, std::defer_lock);
    const auto admission_deadline = MonotonicUs() + config.lock_timeout_us;
    // Use the ordinary mutex try-lock API: the deployed compiler's timed_mutex
    // selects pthread_mutex_clocklock, which this host's TSan does not intercept.
    while (!lock.try_lock()) {
        if (MonotonicUs() >= admission_deadline) {
            ++admission_timeouts;
            return {};
        }
        std::this_thread::yield();
    }
    const auto start = MonotonicUs();
    const UINT value = static_cast<UINT>(fn());
    const auto call_elapsed = MonotonicUs() - start;
    lock.unlock();
    // Conservative acquire-to-unlock observation, including timestamp overhead.
    // Metrics are updated after unlock so instrumentation cannot extend the hold.
    const auto elapsed = MonotonicUs() - start;
    ++calls;
    const std::uint64_t bounds[] = {1, 10, 50, 100, 500, 1000, 2000};
    std::size_t bucket = 0;
    while (bucket < 7 && elapsed > bounds[bucket]) ++bucket;
    ++histogram[bucket];
    auto previous = max_hold_us.load();
    while (elapsed > previous && !max_hold_us.compare_exchange_weak(previous, elapsed)) {
    }
    const bool overrun = call_elapsed > config.call_budget_us;
    if (overrun)
        ++overruns;
    return {value, true, overrun};
}
ErrorCode Checked(CallResult r) {
    return !r.invoked ? ErrorCode::EDeviceBusy
                      : (r.value == LCAN_STATUS_OK ? ErrorCode::Ok : ErrorCode::EDeviceError);
}
bool ValidConfig(const LysConfig& c) {
    // Only the verified vendor timing pair is shipped. Other timing words require
    // a supplier table, not accepting a baud label that the hardware may ignore.
    const bool capability = c.capability_source == LysCapabilitySource::SdkBoardInfo
                                ? c.fixed_fd2_physical_port.empty()
                                : c.capability_source == LysCapabilitySource::UserConfiguredFd2 &&
                                      c.device_type == 41 && c.serial.empty() &&
                                      !c.fixed_fd2_physical_port.empty();
    return capability &&
           ((c.device_type == 41 && c.channel < 2) || (c.device_type == 43 && c.channel == 0)) &&
           c.scan_limit > 0 && c.scan_limit <= 64 && c.nominal_bitrate == 1000000 &&
           c.data_bitrate == 5000000 && c.nominal_timing == 0x01400106 &&
           c.data_timing == 0x00800001 && c.lock_timeout_us > 0 && c.lock_timeout_us <= 1000000 &&
           c.call_budget_us > 0 && (c.mode == LysMode::Classic || c.mode == LysMode::Fd);
}
bool Complete(const LysSdk& s) {
    return s.open && s.close && (s.identity || s.board_info) && s.init && s.start && s.stop &&
           s.transmit && s.transmit_fd && s.receive && s.receive_fd;
}
bool ConfigureCapability(const LysConfig& c, const LysSdk& sdk) {
    const bool fixed = c.capability_source == LysCapabilitySource::UserConfiguredFd2;
    if (fixed && (!sdk.identity || !sdk.configure_ownership || !sdk.prepare_selection ||
                  !sdk.configure_fixed_fd2))
        return false;
    return !sdk.configure_fixed_fd2 ||
           Checked(Call(c, [&] {
               return sdk.configure_fixed_fd2(fixed ? c.fixed_fd2_physical_port.c_str() : nullptr)
                          ? LCAN_STATUS_OK
                          : LCAN_STATUS_ERR;
           })) == ErrorCode::Ok;
}
std::string Serial(const LCAN_BOARD_INFO& info) {
    return std::string(info.serialNumber, strnlen(info.serialNumber, sizeof(info.serialNumber)));
}
bool ValidSerial(const std::string& serial) {
    return !serial.empty() && serial.size() <= 63 &&
           std::all_of(serial.begin(), serial.end(), [](unsigned char byte) {
               return byte >= 33 && byte <= 126 && byte != '?' && byte != '"' && byte != '\\';
           });
}
bool ReadIdentity(const LysSdk& sdk, UINT type, UINT index, std::string& serial,
                  LysIdentitySource& source) {
    char raw[64]{};
    if (!sdk.identity || !sdk.identity(type, index, raw, sizeof(raw), &source))
        return false;
    const auto length = strnlen(raw, sizeof(raw));
    if (length == sizeof(raw) ||
        (source != LysIdentitySource::UsbSerialDescriptor &&
         source != LysIdentitySource::UniqueDevice && source != LysIdentitySource::Unavailable))
        return false;
    serial.assign(raw, length);
    return ValidSerial(serial) || (serial.empty() && (source == LysIdentitySource::UniqueDevice ||
                                                      source == LysIdentitySource::Unavailable));
}
bool ValidFdLength(unsigned length) {
    return length <= 8 || length == 12 || length == 16 || length == 20 || length == 24 ||
           length == 32 || length == 48 || length == 64;
}
LysTraceRecord RawTrace(const LCAN_CANFD_OBJ& raw) {
    LysTraceRecord result;
    result.id = raw.id;
    result.sdk_timestamp = raw.timeStamp;
    result.dlc = raw.dataLen;
    result.raw_flags = raw.flag;
    result.send_type = raw.sendType;
    result.extended = raw.externFlag;
    result.remote = raw.remoteFlag;
    result.fd = true;
    std::copy_n(raw.data, 64, result.data.begin());
    return result;
}
LysTraceRecord RawTrace(const LCAN_CAN_OBJ& raw) {
    LysTraceRecord result;
    result.id = raw.id;
    result.sdk_timestamp = raw.timeStamp;
    result.dlc = raw.dataLen;
    result.time_flag = raw.timeFlag;
    result.send_type = raw.sendType;
    result.extended = raw.externFlag;
    result.remote = raw.remoteFlag;
    std::copy_n(raw.data, 8, result.data.begin());
    return result;
}
// lifecycle_mutex is held by callers. Per-index flock MUST precede SDK Open.
// Legacy injected tables skip leased indices. The real USB provider instead
// acquires physical topology ownership before any genuine USB Open/reset.
// Serial leases reject a second owner of the desired identity before discovery.
Result<std::vector<LysModule>> Scan(const LysConfig& c, const LysSdk& sdk, bool owned_ok,
                                    int dir_fd, OwnedFd* matching_lease = nullptr,
                                    unsigned* orphaned_index = nullptr,
                                    LysEnumerationDiagnostic* diagnostic = nullptr) {
    std::vector<LysModule> modules;
    bool skipped_busy = false;
    for (UINT index = 0; index < c.scan_limit; ++index) {
        if (diagnostic) {
            diagnostic->device_index = index;
            diagnostic->stage = LysEnumerationStage::Ownership;
            diagnostic->raw_status = 0;
            diagnostic->invoked = false;
            diagnostic->open_invoked = diagnostic->close_invoked = false;
            diagnostic->open_status = diagnostic->close_status = 0;
            diagnostic->usb = {};
        }
        if (orphan_indices[index])
            return Result<std::vector<LysModule>>::Err(ErrorCode::EDeviceError);
        if (claims[index].owner) {
            if (!owned_ok)
                return Result<std::vector<LysModule>>::Err(ErrorCode::EDeviceBusy);
            modules.push_back({index, claims[index].serial, claims[index].source});
            continue;
        }
        // Only injected/legacy SDKs use cross-process ordinal leases. Real USB
        // ownership is acquired by physical bus/port BEFORE public libusb_open;
        // skipping a stale ordinal here could hide the other physical module.
        int leased = -3;
        if (!sdk.configure_ownership) {
            leased = AcquireLease(c, dir_fd, IndexLeaseName(c, index));
            if (leased == -2) {
                if (!owned_ok)
                    return Result<std::vector<LysModule>>::Err(ErrorCode::EDeviceBusy);
                skipped_busy = true;
                continue;
            }
            if (leased == -1)
                return Result<std::vector<LysModule>>::Err(ErrorCode::EInvalidConfig);
        } else if (!SameDirectory(c.ownership_directory, dir_fd)) {
            return Result<std::vector<LysModule>>::Err(ErrorCode::EInvalidConfig);
        }
        OwnedFd lease(leased >= 0 ? leased : -1);
        const auto opened = Call(c, [&] {
            const UINT result = sdk.open(c.device_type, index);
            if (diagnostic && sdk.identity_diagnostic)
                sdk.identity_diagnostic(c.device_type, index, &diagnostic->usb);
            return result;
        });
        if (diagnostic) {
            diagnostic->stage = LysEnumerationStage::Open;
            diagnostic->raw_status = diagnostic->open_status = opened.value;
            diagnostic->invoked = diagnostic->open_invoked = opened.invoked;
        }
        if (!opened.invoked)
            return Result<std::vector<LysModule>>::Err(ErrorCode::EDeviceBusy);
        if (sdk.configure_ownership && opened.value == detail::kLysPhysicalPortBusy) {
            if (!owned_ok)
                return Result<std::vector<LysModule>>::Err(ErrorCode::EDeviceBusy);
            skipped_busy = true;
            continue;
        }
        if (opened.value == LCAN_STATUS_ERR || opened.value == LCAN_STATUS_OFFLINE)
            continue;
        if (opened.value != LCAN_STATUS_OK)
            return Result<std::vector<LysModule>>::Err(ErrorCode::EDeviceError);
        std::string serial;
        std::uint8_t channel_count = 0;
        bool board_info_invoked = false;
        UINT board_info_status = 0;
        LysIdentitySource source = LysIdentitySource::SdkBoardInfo;
        CallResult read;
        if (sdk.identity) {
            // USB identity is already captured from the exact SDK-opened handle.
            // The supplied Mini getter is optional/unsupported and can block on
            // custom USB queries; do not invoke it merely to ignore its result.
            read = Call(c, [&] {
                return ReadIdentity(sdk, c.device_type, index, serial, source) ? LCAN_STATUS_OK
                                                                               : LCAN_STATUS_ERR;
            });
            if (diagnostic)
                diagnostic->stage = LysEnumerationStage::UsbIdentity;
        } else {
            LCAN_BOARD_INFO info{};
            read = Call(c, [&] { return sdk.board_info(c.device_type, index, &info); });
            board_info_invoked = read.invoked;
            board_info_status = read.value;
            if (Checked(read) == ErrorCode::Ok)
                serial = Serial(info);
            if (diagnostic)
                diagnostic->stage = LysEnumerationStage::BoardInfo;
        }
        if (c.device_type == 41 && Checked(read) == ErrorCode::Ok &&
            c.capability_source == LysCapabilitySource::SdkBoardInfo) {
            LCAN_BOARD_INFO info{};
            read = Call(c, [&] { return sdk.board_info(c.device_type, index, &info); });
            board_info_invoked = read.invoked;
            board_info_status = read.value;
            if (Checked(read) == ErrorCode::Ok)
                channel_count = info.can_Num;
            if (diagnostic)
                diagnostic->stage = LysEnumerationStage::BoardInfo;
        }
        if (diagnostic) {
            diagnostic->raw_status = read.value;
            diagnostic->invoked = read.invoked;
        }
        const auto closed = Call(c, [&] { return sdk.close(c.device_type, index); });
        if (diagnostic) {
            diagnostic->close_status = closed.value;
            diagnostic->close_invoked = closed.invoked;
            if (Checked(read) == ErrorCode::Ok) {
                diagnostic->stage = LysEnumerationStage::Close;
                diagnostic->raw_status = closed.value;
                diagnostic->invoked = closed.invoked;
            }
        }
        if (Checked(closed) != ErrorCode::Ok) {
            orphan_indices[index] = true;
            if (orphaned_index)
                *orphaned_index = index;
            orphan_leases[index] = lease.Release();
            return Result<std::vector<LysModule>>::Err(ErrorCode::EDeviceError);
        }
        if (Checked(read) != ErrorCode::Ok)
            return Result<std::vector<LysModule>>::Err(ErrorCode::EDeviceError);
        if (!ValidSerial(serial) && !(c.device_type == 41 && serial.empty())) {
            if (diagnostic) {
                diagnostic->stage = LysEnumerationStage::Serial;
                diagnostic->raw_status = 0;
                diagnostic->invoked = false;
            }
            return Result<std::vector<LysModule>>::Err(ErrorCode::EInvalidConfig);
        }
        if (matching_lease && serial == c.serial)
            *matching_lease = std::move(lease);
        modules.push_back({index, std::move(serial), source, c.device_type, channel_count,
                           c.capability_source, board_info_invoked, board_info_status});
    }
    // Busy during discovery may be a transient probe, not an absent identity.
    if (skipped_busy && std::none_of(modules.begin(), modules.end(), [&](const LysModule& module) {
            return module.serial == c.serial;
        }))
        return Result<std::vector<LysModule>>::Err(ErrorCode::EDeviceBusy);
    return Result<std::vector<LysModule>>::Ok(std::move(modules));
}
}  // namespace

const char* LysIdentitySourceName(LysIdentitySource source) noexcept {
    if (source == LysIdentitySource::UniqueDevice)
        return "未登记序列号，按唯一设备绑定";
    if (source == LysIdentitySource::Unavailable)
        return "序列号不可用";
    return source == LysIdentitySource::UsbSerialDescriptor ? "USB iSerialNumber" : "SDK BoardInfo";
}
const char* LysCapabilitySourceName(LysCapabilitySource source) noexcept {
    return source == LysCapabilitySource::UserConfiguredFd2 ? "UserConfiguredFD2" : "SDK BoardInfo";
}
const char* LysEnumerationStageName(LysEnumerationStage stage) noexcept {
    switch (stage) {
    case LysEnumerationStage::Validation:
        return "配置校验";
    case LysEnumerationStage::SdkAvailability:
        return "SDK 可用性";
    case LysEnumerationStage::Ownership:
        return "设备占用检查";
    case LysEnumerationStage::Selection:
        return "USB 元数据预检";
    case LysEnumerationStage::Open:
        return "SDK Open";
    case LysEnumerationStage::UsbIdentity:
        return "USB 身份捕获";
    case LysEnumerationStage::BoardInfo:
        return "SDK BoardInfo 查询";
    case LysEnumerationStage::Close:
        return "SDK Close";
    case LysEnumerationStage::Serial:
        return "序列号校验";
    case LysEnumerationStage::CandidateCount:
        return "USB 候选数量核对";
    case LysEnumerationStage::Complete:
        return "完成";
    }
    return "未知阶段";
}
const char* LysUsbIdentityFailureName(LysUsbIdentityFailure failure) noexcept {
    switch (failure) {
    case LysUsbIdentityFailure::None:
        return "无";
    case LysUsbIdentityFailure::Precondition:
        return "身份桥接前置条件失败";
    case LysUsbIdentityFailure::NoCapture:
        return "未捕获到 SDK USB 句柄";
    case LysUsbIdentityFailure::UnexpectedCaller:
        return "USB Open 调用来源不符";
    case LysUsbIdentityFailure::RepeatedOpen:
        return "SDK 重复调用 USB Open";
    case LysUsbIdentityFailure::ConcurrentOpen:
        return "SDK 其他线程调用 USB Open";
    case LysUsbIdentityFailure::DeviceDescriptor:
        return "USB 设备描述符无效";
    case LysUsbIdentityFailure::PhysicalPath:
        return "USB 物理路径无效";
    case LysUsbIdentityFailure::PhysicalLease:
        return "USB 物理路径租约无效或被占用";
    case LysUsbIdentityFailure::UsbOpen:
        return "原始 USB Open 失败";
    case LysUsbIdentityFailure::HandleDevice:
        return "USB 句柄与设备不符";
    case LysUsbIdentityFailure::SerialDescriptor:
        return "USB 序列号描述符无效";
    case LysUsbIdentityFailure::SerialMismatch:
        return "USB 序列号不匹配";
    case LysUsbIdentityFailure::LeaseChanged:
        return "USB 物理路径租约已改变";
    case LysUsbIdentityFailure::SdkOpenFailedAfterHandoff:
        return "USB 句柄交付后 SDK Open 失败";
    }
    return "未知原因";
}
LysSdk RealLysSdk() noexcept {
#if defined(KM3_WITH_LYS_SDK) && (defined(__aarch64__) || defined(KM3_LYS_USB_IDENTITY_TEST))
    if (!detail::PrepareLysUsbIdentity())
        return {};  // unsupported binding/missing symbols is an error, not zero modules
    return {detail::OpenLysWithUsbIdentity,
            detail::CloseLysWithUsbIdentity,
            LCAN_BoardInfoGet,
            LCAN_InitCANFD,
            LCAN_Start,
            LCAN_Stop,
            LCAN_Transmit,
            LCAN_TransmitFD,
            LCAN_Receive,
            LCAN_ReceiveFD,
            true,
            detail::ReadLysUsbIdentity,
            detail::ConfigureLysUsbOwnership,
            detail::PrepareLysSelection,
            detail::ReadLysUsbIdentityDiagnostic,
            detail::ConfigureLysFixedFd2};
#else
    return {};  // Host cannot accidentally execute SDK USB calls.
#endif
}
LysSdkTiming GetLysSdkTiming() noexcept {
    LysSdkTiming result;
    result.calls = calls.load();
    result.admission_timeouts = admission_timeouts.load();
    result.overruns = overruns.load();
    result.max_hold_us = max_hold_us.load();
    for (std::size_t i = 0; i < histogram.size(); ++i)
        result.hold_histogram[i] = histogram[i].load();
    return result;
}
Result<std::vector<LysModule>> EnumerateLysModules(const LysConfig& c, const LysSdk& sdk,
                                                   LysEnumerationDiagnostic* diagnostic) {
    if (diagnostic) {
        *diagnostic = {};
        diagnostic->device_type = c.device_type;
    }
    if (!ValidConfig(c))
        return Result<std::vector<LysModule>>::Err(ErrorCode::EInvalidConfig);
    if (diagnostic)
        diagnostic->stage = LysEnumerationStage::SdkAvailability;
    if (!sdk.open || !sdk.close || (!sdk.identity && !sdk.board_info) ||
        (c.device_type == 41 && c.capability_source == LysCapabilitySource::SdkBoardInfo &&
         !sdk.board_info))
        return Result<std::vector<LysModule>>::Err(ErrorCode::EDeviceOffline);
    if (diagnostic)
        diagnostic->stage = LysEnumerationStage::Ownership;
    OwnedFd directory(
        c.ownership_directory.empty() ? -1 : OpenOwnershipDirectory(c.ownership_directory));
    if ((!c.ownership_directory.empty() && directory.Get() < 0) ||
        (sdk.requires_ownership && directory.Get() < 0))
        return Result<std::vector<LysModule>>::Err(ErrorCode::EInvalidConfig);
    std::lock_guard<std::mutex> lifecycle(lifecycle_mutex);
    if (sdk.configure_ownership) {
        const auto configured = Call(c, [&] {
            return sdk.configure_ownership(directory.Get()) ? LCAN_STATUS_OK : LCAN_STATUS_ERR;
        });
        if (diagnostic) {
            diagnostic->raw_status = configured.value;
            diagnostic->invoked = configured.invoked;
        }
        if (Checked(configured) != ErrorCode::Ok)
            return Result<std::vector<LysModule>>::Err(ErrorCode::EInvalidConfig);
    }
    if (!ConfigureCapability(c, sdk))
        return Result<std::vector<LysModule>>::Err(ErrorCode::EInvalidConfig);
    UINT count = 0;
    if (sdk.prepare_selection) {
        const auto preflight =
            Call(c, [&] { return sdk.prepare_selection(c.device_type, nullptr, &count); });
        if (diagnostic) {
            diagnostic->stage = LysEnumerationStage::Selection;
            diagnostic->raw_status = preflight.value;
            diagnostic->invoked = preflight.invoked;
        }
        if (!preflight.invoked || preflight.value == detail::kLysPhysicalPortBusy)
            return Result<std::vector<LysModule>>::Err(ErrorCode::EDeviceBusy);
        if (Checked(preflight) != ErrorCode::Ok)
            return Result<std::vector<LysModule>>::Err(ErrorCode::EDeviceError);
    }
    if (c.capability_source == LysCapabilitySource::UserConfiguredFd2 && count != 1)
        return Result<std::vector<LysModule>>::Err(ErrorCode::EConfigConflict);
    auto modules = Scan(c, sdk, false, directory.Get(), nullptr, nullptr, diagnostic);
    if (sdk.prepare_selection && modules && modules.value().size() != count) {
        if (diagnostic) {
            diagnostic->stage = LysEnumerationStage::CandidateCount;
            diagnostic->raw_status = 0;
            diagnostic->invoked = false;
        }
        return Result<std::vector<LysModule>>::Err(ErrorCode::EConfigConflict);
    }
    if (modules && diagnostic) {
        diagnostic->stage = LysEnumerationStage::Complete;
        diagnostic->raw_status = 0;
        diagnostic->invoked = false;
    }
    return modules;
}
// Lifecycle state is shared, SDK calls still use the process-global SDK mutex.
// Workers own individual logical devices; lifecycle is completed before workers
// start and after they join. A failed final Close has no implicit retry.
struct LysSharedState {
    std::array<LysConfig, 2> configs;
    LysSdk sdk;
    std::array<bool, 2> attached{}, started{};
    bool ready = false, attempted = false, close_attempted = false;
    std::uint32_t index = 0;
    LysIdentitySource source = LysIdentitySource::SdkBoardInfo;
    std::string serial;
    int directory = -1, serial_lease = -1, index_lease = -1;
};
LysCanDevice::LysCanDevice(LysConfig c, LysSdk sdk, std::shared_ptr<LysSharedState> shared,
                           std::size_t slot)
    : shared_(std::move(shared)), shared_slot_(slot), config_(std::move(c)), sdk_(sdk) {}
Status LysCanDevice::OpenShared() noexcept {
    std::lock_guard<std::mutex> lifecycle(lifecycle_mutex);
    auto& state = *shared_;
    if (opened_ || state.attached[shared_slot_])
        return Status(ErrorCode::EDeviceBusy);
    if (state.ready) {
        state.attached[shared_slot_] = true;
        index_ = state.index;
        identity_source_ = state.source;
        opened_ = initialized_ = true;
        last_ok_us_ = MonotonicUs();
        return Status::Ok();
    }
    if (state.attempted)
        return Status(ErrorCode::EDeviceError);
    const auto& a = state.configs[0];
    const auto& b = state.configs[1];
    if (!ValidConfig(a) || !ValidConfig(b) || a.device_type != 41 ||
        a.device_type != b.device_type || a.channel == b.channel || a.serial != b.serial ||
        a.ownership_directory != b.ownership_directory ||
        a.capability_source != b.capability_source ||
        a.fixed_fd2_physical_port != b.fixed_fd2_physical_port ||
        (a.capability_source == LysCapabilitySource::UserConfiguredFd2 &&
         (a.mode != LysMode::Classic || b.mode != LysMode::Fd)) ||
        (!a.serial.empty() && !ValidSerial(a.serial)))
        return Status(ErrorCode::EInvalidConfig);
    if (!Complete(sdk_) || !sdk_.prepare_selection ||
        (a.capability_source == LysCapabilitySource::SdkBoardInfo && !sdk_.board_info))
        return Status(ErrorCode::EDeviceOffline);
    OwnedFd directory(
        a.ownership_directory.empty() ? -1 : OpenOwnershipDirectory(a.ownership_directory));
    if ((!a.ownership_directory.empty() && directory.Get() < 0) ||
        (sdk_.requires_ownership && directory.Get() < 0))
        return Status(ErrorCode::EInvalidConfig);
    if (sdk_.configure_ownership &&
        Checked(Call(a, [&] {
            return sdk_.configure_ownership(directory.Get()) ? LCAN_STATUS_OK : LCAN_STATUS_ERR;
        })) != ErrorCode::Ok)
        return Status(ErrorCode::EInvalidConfig);
    if (!ConfigureCapability(a, sdk_))
        return Status(ErrorCode::EInvalidConfig);
    const int leased = AcquireLease(a, directory.Get(), SerialLeaseName(a));
    if (leased == -1 || leased == -2)
        return Status(LeaseError(leased));
    OwnedFd serial_lease(leased >= 0 ? leased : -1), index_lease;
    UINT count = 0;
    const auto preflight =
        Call(a, [&] { return sdk_.prepare_selection(a.device_type, a.serial.c_str(), &count); });
    if (!preflight.invoked || preflight.value == detail::kLysPhysicalPortBusy)
        return Status(ErrorCode::EDeviceBusy);
    if (preflight.value != LCAN_STATUS_OK)
        return Status(ErrorCode::EConfigConflict);
    if (count == 0)
        return Status(ErrorCode::ENotFound);
    if (a.serial.empty() && count != 1)
        return Status(ErrorCode::EInvalidConfig);
    // Metadata cannot provide an SDK ordinal. Only the actual SDK open hook may
    // accept the selected physical path. Nonselected indices never open USB.
    state.attempted = true;
    bool found = false;
    ErrorCode error = ErrorCode::ENotFound;
    for (UINT index = 0; index < a.scan_limit; ++index) {
        if (claims[index].owner || orphan_indices[index]) {
            error = ErrorCode::EDeviceBusy;
            break;
        }
        const int index_fd = sdk_.configure_ownership
                                 ? -3
                                 : AcquireLease(a, directory.Get(), IndexLeaseName(a, index));
        if (index_fd == -1 || index_fd == -2) {
            error = LeaseError(index_fd);
            break;
        }
        OwnedFd candidate_lease(index_fd >= 0 ? index_fd : -1);
        const auto opened = Call(a, [&] { return sdk_.open(a.device_type, index); });
        if (!opened.invoked || opened.value == detail::kLysPhysicalPortBusy) {
            error = ErrorCode::EDeviceBusy;
            break;
        }
        if (opened.value == LCAN_STATUS_ERR || opened.value == LCAN_STATUS_OFFLINE)
            continue;
        if (Checked(opened) != ErrorCode::Ok) {
            error = ErrorCode::EDeviceError;
            break;
        }
        state.index = index;
        index_ = index;
        index_lease = std::move(candidate_lease);
        found = true;
        break;
    }
    if (!found)
        return Status(error);
    state.directory = directory.Release();
    state.serial_lease = serial_lease.Release();
    state.index_lease = index_lease.Release();
    claims[index_] = {this, a.serial};
    LCAN_BOARD_INFO info{};
    CallResult result;
    error = ErrorCode::Ok;
    if (a.capability_source == LysCapabilitySource::SdkBoardInfo) {
        result = Call(a, [&] { return sdk_.board_info(a.device_type, index_, &info); });
        error = Checked(result);
        // can_Num is the public type41 BoardInfo response, not a fabricated model
        // constant. A single-channel physical product must never initialize channel1.
        if (error == ErrorCode::Ok && info.can_Num < 2)
            error = ErrorCode::EConfigConflict;
    }
    if (error == ErrorCode::Ok && sdk_.identity) {
        result = Call(a, [&] {
            return ReadIdentity(sdk_, a.device_type, index_, state.serial, state.source)
                       ? LCAN_STATUS_OK
                       : LCAN_STATUS_ERR;
        });
        error = Checked(result);
    } else if (error == ErrorCode::Ok) {
        state.serial = Serial(info);
        if (!state.serial.empty() && !ValidSerial(state.serial))
            error = ErrorCode::EInvalidConfig;
        state.source = state.serial.empty() ? LysIdentitySource::UniqueDevice
                                            : LysIdentitySource::SdkBoardInfo;
    }
    if (error == ErrorCode::Ok && !a.serial.empty() && state.serial != a.serial)
        error = ErrorCode::EConfigConflict;
    if (error == ErrorCode::Ok && state.serial.empty() && count != 1)
        error = ErrorCode::EConfigConflict;
    if (error == ErrorCode::Ok &&
        (!SameDirectory(a.ownership_directory, state.directory) ||
         !SameLease(state.directory, state.serial_lease, SerialLeaseName(a)) ||
         (!sdk_.configure_ownership &&
          !SameLease(state.directory, state.index_lease, IndexLeaseName(a, index_)))))
        error = ErrorCode::EInvalidConfig;
    for (std::size_t slot = 0; slot < 2 && error == ErrorCode::Ok; ++slot) {
        const auto& channel = state.configs[slot];
        LCAN_INITFD_CONFIG init{};
        init.abitBaudHz = channel.nominal_bitrate;
        init.dbitBaudHz = channel.data_bitrate;
        init.abit_timing = channel.nominal_timing;
        init.dbit_timing = channel.data_timing;
        init.fdEn = channel.mode == LysMode::Fd;
        init.isoEn = 1;
        // Type41 InitCAN returns failure. Both classic and FD use InitCANFD;
        // fdEn=0 selects classic arbitration timing in the audited SDK dispatch.
        error = Checked(Call(channel, [&] {
            return sdk_.init(channel.device_type, index_, channel.channel, &init);
        }));
        if (error == ErrorCode::Ok) {
            error = Checked(Call(
                channel, [&] { return sdk_.start(channel.device_type, index_, channel.channel); }));
            state.started[slot] = error == ErrorCode::Ok;
        }
    }
    claims[index_].serial = state.serial;
    claims[index_].source = state.source;
    if (error != ErrorCode::Ok) {
        // Roll back once; a failed close retains ALL leases until process death.
        for (std::size_t slot = 0; slot < 2; ++slot)
            if (state.started[slot]) {
                const auto& channel = state.configs[slot];
                Call(channel,
                     [&] { return sdk_.stop(channel.device_type, index_, channel.channel); });
                state.started[slot] = false;
            }
        state.close_attempted = true;
        const auto closed = Checked(Call(a, [&] { return sdk_.close(a.device_type, index_); }));
        if (closed == ErrorCode::Ok) {
            claims[index_] = {};
            if (state.index_lease >= 0)
                ::close(state.index_lease);
            if (state.serial_lease >= 0)
                ::close(state.serial_lease);
            if (state.directory >= 0)
                ::close(state.directory);
            state.index_lease = state.serial_lease = state.directory = -1;
        } else
            orphan_indices[index_] = true;
        last_error_ = error;
        return Status(error);
    }
    state.ready = true;
    state.attached[shared_slot_] = true;
    identity_source_ = state.source;
    opened_ = initialized_ = true;
    last_ok_us_ = MonotonicUs();
    last_error_ = ErrorCode::Ok;
    return Status::Ok();
}
Status LysCanDevice::CloseShared() noexcept {
    std::lock_guard<std::mutex> lifecycle(lifecycle_mutex);
    auto& state = *shared_;
    if (!opened_)
        return Status::Ok();
    opened_ = initialized_ = false;
    state.attached[shared_slot_] = false;
    if (state.attached[0] || state.attached[1] || state.close_attempted)
        return Status::Ok();
    state.ready = false;
    state.close_attempted = true;
    ErrorCode error = ErrorCode::Ok;
    for (std::size_t slot = 0; slot < 2; ++slot)
        if (state.started[slot]) {
            const auto& channel = state.configs[slot];
            const auto stopped = Checked(Call(channel, [&] {
                return sdk_.stop(channel.device_type, state.index, channel.channel);
            }));
            if (stopped != ErrorCode::Ok)
                error = stopped;
            state.started[slot] = false;
        }
    const auto& a = state.configs[0];
    const auto closed = Checked(Call(a, [&] { return sdk_.close(a.device_type, state.index); }));
    if (closed == ErrorCode::Ok) {
        claims[state.index] = {};
        if (state.index_lease >= 0)
            ::close(state.index_lease);
        if (state.serial_lease >= 0)
            ::close(state.serial_lease);
        if (state.directory >= 0)
            ::close(state.directory);
        state.index_lease = state.serial_lease = state.directory = -1;
    } else {
        orphan_indices[state.index] = true;
        error = closed;
    }
    last_error_ = error;
    return Status(error);
}
std::array<std::unique_ptr<ICanDevice>, 2> MakeSharedLysChannels(std::array<LysConfig, 2> configs,
                                                                 LysSdk sdk) {
    auto state = std::make_shared<LysSharedState>();
    state->configs = configs;
    state->sdk = sdk;
    std::array<std::unique_ptr<ICanDevice>, 2> result;
    for (std::size_t slot = 0; slot < 2; ++slot)
        result[slot] = std::make_unique<LysCanDevice>(std::move(configs[slot]), sdk, state, slot);
    return result;
}
LysCanDevice::LysCanDevice(LysConfig c, LysSdk sdk) : config_(std::move(c)), sdk_(sdk) {}
LysCanDevice::~LysCanDevice() {
    Close();
}
CanCapabilities LysCanDevice::Capabilities() const {
    CanCapabilities c;
    c.supports_fd = config_.mode == LysMode::Fd;
    return c;
}
Status LysCanDevice::Open() noexcept {
    if (!shared_ && config_.capability_source != LysCapabilitySource::SdkBoardInfo)
        return Status(ErrorCode::EInvalidConfig);
    if (shared_)
        return OpenShared();
    if (opened_)
        return Status(ErrorCode::EDeviceBusy);
    if (!ValidConfig(config_) || !ValidSerial(config_.serial))
        return Status(ErrorCode::EInvalidConfig);
    if (!Complete(sdk_))
        return Status(ErrorCode::EDeviceOffline);
    // Startup/lifecycle operations may allocate; no path here is RT reachable.
    std::unique_lock<std::mutex> lifecycle(lifecycle_mutex);
    OwnedFd directory(config_.ownership_directory.empty()
                          ? -1
                          : OpenOwnershipDirectory(config_.ownership_directory));
    if ((!config_.ownership_directory.empty() && directory.Get() < 0) ||
        (sdk_.requires_ownership && directory.Get() < 0))
        return Status(ErrorCode::EInvalidConfig);
    if (sdk_.configure_ownership &&
        Checked(Call(config_, [&] {
            return sdk_.configure_ownership(directory.Get()) ? LCAN_STATUS_OK : LCAN_STATUS_ERR;
        })) != ErrorCode::Ok)
        return Status(ErrorCode::EInvalidConfig);
    const int serial_fd = AcquireLease(config_, directory.Get(), SerialLeaseName(config_));
    if (serial_fd == -1 || serial_fd == -2)
        return Status(LeaseError(serial_fd));
    OwnedFd serial_lease(serial_fd >= 0 ? serial_fd : -1), index_lease;
    unsigned orphaned_index = 64;
    auto modules = Scan(config_, sdk_, true, directory.Get(), &index_lease, &orphaned_index);
    if (!modules) {
        // A discovery Close failure leaves unknown SDK ownership. Preserve both
        // the index and requested identity leases until this helper dies.
        if (orphaned_index < 64)
            orphan_serial_leases[orphaned_index] = serial_lease.Release();
        return Status(modules.code());
    }
    unsigned matches = 0;
    for (const auto& module : modules.value())
        if (module.serial == config_.serial) {
            index_ = module.index;
            ++matches;
        }
    if (matches != 1)
        return Status(matches ? ErrorCode::EConfigConflict : ErrorCode::ENotFound);
    if (claims[index_].owner)
        return Status(ErrorCode::EDeviceBusy);
    if (!SameDirectory(config_.ownership_directory, directory.Get()) ||
        !SameLease(directory.Get(), serial_lease.Get(), SerialLeaseName(config_)) ||
        (!sdk_.configure_ownership &&
         !SameLease(directory.Get(), index_lease.Get(), IndexLeaseName(config_, index_))))
        return Status(ErrorCode::EInvalidConfig);
    auto ret = Call(config_, [&] { return sdk_.open(config_.device_type, index_); });
    if (sdk_.configure_ownership && ret.value == detail::kLysPhysicalPortBusy)
        return Status(ErrorCode::EDeviceBusy);
    if (Checked(ret) != ErrorCode::Ok)
        return Status(Checked(ret));
    opened_ = true;
    ownership_dir_fd_ = directory.Release();
    serial_lease_fd_ = serial_lease.Release();
    index_lease_fd_ = index_lease.Release();
    claims[index_] = {this, config_.serial};
    std::string serial;
    ErrorCode code = ErrorCode::Ok;
    if (sdk_.identity) {
        ret = Call(config_, [&] {
            return ReadIdentity(sdk_, config_.device_type, index_, serial, identity_source_)
                       ? LCAN_STATUS_OK
                       : LCAN_STATUS_ERR;
        });
        code = Checked(ret);
    } else {
        LCAN_BOARD_INFO info{};
        ret = Call(config_, [&] { return sdk_.board_info(config_.device_type, index_, &info); });
        code = Checked(ret);
        if (code == ErrorCode::Ok)
            serial = Serial(info);
    }
    if (code == ErrorCode::Ok && serial != config_.serial)
        code = ErrorCode::EConfigConflict;
    if (code == ErrorCode::Ok && config_.device_type == 41) {
        LCAN_BOARD_INFO info{};
        if (!sdk_.board_info)
            code = ErrorCode::EDeviceError;
        else {
            ret =
                Call(config_, [&] { return sdk_.board_info(config_.device_type, index_, &info); });
            code = Checked(ret);
            if (code == ErrorCode::Ok && info.can_Num <= config_.channel)
                code = ErrorCode::EConfigConflict;
        }
    }
    if (code == ErrorCode::Ok)
        claims[index_].source = identity_source_;
    if (code == ErrorCode::Ok &&
        (!SameDirectory(config_.ownership_directory, ownership_dir_fd_) ||
         !SameLease(ownership_dir_fd_, serial_lease_fd_, SerialLeaseName(config_)) ||
         (!sdk_.configure_ownership &&
          !SameLease(ownership_dir_fd_, index_lease_fd_, IndexLeaseName(config_, index_)))))
        code = ErrorCode::EInvalidConfig;
    if (code == ErrorCode::Ok) {
        LCAN_INITFD_CONFIG init{};
        init.abitBaudHz = config_.nominal_bitrate;
        init.dbitBaudHz = config_.data_bitrate;
        init.abit_timing = config_.nominal_timing;
        init.dbit_timing = config_.data_timing;
        init.mode = 0;
        init.fdEn = config_.mode == LysMode::Fd;
        init.isoEn = 1;
        ret = Call(config_,
                   [&] { return sdk_.init(config_.device_type, index_, config_.channel, &init); });
        code = Checked(ret);
        initialized_ = code == ErrorCode::Ok;
    }
    if (code == ErrorCode::Ok) {
        ret =
            Call(config_, [&] { return sdk_.start(config_.device_type, index_, config_.channel); });
        code = Checked(ret);
        started_ = code == ErrorCode::Ok;
    }
    last_error_ = code;
    lifecycle.unlock();
    if (code != ErrorCode::Ok) {
        Close();
        return Status(code);
    }
    last_ok_us_ = MonotonicUs();
    tx_outcome_ = LysTxOutcome::NotSent;
    return Status::Ok();
}
Status LysCanDevice::Close() noexcept {
    if (shared_)
        return CloseShared();
    if (!opened_)
        return Status::Ok();
    std::lock_guard<std::mutex> lifecycle(lifecycle_mutex);
    ErrorCode code = ErrorCode::Ok;
    if (started_) {
        code = Checked(
            Call(config_, [&] { return sdk_.stop(config_.device_type, index_, config_.channel); }));
        started_ = false;
    }
    const auto closed =
        Checked(Call(config_, [&] { return sdk_.close(config_.device_type, index_); }));
    if (closed == ErrorCode::Ok) {
        opened_ = initialized_ = false;
        claims[index_] = {};
        if (index_lease_fd_ >= 0)
            ::close(index_lease_fd_);
        if (serial_lease_fd_ >= 0)
            ::close(serial_lease_fd_);
        if (ownership_dir_fd_ >= 0)
            ::close(ownership_dir_fd_);
        index_lease_fd_ = serial_lease_fd_ = ownership_dir_fd_ = -1;
    } else {
        code = closed;
        initialized_ = false;
    }
    last_error_ = code;
    return Status(code);
}
DeviceStatus LysCanDevice::StatusOf() const {
    DeviceStatus result;
    result.state = last_error_ != ErrorCode::Ok
                       ? DeviceStatusEnum::Error
                       : (IsOpen() ? DeviceStatusEnum::Open : DeviceStatusEnum::Closed);
    result.last_ok_us = last_ok_us_;
    result.error_count = stats_.rx_errors + stats_.tx_errors;
    return result;
}
void LysCanDevice::Trace(LysTraceRecord record) noexcept {
    if (!config_.trace_callback)
        return;
    record.monotonic_us = MonotonicUs();
    std::copy_n(config_.serial.begin(), std::min<std::size_t>(63, config_.serial.size()),
                record.serial.begin());
    record.device_index = index_;
    try {
        config_.trace_callback(config_.trace_context, record);
    } catch (...) {
        ++trace_failures_;
    }  // Observation failures must never retransmit a frame.
}
Status LysCanDevice::Send(const CanFrame& f) noexcept {
    // An ambiguous TX quarantines this handle until explicit close/reopen. A
    // periodic control loop cannot turn a transport failure into silent retries.
    if (tx_outcome_ == LysTxOutcome::Unknown)
        return Status(ErrorCode::EDeviceError);
    tx_outcome_ = LysTxOutcome::NotSent;
    if (!IsOpen())
        return Status(ErrorCode::EDeviceOffline);
    if (!f.IsDlcValid() || f.id > (f.extended ? LCAN_EFF_MASK : LCAN_SFF_MASK) ||
        f.fd != (config_.mode == LysMode::Fd) || (!f.fd && f.bitrate_switch) ||
        (f.fd && (f.remote || !ValidFdLength(f.dlc))))
        return Status(ErrorCode::EInvalidRequest);
    CallResult ret;
    if (f.fd) {
        LCAN_CANFD_OBJ raw{};
        raw.id = f.id;
        raw.externFlag = f.extended;
        raw.dataLen = f.dlc;
        raw.flag = f.bitrate_switch ? LCAN_CANFD_BRS : 0;
        raw.sendType = SEND_MODE_SINGLE;
        std::copy_n(f.data.begin(), f.dlc, raw.data);
        auto trace = RawTrace(raw);
        trace.direction = LysTraceDirection::Tx;
        trace.phase = LysTracePhase::Attempt;
        Trace(trace);  // No SDK mutex is held, even if observer does IO or throws.
        ret = Call(config_, [&] {
            return sdk_.transmit_fd(config_.device_type, index_, config_.channel, &raw, 1);
        });
        trace.phase = LysTracePhase::Returned;
        trace.sdk_invoked = ret.invoked;
        trace.sdk_result = ret.value;
        trace.overrun = ret.overrun;
        Trace(trace);
    } else {
        LCAN_CAN_OBJ raw{};
        raw.id = f.id;
        raw.externFlag = f.extended;
        raw.remoteFlag = f.remote;
        raw.dataLen = f.dlc;
        raw.sendType = SEND_MODE_SINGLE;
        if (!f.remote)
            std::copy_n(f.data.begin(), f.dlc, raw.data);
        auto trace = RawTrace(raw);
        trace.direction = LysTraceDirection::Tx;
        trace.phase = LysTracePhase::Attempt;
        Trace(trace);  // No SDK mutex is held, even if observer does IO or throws.
        ret = Call(config_, [&] {
            return sdk_.transmit(config_.device_type, index_, config_.channel, &raw, 1);
        });
        trace.phase = LysTracePhase::Returned;
        trace.sdk_invoked = ret.invoked;
        trace.sdk_result = ret.value;
        trace.overrun = ret.overrun;
        Trace(trace);
    }
    if (!ret.invoked)
        return Status(ErrorCode::EDeviceBusy);  // no SDK call, provably not sent
    if (ret.value != 1 || ret.overrun) {
        tx_outcome_ = LysTxOutcome::Unknown;
        ++stats_.tx_errors;
        stats_.last_error_us = MonotonicUs();
        last_error_ = ret.overrun ? ErrorCode::ECommandTimeout : ErrorCode::EDeviceError;
        return Status(last_error_);
    }
    tx_outcome_ = LysTxOutcome::AcceptedBySdk;
    ++stats_.tx_frames;
    last_ok_us_ = MonotonicUs();
    return Status::Ok();
}
Result<CanFrame> LysCanDevice::Receive(int timeout_ms) {
    if (!IsOpen())
        return Result<CanFrame>::Err(ErrorCode::EDeviceOffline);
    if (timeout_ms < 0)
        return Result<CanFrame>::Err(ErrorCode::EInvalidRequest);
    const auto deadline = MonotonicUs() + static_cast<std::uint64_t>(timeout_ms) * 1000;
    unsigned discarded = 0;
    for (;;) {
        CanFrame f{};
        CallResult ret;
        bool valid = true;
        if (config_.mode == LysMode::Fd) {
            LCAN_CANFD_OBJ raw{};
            ret = Call(config_, [&] {
                return sdk_.receive_fd(config_.device_type, index_, config_.channel, &raw, 1, 0);
            });
            if (ret.invoked && ret.value == 1) {
                auto trace = RawTrace(raw);
                trace.direction = LysTraceDirection::Rx;
                trace.sdk_invoked = true;
                trace.sdk_result = ret.value;
                trace.overrun = ret.overrun;
                Trace(trace);  // Preserve ESI and filtered frames before conversion.
            }
            f.id = raw.id;
            f.extended = raw.externFlag;
            f.remote = raw.remoteFlag;
            f.fd = true;
            f.bitrate_switch = (raw.flag & LCAN_CANFD_BRS) != 0;
            f.dlc = raw.dataLen;
            valid = raw.externFlag <= 1 && raw.remoteFlag == 0 &&
                    (raw.flag & ~LCAN_CANFD_BRS) == 0 && ValidFdLength(raw.dataLen);
            if (valid && f.IsDlcValid())
                std::copy_n(raw.data, f.dlc, f.data.begin());
        } else {
            LCAN_CAN_OBJ raw{};
            ret = Call(config_, [&] {
                return sdk_.receive(config_.device_type, index_, config_.channel, &raw, 1, 0);
            });
            if (ret.invoked && ret.value == 1) {
                auto trace = RawTrace(raw);
                trace.direction = LysTraceDirection::Rx;
                trace.sdk_invoked = true;
                trace.sdk_result = ret.value;
                trace.overrun = ret.overrun;
                Trace(trace);  // Preserve ESI and filtered frames before conversion.
            }
            f.id = raw.id;
            f.extended = raw.externFlag;
            f.remote = raw.remoteFlag;
            f.dlc = raw.dataLen;
            valid = raw.externFlag <= 1 && raw.remoteFlag <= 1;
            if (valid && f.IsDlcValid())
                std::copy_n(raw.data, f.dlc, f.data.begin());
        }
        if (!ret.invoked)
            return Result<CanFrame>::Err(ErrorCode::EDeviceBusy);
        if (ret.value > 1 || ret.overrun) {
            ++stats_.rx_errors;
            stats_.last_error_us = MonotonicUs();
            last_error_ = ret.overrun ? ErrorCode::ECommandTimeout : ErrorCode::EDeviceError;
            return Result<CanFrame>::Err(last_error_);
        }
        if (ret.value == 1) {
            valid = valid && f.IsDlcValid() && f.id <= (f.extended ? LCAN_EFF_MASK : LCAN_SFF_MASK);
            if (!valid) {
                ++stats_.rx_errors;
                stats_.last_error_us = MonotonicUs();
            }
            const auto key = f.id | (f.extended ? 0x80000000u : 0u) | (f.remote ? 0x40000000u : 0u);
            const bool match =
                filters_.empty() ||
                std::any_of(filters_.begin(), filters_.end(), [&](const CanFilter& filter) {
                    return (key & filter.mask) == (filter.id & filter.mask);
                });
            if (valid && match) {
                ++stats_.rx_frames;
                last_ok_us_ = MonotonicUs();
                return Result<CanFrame>::Ok(f);
            }
            // Prevent a flood of ESI/nonmatching frames monopolizing this owner.
            if (++discarded >= 64)
                return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
            continue;
        }
        if (timeout_ms == 0 || MonotonicUs() >= deadline)
            return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
        // Wait outside the SDK lock, always ask SDK itself for nonblocking RX.
        std::this_thread::sleep_until(std::chrono::steady_clock::now() +
                                      std::chrono::milliseconds(1));
    }
}
Status LysCanDevice::SetFilters(const std::vector<CanFilter>& filters) {
    filters_ = filters;
    return Status::Ok();  // Software filters avoid SDK-global filter mutation.
}
Status LysCanDevice::RecoverFromBusOff() {
    return Status(ErrorCode::ECommandRejected);
}
std::unique_ptr<ICanDevice> MakeLysCanDevice(LysConfig c, LysSdk sdk) {
    return std::make_unique<LysCanDevice>(std::move(c), sdk);
}
}  // namespace km3
