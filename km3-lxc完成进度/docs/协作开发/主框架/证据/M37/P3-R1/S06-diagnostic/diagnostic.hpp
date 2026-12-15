#pragma once
#include <array>
#include <cstdint>
namespace s06diag {
struct HealthRead { std::uint64_t first=0,last=0,reason=0; };
extern thread_local HealthRead health;
void Record(const char*,std::uint64_t,std::array<std::uint64_t,12> = {}) noexcept;
void Dump() noexcept;
}
