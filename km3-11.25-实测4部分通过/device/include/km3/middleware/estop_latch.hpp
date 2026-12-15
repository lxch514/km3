#pragma once
#include "km3/result.hpp"
#include <string>
namespace km3::middleware {
// Non-RT only. Lifetime lock serializes controller and local root clear.
class EstopLatch {
public:
    explicit EstopLatch(std::string path);
    ~EstopLatch();
    Status Open(void (*stop_before_latch_persist)(void*) = nullptr, void* context = nullptr);
    // Missing/invalid/unclean state: callback stops before latch persistence.
    // Cleared -> durable RUNNING before ordinary admission. Callback is non-RT only.
    bool Latched() const { return latched_; }
    bool Healthy() const { return healthy_; }
    const std::string& ReasonsJson() const { return reasons_; }
    Status Latch(const char* reason);
    // Single boundary owner only: audit intent is durable before RUNNING, and RT/Host
    // remain gated until their matching commit. Crash/abort relatches conservatively.
    Status PersistSignedClear(const std::string& key_id, const std::string& command_id);
    void ConfirmSignedClear();
    Status LockClearOperation();  // root-only serialization across systemd stop/clear/start
    Status ClearForRoot();  // Caller must stop systemd controller first; lock proves no live owner.
private:
    Status Directory();
    Status Write(const std::string& state);
    std::string path_, name_, reasons_ = "[]";
    int directory_ = -1, lock_ = -1, operation_lock_ = -1;
    bool owns_lock_ = false;
    unsigned owner_ = 0;
    bool latched_ = true, healthy_ = false, signed_clear_pending_ = false;
};
}  // namespace km3::middleware
