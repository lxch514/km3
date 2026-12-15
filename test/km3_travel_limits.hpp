#pragma once

#include "km3_travel_feedback.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace km3_travel {

struct AxisLimit {
    double upper{}, scale{};

    std::int64_t Room(std::int64_t current, int direction) const {
        if (!upper) return std::numeric_limits<std::int64_t>::max();
        const auto position=TravelCounts(current);
        const auto remaining=direction*scale>0 ? FarEndCounts()-position : position;
        if (remaining <= 0) return 0;
        if (remaining >= std::numeric_limits<std::int64_t>::max())
            return std::numeric_limits<std::int64_t>::max();
        return static_cast<std::int64_t>(remaining);
    }

    const char* Endpoint(int direction) const {
        return direction*scale>0 ? "最远端" : "零点";
    }

    bool OutsideAfter(std::int64_t current,std::int64_t initial) const {
        if (!upper) return false;
        const auto position=TravelCounts(current);
        const auto start=TravelCounts(initial);
        // When starting outside the limits, allow recovery with one count of feedback tolerance.
        return position > std::max(FarEndCounts(),start)+1 ||
               position < std::min(0.0L,start)-1;
    }

private:
    long double TravelCounts(std::int64_t position) const {
        const auto counts=static_cast<long double>(position);
        return scale>0 ? counts : -counts;
    }

    long double FarEndCounts() const {
        return std::floor(static_cast<long double>(upper)/std::abs(scale));
    }
};

inline void LimitNotice(const std::string& message) {
    std::cout<<"TRAVEL_LIMIT "<<message<<std::endl;
}

inline std::string ReadbackToken(const std::string& command) {
    if(command.size()!=27 || command.compare(0,11,"read-state ")!=0)return {};
    const auto token=command.substr(11);
    return token.find_first_not_of("0123456789abcdef")==std::string::npos ? token : std::string{};
}

inline void ReadbackReply(const std::string& token,bool ok,const std::string& detail) {
    std::cout<<"TRAVEL_READBACK "<<token<<(ok?" ok ":" error ")<<detail<<std::endl;
}

inline std::filesystem::path LimitDirectory() {
    const char* directory=std::getenv("KM3_TEST_LIMIT_DIR");
    return directory && *directory ? directory : "/root/test/.km3-travel-limits";
}

class Limit {
public:
    Limit(const char* module, const Feedback& feedback)
        : feedback_(feedback) {
        const auto root=LimitDirectory();
        std::error_code error;
        std::filesystem::create_directories(root,error);
        if (error) throw std::invalid_argument("无法打开行程限值目录");
        const auto lock_path=root/(std::string(module)+".lock");
        int fd=::open(lock_path.c_str(),O_CREAT|O_RDWR|O_CLOEXEC|O_NOFOLLOW,0600);
        if (fd < 0) throw std::invalid_argument("无法打开行程限值锁");
        if (::flock(fd,LOCK_EX|LOCK_NB)) {
            ::close(fd);
            throw std::invalid_argument("行程限值正在更新，请重试");
        }
        try {
            const auto path=root/(std::string(module)+".limit");
            if (std::filesystem::exists(path)) {
                std::ifstream input(path);
                if (!(input>>upper_) || !std::isfinite(upper_) || upper_<0)
                    throw std::invalid_argument("行程限值文件无效");
                unsigned node=0;
                while (input>>node) {
                    if (node<1 || node>4 || axes_[node].valid)
                        throw std::invalid_argument("行程限值轴号无效");
                    auto& axis=axes_[node];
                    if (!(input>>axis.pid>>axis.session>>axis.generation>>axis.scale>>axis.zero) ||
                        !std::isfinite(axis.scale) || axis.scale==0)
                        throw std::invalid_argument("行程限值零点记录无效");
                    axis.valid=true;
                }
                if (!input.eof()) throw std::invalid_argument("行程限值记录无效");
            }
        } catch (...) {
            ::close(fd);
            throw;
        }
        fd_=fd;
        for(unsigned node=1;node<=4;++node)generations_[node]=feedback_.Generation(node);
    }
    Limit(const Limit&)=delete;
    Limit& operator=(const Limit&)=delete;
    Limit(Limit&& other) noexcept : feedback_(other.feedback_),
        axes_(other.axes_), generations_(other.generations_), upper_(other.upper_), fd_(other.fd_) { other.fd_=-1; }
    ~Limit() { if (fd_>=0) ::close(fd_); }

    bool Active() const { return upper_>0; }

    AxisLimit Get(unsigned node, double scale) const {
        if (!Active()) return {};
        if (!feedback_.Hardware(node) || !std::isfinite(scale) || scale==0)
            throw std::invalid_argument("节点"+std::to_string(node)+"硬件坐标尚未确认，请点击回读状态");
        return {upper_,scale};
    }

    bool Matches(unsigned node) const {
        return !Active() || (feedback_.Hardware(node) && generations_[node]==feedback_.Generation(node));
    }
private:
    struct Axis {
        bool valid=false;
        long pid=0;
        std::int64_t session=0;
        unsigned generation=0;
        double scale=0;
        std::int64_t zero=0;
    };
    const Feedback& feedback_;
    std::array<Axis,5> axes_{};
    std::array<unsigned,5> generations_{};
    double upper_=0;
    int fd_=-1;
};

}  // namespace km3_travel
