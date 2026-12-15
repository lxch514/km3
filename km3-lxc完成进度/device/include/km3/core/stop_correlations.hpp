#pragma once
#include <cstdint>
#include <map>
#include <string>
namespace km3::core {
// Response bookkeeping only: never consulted to authorize or dispatch a STOP.
// Separate request IDs prevent a valid STOP reusing an ordinary ID from consuming
// or confirming the ordinary route. TTL is receipt tracking, NOT signed expiry.
template <class Context>
class StopCorrelations {
public:
    static constexpr size_t kCapacity = 256;
    static constexpr uint64_t kTrackingUs = 2000000;
    struct Entry {
        std::string command_id;
        uint64_t until;
        Context context;
    };
    template <class Lost>
    void Insert(std::string request_id, std::string command_id, Context context, uint64_t now,
                Lost lost) {
        for (auto it = entries_.begin(); it != entries_.end();) {
            if (it->second.command_id == command_id)
                it = entries_.erase(it);  // New retry owns its fresh outcome.
            else if (it->second.until <= now) {
                lost(it->second);
                it = entries_.erase(it);
            } else
                ++it;
        }
        if (entries_.size() >= kCapacity) {
            auto oldest = entries_.begin();
            for (auto it = entries_.begin(); it != entries_.end(); ++it)
                if (it->second.until < oldest->second.until)
                    oldest = it;
            lost(oldest->second);
            entries_.erase(oldest);
        }
        entries_.emplace(std::move(request_id),
                         Entry{std::move(command_id), now + kTrackingUs, std::move(context)});
    }
    template <class Lost>
    void Expire(uint64_t now, Lost lost) {
        for (auto it = entries_.begin(); it != entries_.end();) {
            if (it->second.until <= now) {
                lost(it->second);
                it = entries_.erase(it);
            } else
                ++it;
        }
    }
    Entry* Find(const std::string& request_id) {
        auto it = entries_.find(request_id);
        return it == entries_.end() ? nullptr : &it->second;
    }
    void RetireCommand(const std::string& command_id) {
        for (auto it = entries_.begin(); it != entries_.end();) {
            if (it->second.command_id == command_id)
                it = entries_.erase(it);
            else
                ++it;
        }
    }
    void Erase(const std::string& request_id) { entries_.erase(request_id); }
    size_t Size() const { return entries_.size(); }

private:
    std::map<std::string, Entry> entries_;
};
}  // namespace km3::core
