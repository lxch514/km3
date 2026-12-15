#pragma once
#include "km3/result.hpp"
#include <string>
#include <cstdint>
namespace km3::lift::detail {
// Called only on management/standalone helper startup; never endpoint/cache.
Result<std::string> ResolveProductionHelper();
bool ValidateTrustedPath(const std::string&, bool directory, unsigned trusted_uid = 0);
// Dependency selection used by pre-spawn validation. Separate from ancestor
// ownership checks so policy fixtures can reach the loader-search decision.
std::string ResolveHelperDependency(const std::string& name, const std::string& release);
// Same production source decision with explicitly supplied cache/help data.
// Internal C++ policy fixture seam; never selected from JSON/environment.
std::string ResolveHelperDependency(const std::string&, const std::string&,
                                    const std::string& cache, const std::string& loader_help);
Result<std::string> ReadTrustedLoaderHelp(const std::string& interpreter);
bool TrustedEmptyPreload(std::uint64_t size, unsigned uid, unsigned mode);
bool CheckElfPolicy(const std::string& path);
bool ValidateHelperElf(const std::string& path, const std::string& release);
bool ValidateLoadedObjects(const std::string& release);
}  // namespace km3::lift::detail
