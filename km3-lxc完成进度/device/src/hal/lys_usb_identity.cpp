#include "lys_usb_identity.hpp"

#if defined(KM3_WITH_LYS_SDK) && (defined(__aarch64__) || defined(KM3_LYS_USB_IDENTITY_TEST))
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <limits>
#include <link.h>
#include <mutex>
#include <sys/file.h>
#include <sys/stat.h>
#include <type_traits>
#include <unistd.h>

// Minimal public Linux libusb ABI; no libusb/SDK private object layout. Verified
// against libusb v1.0.26 libusb.h. The runtime is the existing system shared DSO.
extern "C" {
struct libusb_device;
struct libusb_context;
struct libusb_device_handle;
struct libusb_device_descriptor {
    std::uint8_t bLength, bDescriptorType;
    std::uint16_t bcdUSB;
    std::uint8_t bDeviceClass, bDeviceSubClass, bDeviceProtocol, bMaxPacketSize0;
    std::uint16_t idVendor, idProduct, bcdDevice;
    std::uint8_t iManufacturer, iProduct, iSerialNumber, bNumConfigurations;
};
}
static_assert(sizeof(libusb_device_descriptor) == 18);
namespace {
using OpenFn = int (*)(libusb_device*, libusb_device_handle**);
using DescriptorFn = int (*)(libusb_device*, libusb_device_descriptor*);
using DeviceFn = libusb_device* (*)(libusb_device_handle*);
using CloseFn = void (*)(libusb_device_handle*);
using BusFn = std::uint8_t (*)(libusb_device*);
using PortsFn = int (*)(libusb_device*, std::uint8_t*, int);
using ControlFn = int (*)(libusb_device_handle*, std::uint8_t, std::uint8_t, std::uint16_t,
                          std::uint16_t, unsigned char*, std::uint16_t, unsigned);
OpenFn real_open = nullptr;
DescriptorFn real_descriptor = nullptr;
DeviceFn real_device = nullptr;
ControlFn real_control = nullptr;
CloseFn real_close = nullptr;
BusFn real_bus = nullptr;
PortsFn real_ports = nullptr;
void* sdk_base = nullptr;
std::once_flag forwarding_prepared;
// Called independently of full SDK preflight. Every hook access to real_open
// and sdk_base follows this once barrier; neither value is subsequently written.
void PrepareForwarding() noexcept {
    void* usb = ::dlopen("libusb-1.0.so.0", RTLD_NOW | RTLD_NOLOAD | RTLD_LOCAL);
    if (!usb)
        return;
    auto fn = reinterpret_cast<OpenFn>(::dlsym(usb, "libusb_open"));
    Dl_info original{}, sdk{};
    link_map* usb_map = nullptr;
    if (!fn || ::dlinfo(usb, RTLD_DI_LINKMAP, &usb_map) != 0 || !usb_map ||
        !::dladdr(reinterpret_cast<void*>(fn), &original) ||
        original.dli_fbase != reinterpret_cast<void*>(usb_map->l_addr) ||
        !::dladdr(reinterpret_cast<void*>(&LCAN_OpenDevice), &sdk))
        return;
    real_open = fn;
    sdk_base = sdk.dli_fbase;
    // NOLOAD reference is retained for the published function pointer lifetime.
}
OpenFn Forwarding() noexcept {
    std::call_once(forwarding_prepared, PrepareForwarding);
    return real_open;
}
std::once_flag prepared;
bool ready = false;
struct Capture {
    unsigned attempts = 0, successes = 0;
    bool invalid = false, busy = false, handed_off = false, nonselected = false;
    bool allow_missing = false;
    bool skip_serial = false;
    int port_fd = -1;
    std::array<char, 128> port_name{};
    std::array<char, 64> serial{};
    km3::LysUsbIdentityDiagnostic diagnostic{};
};
thread_local Capture* capture = nullptr;
std::atomic<bool> scope_active{false};
std::atomic<unsigned> other_thread_sdk_opens{0};
struct CachedIdentity {
    bool valid = false;
    std::array<char, 64> serial{};
    int port_fd = -1;
    bool quarantined = false;
};
std::array<CachedIdentity, 64> identities;
std::array<km3::LysUsbIdentityDiagnostic, 64> identity_diagnostics;
void FailCapture(km3::LysUsbIdentityFailure failure) noexcept {
    capture->invalid = true;
    if (capture->diagnostic.failure == km3::LysUsbIdentityFailure::None)
        capture->diagnostic.failure = failure;
}
int ownership_directory = -1;
// Accessed only under the HAL process-global SDK mutex. Public enumeration
// selects a physical path; SDK devIndex is never inferred from list position.
bool selection_active = false;
bool listing_mode = false;
UINT selection_count = 0;
int selected_port_fd = -1;
std::array<char, 128> selected_port{};
std::array<char, 64> selected_serial{};
bool fixed_fd2 = false;
std::array<char, 128> fixed_fd2_port{};
struct ListingLease {
    int fd = -1;
    std::array<char, 128> name{};
};
std::array<ListingLease, 64> listing_leases;
void ReleasePendingListingLeases() noexcept {
    for (auto& lease : listing_leases) {
        if (lease.fd >= 0)
            ::close(lease.fd);
        lease = {};
    }
}
constexpr char kPhysicalMarker[] = "km3-lys-physical-port-v1\n";
bool SamePhysicalLease(int fd, const char* name) noexcept {
    struct stat held {
    }, entry{};
    return fd >= 0 && ::fstat(fd, &held) == 0 &&
           ::fstatat(ownership_directory, name, &entry, AT_SYMLINK_NOFOLLOW) == 0 &&
           S_ISREG(entry.st_mode) && entry.st_uid == ::geteuid() &&
           (entry.st_mode & 0777) == 0600 && entry.st_nlink == 1 && held.st_dev == entry.st_dev &&
           held.st_ino == entry.st_ino;
}
int PhysicalLease(const char* name) noexcept {
    if (ownership_directory < 0)
        return -1;
    bool created = true;
    int fd = ::openat(ownership_directory, name, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                      0600);
    if (fd < 0 && errno == EEXIST) {
        created = false;
        fd = ::openat(ownership_directory, name, O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    }
    struct stat info {};
    if (fd < 0)
        return -1;
    if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_uid != ::geteuid() ||
        (info.st_mode & 0777) != 0600 || info.st_nlink != 1) {
        ::close(fd);
        return -1;
    }
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        const int error = errno;
        ::close(fd);
        return error == EWOULDBLOCK || error == EAGAIN ? -2 : -1;
    }
    char marker[sizeof(kPhysicalMarker)]{};
    const bool valid_marker =
        created ? ::write(fd, kPhysicalMarker, sizeof(kPhysicalMarker) - 1) ==
                      sizeof(kPhysicalMarker) - 1
                : (::pread(fd, marker, sizeof(marker), 0) == sizeof(kPhysicalMarker) - 1 &&
                   std::memcmp(marker, kPhysicalMarker, sizeof(kPhysicalMarker) - 1) == 0);
    if (!valid_marker || !SamePhysicalLease(fd, name)) {
        ::close(fd);
        return -1;
    }
    return fd;
}
bool PhysicalName(libusb_device* device, std::array<char, 128>& name) noexcept {
    std::uint8_t ports[16]{};
    const unsigned bus = real_bus(device);
    const int count = real_ports(device, ports, sizeof(ports));
    if (bus == 0 || count < 1 || count > 16)
        return false;
    int used = std::snprintf(name.data(), name.size(), "usb-port-v1-bus-%u", bus);
    for (int i = 0; i < count; ++i) {
        if (ports[i] == 0 || used < 0 || static_cast<std::size_t>(used) >= name.size())
            return false;
        const int written = std::snprintf(name.data() + used, name.size() - static_cast<std::size_t>(used), "-%u", ports[i]);
        if (written < 1)
            return false;
        used += written;
    }
    if (used < 0 || static_cast<std::size_t>(used + 6) > name.size())
        return false;
    std::memcpy(name.data() + used, ".lock", 6);
    return true;
}
bool FromSdk(void* address) noexcept {
    Dl_info info{};
    return sdk_base && ::dladdr(address, &info) != 0 && info.dli_fbase == sdk_base;
}
bool CompleteStringDescriptor(const unsigned char* raw, int length, int minimum) noexcept {
    return length >= minimum && length <= 254 && raw[0] == length && raw[1] == 3 &&
           (length % 2) == 0;
}
bool ReadStrictAscii(libusb_device_handle* handle, std::uint8_t index, std::array<char, 64>& serial,
                     bool* missing = nullptr) noexcept {
    // Public standard GET_DESCRIPTOR/STRING (device-to-host). libusb's ASCII
    // helper substitutes '?' for non-ASCII and tolerates some malformed lengths;
    // strict UTF-16LE parsing avoids aliases/truncated accepted identities.
    // Read full standard descriptor capacity BEFORE checking the 63-byte limit.
    unsigned char languages[256]{}, raw[256]{};
    const int language_length =
        real_control(handle, 0x80, 6, 0x0300, 0, languages, sizeof(languages), 1000);
    if (!CompleteStringDescriptor(languages, language_length, 4))
        return false;
    const auto language = static_cast<std::uint16_t>(languages[2] | (languages[3] << 8));
    if (language == 0)
        return false;
    const int length = real_control(handle, 0x80, 6, static_cast<std::uint16_t>(0x0300 | index),
                                    language, raw, sizeof(raw), 1000);
    if (CompleteStringDescriptor(raw, length, 2) && length == 2 && missing) {
        *missing = true;
        return true;
    }
    if (!CompleteStringDescriptor(raw, length, 4))
        return false;
    const int count = (length - 2) / 2;
    if (count < 1 || count > 63)
        return false;
    for (int i = 0; i < count; ++i) {
        const unsigned byte = raw[2 + i * 2];
        // Spaces/controls/Unicode/'?' cannot be used as a physical identity.
        if (raw[3 + i * 2] != 0 || byte < 33 || byte > 126 || byte == '?' || byte == '"' ||
            byte == '\\')
            return false;
        serial[static_cast<std::size_t>(i)] = static_cast<char>(byte);
    }
    return true;
}
}  // namespace

// Public interposition symbol aliases a hidden implementation. A preemptible
// &libusb_open is NOT a valid reference for checking our own hook's address.
extern "C" __attribute__((visibility("hidden"))) int
km3_lys_usb_open_impl(libusb_device* device, libusb_device_handle** handle) noexcept {
    const OpenFn original_open = Forwarding();
    const bool sdk_caller = FromSdk(__builtin_return_address(0));
    if (!original_open)
        return -99;  // no recursion, resolution fallback or guessed handle
    if (!capture) {
        if (sdk_caller) {
            if (scope_active.load())
                ++other_thread_sdk_opens;
            return -99;  // SDK background/unscoped opens never touch a card
        }
        return original_open(device, handle);
    }
    ++capture->attempts;
    if (handle)
        *handle = nullptr;
    if (!sdk_caller || capture->attempts != 1 || capture->invalid ||
        other_thread_sdk_opens.load()) {
        FailCapture(!sdk_caller              ? km3::LysUsbIdentityFailure::UnexpectedCaller
                    : capture->attempts != 1 ? km3::LysUsbIdentityFailure::RepeatedOpen
                                             : km3::LysUsbIdentityFailure::ConcurrentOpen);
        return -99;
    }
    libusb_device_descriptor descriptor{};
    if (!handle || real_descriptor(device, &descriptor) != 0 || descriptor.bLength != 18 ||
        descriptor.bDescriptorType != 1 || descriptor.idVendor != 0x3068 ||
        descriptor.idProduct != 0x0009) {
        FailCapture(km3::LysUsbIdentityFailure::DeviceDescriptor);
        return -99;
    }
    if (!capture->skip_serial && !capture->allow_missing && descriptor.iSerialNumber == 0) {
        FailCapture(km3::LysUsbIdentityFailure::SerialDescriptor);
        return -99;
    }
    if (!PhysicalName(device, capture->port_name)) {
        FailCapture(km3::LysUsbIdentityFailure::PhysicalPath);
        return -99;
    }
    if (capture->skip_serial && capture->port_name != fixed_fd2_port) {
        FailCapture(km3::LysUsbIdentityFailure::PhysicalPath);
        return -99;  // Explicit bench location is checked before genuine open.
    }
    if (selection_active && capture->port_name != selected_port) {
        capture->nonselected = true;
        return -99;  // Reject before genuine USB open/reset, no ordinal guess.
    }
    if (listing_mode) {
        for (auto& lease : listing_leases)
            if (lease.fd >= 0 && lease.name == capture->port_name) {
                capture->port_fd = lease.fd;
                lease.fd = -1;
                break;
            }
        if (!SamePhysicalLease(capture->port_fd, capture->port_name.data())) {
            FailCapture(km3::LysUsbIdentityFailure::PhysicalLease);
            return -99;
        }
    } else if (selection_active && selected_port_fd >= 0) {
        if (!SamePhysicalLease(selected_port_fd, selected_port.data())) {
            FailCapture(km3::LysUsbIdentityFailure::PhysicalLease);
            return -99;
        }
        capture->port_fd = selected_port_fd;
        selected_port_fd = -1;
    } else
        capture->port_fd = PhysicalLease(capture->port_name.data());
    if (capture->port_fd < 0) {
        capture->busy = capture->port_fd == -2;
        capture->invalid = !capture->busy;
        capture->diagnostic.failure = km3::LysUsbIdentityFailure::PhysicalLease;
        return capture->busy ? -6 : -99;
    }
    const int result = original_open(device, handle);
    capture->diagnostic.usb_open_invoked = true;
    capture->diagnostic.usb_open_status = result;
    if (result != 0 || !handle || !*handle) {
        FailCapture(km3::LysUsbIdentityFailure::UsbOpen);
        ::close(capture->port_fd);
        capture->port_fd = -1;
        return result != 0 ? result : -99;
    }
    ++capture->successes;
    bool missing = descriptor.iSerialNumber == 0;
    const bool serial_ok = capture->skip_serial ? true
                           : missing
                               ? capture->allow_missing
                               : ReadStrictAscii(*handle, descriptor.iSerialNumber, capture->serial,
                                                 capture->allow_missing ? &missing : nullptr);
    const bool same_device = real_device(*handle) == device;
    const bool same_serial =
        !selection_active || !selected_serial[0] || capture->serial == selected_serial;
    const bool same_lease = SamePhysicalLease(capture->port_fd, capture->port_name.data());
    if (!same_device || !serial_ok || (missing && !capture->allow_missing) || !same_serial ||
        !same_lease) {
        FailCapture(!same_device ? km3::LysUsbIdentityFailure::HandleDevice
                    : !serial_ok || (missing && !capture->allow_missing)
                        ? km3::LysUsbIdentityFailure::SerialDescriptor
                    : !same_serial ? km3::LysUsbIdentityFailure::SerialMismatch
                                   : km3::LysUsbIdentityFailure::LeaseChanged);
        // SDK has not seen success and has not reset/claimed this handle. Close
        // only this newly opened metadata handle, null the output, and fail.
        real_close(*handle);
        *handle = nullptr;
        ::close(capture->port_fd);
        capture->port_fd = -1;
        return -99;
    }
    capture->handed_off = true;
    return result;
}
extern "C" int libusb_open(libusb_device*, libusb_device_handle**) noexcept
    __attribute__((alias("km3_lys_usb_open_impl"), visibility("default")));

namespace km3::detail {
namespace {
// Only public ELF64 program/dynamic/relocation records are read. The SDK object
// layout is never inspected and the GOT is never written by this code. NOLOAD
// references keep mappings alive; RTLD_NOW must resolve lazy imports first.
struct ElfImage {
    std::uintptr_t bias = 0;
    const ElfW(Phdr) * headers = nullptr;
    std::size_t count = 0;
    bool Readable(std::uintptr_t address, std::size_t length) const noexcept {
        if (!length || address > std::numeric_limits<std::uintptr_t>::max() - length)
            return false;
        for (std::size_t i = 0; i < count; ++i) {
            const auto& h = headers[i];
            if (h.p_type != PT_LOAD || !(h.p_flags & PF_R) ||
                h.p_vaddr > std::numeric_limits<std::uintptr_t>::max() - bias)
                continue;
            const auto begin = bias + h.p_vaddr;
            if (h.p_memsz > std::numeric_limits<std::uintptr_t>::max() - begin)
                continue;
            if (address >= begin && address + length <= begin + h.p_memsz)
                return true;
        }
        return false;
    }
    std::uintptr_t Pointer(ElfW(Addr) value, std::size_t length) const noexcept {
        const bool absolute = Readable(value, length);
        const bool can_add = value <= std::numeric_limits<std::uintptr_t>::max() - bias;
        const auto relative = can_add ? bias + value : 0;
        const bool relocated = can_add && Readable(relative, length);
        if (absolute && relocated && value != relative)
            return 0;  // ambiguous, no guesses
        return absolute ? value : relocated ? relative : 0;
    }
};
int FindImage(dl_phdr_info* info, std::size_t, void* context) noexcept {
    auto& image = *static_cast<ElfImage*>(context);
    if (info->dlpi_addr != image.bias)
        return 0;
    image.headers = info->dlpi_phdr;
    image.count = info->dlpi_phnum;
    return 1;
}
struct DynamicTags {
    ElfW(Addr) symbols = 0, strings = 0, relocations = 0;
    std::size_t string_bytes = 0, relocation_bytes = 0, symbol_bytes = 0;
    ElfW(Sxword) relocation_kind = 0;
};
bool CollectDynamicTags(const ElfW(Dyn) * dynamic, std::size_t dynamic_count,
                        DynamicTags& tags) noexcept {
    auto& [symbols, strings, relocations, string_bytes, relocation_bytes, symbol_bytes,
           relocation_kind] = tags;
    bool terminated = false;
    bool seen[7] = {};
    auto collect = [&](std::size_t index, auto& field, ElfW(Xword) value) noexcept {
        if (seen[index] || value == 0)
            return false;
        seen[index] = true;
        field = static_cast<std::remove_reference_t<decltype(field)>>(value);
        return true;
    };
    for (std::size_t i = 0; i < dynamic_count; ++i) {
        const auto& entry = dynamic[i];
        if (entry.d_tag == DT_NULL) {
            terminated = true;
            break;
        }
        switch (entry.d_tag) {
        case DT_SYMTAB:
            if (!collect(0, symbols, entry.d_un.d_ptr))
                return false;
            break;
        case DT_STRTAB:
            if (!collect(1, strings, entry.d_un.d_ptr))
                return false;
            break;
        case DT_STRSZ:
            if (!collect(2, string_bytes, entry.d_un.d_val))
                return false;
            break;
        case DT_JMPREL:
            if (!collect(3, relocations, entry.d_un.d_ptr))
                return false;
            break;
        case DT_PLTRELSZ:
            if (!collect(4, relocation_bytes, entry.d_un.d_val))
                return false;
            break;
        case DT_PLTREL:
            if (!collect(5, relocation_kind, entry.d_un.d_val))
                return false;
            break;
        case DT_SYMENT:
            if (!collect(6, symbol_bytes, entry.d_un.d_val))
                return false;
            break;
        default:
            break;
        }
    }
    if (!terminated || !symbols || !strings || !relocations || !string_bytes ||
        symbol_bytes != sizeof(ElfW(Sym)) || relocation_kind != DT_RELA || !relocation_bytes ||
        relocation_bytes % sizeof(ElfW(Rela)) != 0)
        return false;
    return true;
}
#ifdef KM3_LYS_USB_IDENTITY_TEST
extern "C" bool TestCollectDynamicTags(const ElfW(Dyn) * entries, std::size_t count) noexcept {
    DynamicTags tags;
    return CollectDynamicTags(entries, count, tags);
}
#endif
bool SdkOpenSlotIsHook(void* sdk) noexcept {
    static_assert(sizeof(void*) == 8, "supported SDK uses ELF64");
    link_map* map = nullptr;
    if (::dlinfo(sdk, RTLD_DI_LINKMAP, &map) != 0 || !map)
        return false;
    ElfImage image;
    image.bias = map->l_addr;
    ::dl_iterate_phdr(FindImage, &image);
    if (!image.headers || !image.count)
        return false;
    const ElfW(Dyn)* dynamic = nullptr;
    std::size_t dynamic_count = 0;
    for (std::size_t i = 0; i < image.count; ++i) {
        const auto& h = image.headers[i];
        if (h.p_type != PT_DYNAMIC)
            continue;
        if (dynamic || h.p_memsz % sizeof(ElfW(Dyn)) != 0 ||
            h.p_vaddr > std::numeric_limits<std::uintptr_t>::max() - image.bias)
            return false;
        const auto address = image.bias + h.p_vaddr;
        if (!image.Readable(address, h.p_memsz) || reinterpret_cast<void*>(address) != map->l_ld)
            return false;
        dynamic = reinterpret_cast<const ElfW(Dyn)*>(address);
        dynamic_count = h.p_memsz / sizeof(ElfW(Dyn));
    }
    if (!dynamic)
        return false;
    DynamicTags tags;
    if (!CollectDynamicTags(dynamic, dynamic_count, tags))
        return false;
    const auto& [symbols, strings, relocations, string_bytes, relocation_bytes, symbol_bytes,
                 relocation_kind] = tags;
    (void)symbol_bytes;
    (void)relocation_kind;
    const auto sym = image.Pointer(symbols, sizeof(ElfW(Sym)));
    const auto str = image.Pointer(strings, string_bytes);
    const auto rel = image.Pointer(relocations, relocation_bytes);
    // Both supported compiler fixtures and the frozen vendor SDK place dynsym
    // before dynstr. This bound prevents a relocation index escaping dynsym.
    if (!sym || !str || !rel || str <= sym)
        return false;
    unsigned matches = 0;
    for (std::size_t i = 0; i < relocation_bytes / sizeof(ElfW(Rela)); ++i) {
        ElfW(Rela) entry{};
        std::memcpy(&entry, reinterpret_cast<const void*>(rel + i * sizeof(entry)), sizeof(entry));
        const auto index = ELF64_R_SYM(entry.r_info);
        if (index >= (str - sym) / sizeof(ElfW(Sym)))
            return false;
        const auto address = sym + index * sizeof(ElfW(Sym));
        if (!image.Readable(address, sizeof(ElfW(Sym))))
            return false;
        ElfW(Sym) symbol{};
        std::memcpy(&symbol, reinterpret_cast<const void*>(address), sizeof(symbol));
        if (symbol.st_name >= string_bytes)
            return false;
        const char* name = reinterpret_cast<const char*>(str + symbol.st_name);
        if (!std::memchr(name, 0, string_bytes - symbol.st_name))
            return false;
        if (std::strcmp(name, "libusb_open") != 0)
            continue;
#if defined(__aarch64__)
        constexpr auto jump_slot = R_AARCH64_JUMP_SLOT;
#else
        constexpr auto jump_slot = R_X86_64_JUMP_SLOT;
#endif
        if (ELF64_R_TYPE(entry.r_info) != jump_slot || symbol.st_shndx != SHN_UNDEF ||
            ELF64_ST_BIND(symbol.st_info) != STB_GLOBAL ||
            ELF64_ST_VISIBILITY(symbol.st_other) != STV_DEFAULT ||
            entry.r_offset > std::numeric_limits<std::uintptr_t>::max() - image.bias)
            return false;
        const auto slot = image.bias + entry.r_offset;
        if (slot % alignof(void*) || !image.Readable(slot, sizeof(void*)))
            return false;
        void* target = nullptr;
        std::memcpy(&target, reinterpret_cast<const void*>(slot), sizeof(target));
        if (target != reinterpret_cast<void*>(&km3_lys_usb_open_impl))
            return false;
        ++matches;
    }
    return matches == 1;
}
void Prepare() noexcept {
    // Fixed supported graph: fresh helper -> our C ABI DSO -> original SDK plus
    // system libusb. Reject earlier global bindings; never use RTLD_DEEPBIND as
    // an automatic workaround. Keep NOLOAD references alive for pointer lifetime.
    if (!Forwarding())
        return;
    void* usb = ::dlopen("libusb-1.0.so.0", RTLD_NOW | RTLD_NOLOAD | RTLD_LOCAL);
    Dl_info sdk_info{}, usb_info{}, open_info{}, descriptor_info{}, device_info{}, control_info{};
    if (!usb || !::dladdr(reinterpret_cast<void*>(&LCAN_OpenDevice), &sdk_info))
        return;
    void* sdk = ::dlopen(sdk_info.dli_fname, RTLD_NOW | RTLD_NOLOAD | RTLD_LOCAL);
    if (!sdk || ::dlsym(sdk, "LCAN_OpenDevice") != reinterpret_cast<void*>(&LCAN_OpenDevice))
        return;
    const auto next_open = reinterpret_cast<OpenFn>(::dlsym(RTLD_NEXT, "libusb_open"));
    real_descriptor = reinterpret_cast<DescriptorFn>(::dlsym(usb, "libusb_get_device_descriptor"));
    real_device = reinterpret_cast<DeviceFn>(::dlsym(usb, "libusb_get_device"));
    real_control = reinterpret_cast<ControlFn>(::dlsym(usb, "libusb_control_transfer"));
    real_close = reinterpret_cast<CloseFn>(::dlsym(usb, "libusb_close"));
    real_bus = reinterpret_cast<BusFn>(::dlsym(usb, "libusb_get_bus_number"));
    real_ports = reinterpret_cast<PortsFn>(::dlsym(usb, "libusb_get_port_numbers"));
    void* explicit_open = ::dlsym(usb, "libusb_open");
    Dl_info close_info{}, bus_info{}, ports_info{};
    ready =
        real_open && next_open == real_open && SdkOpenSlotIsHook(sdk) && real_descriptor &&
        real_device && real_control && real_close && real_bus && real_ports &&
        ::dlsym(RTLD_DEFAULT, "libusb_open") == reinterpret_cast<void*>(&km3_lys_usb_open_impl) &&
        explicit_open == reinterpret_cast<void*>(real_open) &&
        explicit_open != reinterpret_cast<void*>(&km3_lys_usb_open_impl) &&
        ::dladdr(explicit_open, &usb_info) &&
        ::dladdr(reinterpret_cast<void*>(real_open), &open_info) &&
        ::dladdr(reinterpret_cast<void*>(real_descriptor), &descriptor_info) &&
        ::dladdr(reinterpret_cast<void*>(real_device), &device_info) &&
        ::dladdr(reinterpret_cast<void*>(real_control), &control_info) &&
        ::dladdr(reinterpret_cast<void*>(real_close), &close_info) &&
        ::dladdr(reinterpret_cast<void*>(real_bus), &bus_info) &&
        ::dladdr(reinterpret_cast<void*>(real_ports), &ports_info) &&
        usb_info.dli_fbase == open_info.dli_fbase &&
        usb_info.dli_fbase == descriptor_info.dli_fbase &&
        usb_info.dli_fbase == device_info.dli_fbase &&
        usb_info.dli_fbase == control_info.dli_fbase &&
        usb_info.dli_fbase == close_info.dli_fbase && usb_info.dli_fbase == bus_info.dli_fbase &&
        usb_info.dli_fbase == ports_info.dli_fbase;
}
}  // namespace
bool PrepareLysUsbIdentity() noexcept {
    std::call_once(prepared, Prepare);
    return ready;
}
bool ConfigureLysUsbOwnership(int directory_fd) noexcept {
    fixed_fd2 = false;
    fixed_fd2_port = {};
    ReleasePendingListingLeases();
    if (selected_port_fd >= 0) {
        ::close(selected_port_fd);
        selected_port_fd = -1;
    }
    selection_active = false;
    listing_mode = false;
    selection_count = 0;
    selected_port = {};
    selected_serial = {};
    struct stat requested {
    }, current{};
    if (directory_fd < 0 || ::fstat(directory_fd, &requested) != 0 || !S_ISDIR(requested.st_mode) ||
        requested.st_uid != ::geteuid() || (requested.st_mode & 0777) != 0700)
        return false;
    if (ownership_directory >= 0 && ::fstat(ownership_directory, &current) == 0 &&
        requested.st_dev == current.st_dev && requested.st_ino == current.st_ino)
        return true;
    for (const auto& identity : identities)
        if (identity.port_fd >= 0 || identity.quarantined)
            return false;
    const int copy = ::fcntl(directory_fd, F_DUPFD_CLOEXEC, 0);
    if (copy < 0)
        return false;
    if (ownership_directory >= 0)
        ::close(ownership_directory);
    ownership_directory = copy;
    return true;
}
bool ConfigureLysFixedFd2(const char* physical_port) noexcept {
    fixed_fd2 = false;
    fixed_fd2_port = {};
    if (!physical_port)
        return true;
    // Parse the Linux bus-port[.port] spelling into the existing physical lease
    // name. No machine, board serial or deployment topology is compiled in.
    const char* p = physical_port;
    auto number = [&p](unsigned& value) {
        value = 0;
        if (*p < '1' || *p > '9')
            return false;
        while (*p >= '0' && *p <= '9') {
            value = value * 10 + unsigned(*p++ - '0');
            if (value > 255)
                return false;
        }
        return true;
    };
    unsigned bus = 0;
    if (!number(bus) || *p++ != '-')
        return false;
    int used =
        std::snprintf(fixed_fd2_port.data(), fixed_fd2_port.size(), "usb-port-v1-bus-%u", bus);
    unsigned count = 0;
    do {
        unsigned port = 0;
        if (++count > 16 || !number(port) || used < 0 ||
            static_cast<std::size_t>(used) >= fixed_fd2_port.size())
            return false;
        const int written =
            std::snprintf(fixed_fd2_port.data() + used, fixed_fd2_port.size() - static_cast<std::size_t>(used), "-%u", port);
        if (written < 1)
            return false;
        used += written;
        if (!*p)
            break;
        if (*p++ != '.')
            return false;
    } while (true);
    if (static_cast<std::size_t>(used + 6) > fixed_fd2_port.size())
        return false;
    std::memcpy(fixed_fd2_port.data() + used, ".lock", 6);
    for (const auto& identity : identities)
        if (identity.port_fd >= 0 || identity.quarantined)
            return false;
    fixed_fd2 = true;
    return true;
}
UINT PrepareLysSelection(UINT type, const char* serial, UINT* candidate_count) noexcept {
    if ((type != LCAN_USBCANFD2 && type != LCAN_USBCANFDMini) || !candidate_count ||
        !PrepareLysUsbIdentity() || ownership_directory < 0 || (serial && std::strlen(serial) > 63))
        return kLysUsbIdentityError;
    if (fixed_fd2 && (type != LCAN_USBCANFD2 || (serial && serial[0])))
        return kLysUsbIdentityError;
    ReleasePendingListingLeases();
    if (selected_port_fd >= 0) {
        ::close(selected_port_fd);
        selected_port_fd = -1;
    }
    selection_active = false;
    listing_mode = false;
    selection_count = 0;
    selected_port = {};
    selected_serial = {};
    using InitFn = int (*)(libusb_context**);
    using ExitFn = void (*)(libusb_context*);
    using ListFn = ssize_t (*)(libusb_context*, libusb_device***);
    using FreeFn = void (*)(libusb_device**, int);
    // Public ABI only. Verify all metadata entry points resolve to the same USB
    // DSO as the already verified real_open; no dependency or private API added.
    void* usb = ::dlopen("libusb-1.0.so.0", RTLD_NOW | RTLD_NOLOAD | RTLD_LOCAL);
    if (!usb)
        return kLysUsbIdentityError;
    const auto init = reinterpret_cast<InitFn>(::dlsym(usb, "libusb_init"));
    const auto exit = reinterpret_cast<ExitFn>(::dlsym(usb, "libusb_exit"));
    const auto list = reinterpret_cast<ListFn>(::dlsym(usb, "libusb_get_device_list"));
    const auto free_list = reinterpret_cast<FreeFn>(::dlsym(usb, "libusb_free_device_list"));
    Dl_info base{}, a{}, b{}, c{}, d{};
    const bool symbols_ok =
        init && exit && list && free_list && ::dladdr(reinterpret_cast<void*>(real_open), &base) &&
        ::dladdr(reinterpret_cast<void*>(init), &a) && a.dli_fbase == base.dli_fbase &&
        ::dladdr(reinterpret_cast<void*>(exit), &b) && b.dli_fbase == base.dli_fbase &&
        ::dladdr(reinterpret_cast<void*>(list), &c) && c.dli_fbase == base.dli_fbase &&
        ::dladdr(reinterpret_cast<void*>(free_list), &d) && d.dli_fbase == base.dli_fbase;
    ::dlclose(usb);
    if (!symbols_ok)
        return kLysUsbIdentityError;
    libusb_context* context = nullptr;
    if (init(&context) != 0 || !context)
        return kLysUsbIdentityError;
    libusb_device** devices = nullptr;
    const ssize_t count = list(context, &devices);
    if (count < 0 || !devices) {
        exit(context);
        return kLysUsbIdentityError;
    }
    // Maximum follows HAL scan_limit. Overflow rejects instead of truncating.
    std::array<libusb_device*, 64> candidates{};
    std::array<std::array<char, 128>, 64> names{};
    std::array<int, 64> leases;
    leases.fill(-1);
    UINT total = 0, matches = 0;
    UINT result = LCAN_STATUS_OK;
    for (ssize_t i = 0; i < count; ++i) {
        libusb_device_descriptor descriptor{};
        if (real_descriptor(devices[i], &descriptor) != 0) {
            result = kLysUsbIdentityError;
            break;
        }
        if (descriptor.idVendor != 0x3068 || descriptor.idProduct != 0x0009)
            continue;
        if (descriptor.bLength != 18 || descriptor.bDescriptorType != 1 ||
            total == candidates.size() || !PhysicalName(devices[i], names[total])) {
            result = kLysUsbIdentityError;
            break;
        }
        candidates[total] = devices[i];
        leases[total] = PhysicalLease(names[total].data());
        if (leases[total] < 0) {
            result = leases[total] == -2 ? kLysPhysicalPortBusy : kLysUsbIdentityError;
            break;
        }
        ++total;
    }
    *candidate_count = total;
    if (fixed_fd2 && result == LCAN_STATUS_OK && (total != 1 || names[0] != fixed_fd2_port))
        result = kLysUsbIdentityError;
    int selected = -1;
    // Check EVERY port lease before metadata opens. A list/open request on an
    // active physical card returns busy without invoking LCAN_OpenDevice.
    if (result == LCAN_STATUS_OK && !serial) {
        listing_mode = true;
        for (UINT i = 0; i < total; ++i) {
            listing_leases[i] = {leases[i], names[i]};
            leases[i] = -1;
        }
    }
    if (result == LCAN_STATUS_OK && total > 0 && serial) {
        if (!serial[0]) {
            if (total == 1)
                selected = 0;
            else
                result = kLysUsbIdentityError;
        } else
            for (UINT i = 0; i < total; ++i) {
                libusb_device_descriptor descriptor{};
                std::array<char, 64> found{};
                libusb_device_handle* handle = nullptr;
                if (real_descriptor(candidates[i], &descriptor) != 0 || descriptor.bLength != 18 ||
                    descriptor.bDescriptorType != 1 || descriptor.idVendor != 0x3068 ||
                    descriptor.idProduct != 0x0009) {
                    result = kLysUsbIdentityError;
                    break;
                }
                // An explicitly absent serial cannot match a nonempty requested
                // identity. Malformed/unreadable metadata remains an error.
                if (!descriptor.iSerialNumber)
                    continue;
                if (real_open(candidates[i], &handle) != 0 || !handle) {
                    result = kLysUsbIdentityError;
                    break;
                }
                bool missing = false;
                const bool valid =
                    real_device(handle) == candidates[i] &&
                    ReadStrictAscii(handle, descriptor.iSerialNumber, found, &missing);
                real_close(handle);
                if (!valid) {
                    result = kLysUsbIdentityError;
                    break;
                }
                if (missing)
                    continue;
                if (std::strcmp(serial, found.data()) == 0) {
                    ++matches;
                    selected = static_cast<int>(i);
                }
            }
        if (serial[0] && matches != 1)
            result = kLysUsbIdentityError;
        if (result == LCAN_STATUS_OK && selected >= 0) {
            selected_port = names[static_cast<std::size_t>(selected)];
            selected_port_fd = leases[static_cast<std::size_t>(selected)];
            leases[static_cast<std::size_t>(selected)] = -1;
            std::memcpy(selected_serial.data(), serial, std::strlen(serial));
            selection_count = total;
            selection_active = true;
        }
    }
    for (const int lease : leases)
        if (lease >= 0)
            ::close(lease);
    free_list(devices, 1);
    exit(context);
    return result;
}
UINT OpenLysWithUsbIdentity(UINT type, UINT index) noexcept {
    if (index < identity_diagnostics.size()) {
        identity_diagnostics[index] = {};
        identity_diagnostics[index].failure = LysUsbIdentityFailure::Precondition;
    }
    if ((type != LCAN_USBCANFDMini && type != LCAN_USBCANFD2) || index >= identities.size() ||
        !PrepareLysUsbIdentity() || ownership_directory < 0 || identities[index].port_fd >= 0 ||
        identities[index].quarantined)
        return kLysUsbIdentityError;
    identities[index] = {};
    Capture state;
    state.skip_serial = fixed_fd2;
    state.allow_missing =
        type == LCAN_USBCANFD2 &&
        (listing_mode || (selection_active && selection_count == 1 && selected_serial[0] == 0));
    other_thread_sdk_opens = 0;
    scope_active = true;
    capture = &state;
    const UINT result = LCAN_OpenDevice(type, index);
    capture = nullptr;
    scope_active = false;
    state.diagnostic.sdk_open_invoked = true;
    state.diagnostic.sdk_open_status = result;
    state.diagnostic.open_attempts = state.attempts;
    state.diagnostic.open_successes = state.successes;
    state.diagnostic.other_thread_opens = other_thread_sdk_opens.load();
    state.diagnostic.handed_off = state.handed_off;
    state.diagnostic.valid = result == LCAN_STATUS_OK && state.attempts == 1 &&
                             state.successes == 1 && !state.invalid && state.handed_off &&
                             state.diagnostic.other_thread_opens == 0;
    if (!state.diagnostic.valid && state.diagnostic.failure == LysUsbIdentityFailure::None) {
        state.diagnostic.failure = state.diagnostic.other_thread_opens
                                       ? LysUsbIdentityFailure::ConcurrentOpen
                                   : state.handed_off && result != LCAN_STATUS_OK
                                       ? LysUsbIdentityFailure::SdkOpenFailedAfterHandoff
                                       : LysUsbIdentityFailure::NoCapture;
    }
    identity_diagnostics[index] = state.diagnostic;
    if (result == LCAN_STATUS_OK) {
        identities[index] = {state.attempts == 1 && state.successes == 1 && !state.invalid &&
                                 state.handed_off && other_thread_sdk_opens.load() == 0,
                             state.serial, state.port_fd, false};
    } else if (state.handed_off) {
        // Unknown SDK cleanup must not expose the physical device to another
        // helper. Keep the lease until process death, never guess it is closed.
        identities[index] = {false, {}, state.port_fd, true};
        return kLysUsbIdentityError;
    } else if (state.nonselected && !state.invalid && state.attempts == 1 &&
               other_thread_sdk_opens.load() == 0) {
        return LCAN_STATUS_OFFLINE;
    } else if (state.busy && !state.invalid && state.attempts == 1 &&
               other_thread_sdk_opens.load() == 0) {
        return kLysPhysicalPortBusy;
    } else if (state.attempts || state.invalid || other_thread_sdk_opens.load()) {
        return kLysUsbIdentityError;
    }
    // Preserve raw successful ownership for mandatory Close even if identity is
    // invalid. ReadLysUsbIdentity then fails BEFORE CAN init/start/TX.
    return result;
}
UINT CloseLysWithUsbIdentity(UINT type, UINT index) noexcept {
    const UINT result = LCAN_CloseDevice(type, index);
    if (result == LCAN_STATUS_OK && (type == LCAN_USBCANFDMini || type == LCAN_USBCANFD2) &&
        index < identities.size()) {
        if (identities[index].port_fd >= 0)
            ::close(identities[index].port_fd);
        identities[index] = {};
    }
    return result;
}
bool ReadLysUsbIdentity(UINT type, UINT index, char* serial, std::size_t capacity,
                        LysIdentitySource* source) noexcept {
    if ((type != LCAN_USBCANFDMini && type != LCAN_USBCANFD2) || index >= identities.size() ||
        !serial || !source || capacity < 64 || !identities[index].valid)
        return false;
    std::memcpy(serial, identities[index].serial.data(), 64);
    *source = fixed_fd2                     ? LysIdentitySource::Unavailable
              : identities[index].serial[0] ? LysIdentitySource::UsbSerialDescriptor
                                            : (listing_mode ? LysIdentitySource::Unavailable
                                                            : LysIdentitySource::UniqueDevice);
    return true;
}
bool ReadLysUsbIdentityDiagnostic(UINT type, UINT index, LysUsbIdentityDiagnostic* out) noexcept {
    if ((type != LCAN_USBCANFDMini && type != LCAN_USBCANFD2) ||
        index >= identity_diagnostics.size() || !out)
        return false;
    *out = identity_diagnostics[index];
    return true;
}
}  // namespace km3::detail
#endif
