#pragma once
#include "km3/result.hpp"
#include <cstdint>
#include <string>
#include <vector>
namespace km3 {
struct StorageConfig;
}
namespace km3::core {
// Only regular owner-controlled files. Safety archives are NEVER deleted.
Result<std::vector<std::string>> LogArchives(const std::string& path, uint64_t quota);
Status RotateLog(const std::string& path, uint64_t max_bytes, uint32_t days, uint64_t archive_quota,
                 bool safety, bool force = false);
// Call only from a non-RT owner loop. Coordinates C stdio writers and reopens fd1/fd2.
Status RotateProcessLog(const StorageConfig&, bool force = false);
}  // namespace km3::core
