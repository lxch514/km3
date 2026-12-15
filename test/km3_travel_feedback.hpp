#ifndef KM3_TRAVEL_FEEDBACK_HPP
#define KM3_TRAVEL_FEEDBACK_HPP

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace km3_travel {

// The test program owns the reads. WebUI only consumes the latest snapshots.
class Feedback {
public:
    explicit Feedback(const char* module, unsigned protocol_version=3) : protocol_version_(protocol_version) {
        const char* directory = std::getenv("KM3_TEST_TRAVEL_DIR");
        if (!directory || !*directory) return;
        ::mkdir(directory, 0700);
        const auto pid = static_cast<long>(::getpid());
        session_ = std::chrono::duration_cast<std::chrono::nanoseconds>(
            Clock::now().time_since_epoch()).count();
        for (unsigned node = 1; node < paths_.size(); ++node) {
            paths_[node] = std::string(directory) + "/" + module + "-" + std::to_string(node);
            staging_[node] = paths_[node] + "." + std::to_string(pid) + ".tmp";
        }
    }

    bool Enabled() const { return !paths_[1].empty(); }
    bool Hardware(unsigned node) const { return hardware_[node]; }
    unsigned Generation(unsigned node) const { return generation_[node]; }
    void MarkHardware(unsigned node) { NewReference(node); hardware_[node]=true; }
    bool MatchesReference(unsigned node,long pid,std::int64_t session,unsigned generation) const {
        return Enabled() && pid==getpid() && session==session_ && generation==generation_[node];
    }

    void Publish(unsigned node, std::int64_t raw_position, double units_per_count) const noexcept {
        if (!Enabled() || !std::isfinite(units_per_count) || units_per_count == 0) return;
        auto* out = std::fopen(staging_[node].c_str(), "w");
        if (!out) return;
        const double now = std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
        const bool written = std::fprintf(out, "%ld %lld %u %.9f %lld %.17g %u %u\n",
            static_cast<long>(::getpid()), static_cast<long long>(session_), generation_[node],
            now, static_cast<long long>(raw_position), units_per_count, protocol_version_, unsigned(hardware_[node])) > 0;
        if (std::fclose(out) == 0 && written &&
            std::rename(staging_[node].c_str(), paths_[node].c_str()) == 0) return;
        std::remove(staging_[node].c_str());
    }

    void Unavailable(unsigned node) const noexcept {
        if (Enabled()) std::remove(paths_[node].c_str());
    }

    void NewReference(unsigned node) noexcept {
        ++generation_[node];
        hardware_[node]=false;
        Unavailable(node);
    }

private:
    using Clock = std::chrono::steady_clock;
    std::array<std::string, 5> paths_, staging_;
    std::array<unsigned, 5> generation_{};
    std::array<bool, 5> hardware_{};
    std::int64_t session_ = 0;
    unsigned protocol_version_;
};

}  // namespace km3_travel

#endif
