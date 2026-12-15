#pragma once
// Internal bridge. Caller holds the process-global LYS SDK mutex for Open,
// Close and Read. Preparation makes no libusb/LCAN calls; it resolves public ABI.
#include "km3/hal/lys_can_device.hpp"

namespace km3::detail {
// Bridge results are distinct from vendor API status and absent-device status.
inline constexpr UINT kLysPhysicalPortBusy = 0xffff0001u;
inline constexpr UINT kLysUsbIdentityError = 0xffff0002u;
bool PrepareLysUsbIdentity() noexcept;
bool ConfigureLysUsbOwnership(int validated_directory_fd) noexcept;
bool ConfigureLysFixedFd2(const char* physical_port) noexcept;
UINT PrepareLysSelection(UINT type, const char* serial, UINT* candidate_count) noexcept;
UINT OpenLysWithUsbIdentity(UINT type, UINT index) noexcept;
UINT CloseLysWithUsbIdentity(UINT type, UINT index) noexcept;
bool ReadLysUsbIdentity(UINT type, UINT index, char* serial, std::size_t capacity,
                        LysIdentitySource* source) noexcept;
bool ReadLysUsbIdentityDiagnostic(UINT type, UINT index, LysUsbIdentityDiagnostic* out) noexcept;
}  // namespace km3::detail
