/**
 * @file ts5009_group_test.cpp
 * @brief TS5009-36B 四电机菜单测试程序。
 * @hardware TS5009-36B，SocketCAN can1，节点0x141~0x144，1Mbps，减速比36。
 * @note 节点1/2为刮条，节点3/4为毛刷；成组动作到位后保持目标，不发送0x81取消位置目标。
 */
// TS5009-36B 四轴独立台架。Linux/C++17，无第三方库。
// g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic ts5009_group_test.cpp -o ts5009_group_test
// 依据 km3 ts5009_36b 协议与 mwd_can_test.py；输出轴单位，减速比默认36。
// CAN 逐节点命令背靠背发送，并非硬件同步触发。反馈差异监控也不等于绝对同步。
// 不写配置/零点、不使用0x80（会清圈数）；停止只使用0x81。
// 中文日志固定追加/root/test/docs/TS5009电机测试记录.txt，每行含时间，跨会话不覆盖。
// ./ts5009_group_test
// 1             默认5°/秒，持续伸出
// 1 10 0.1      刮条组以10°/秒伸出0.1输出轴圈
// 6 2 - 5 0.1   节点2负向运行，5°/秒、0.1圈
// 7 10 0.1      四台以10°/秒伸出0.1圈
// 5             全部停止

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <linux/can.h>
#include <linux/can/raw.h>
#include <net/if.h>
#include <poll.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <fcntl.h>
#include <unistd.h>
#include <vector>
#include "km3_travel_limits.hpp"
#include <optional>

namespace {
using Clock = std::chrono::steady_clock;
double Now() { return std::chrono::duration<double>(Clock::now().time_since_epoch()).count(); }
volatile std::sig_atomic_t g_signal = 0;
bool g_stop = false, g_quit = false;
std::deque<std::string> g_lines;
std::string g_input;
void Signal(int) { g_signal = 1; }
struct Interrupted {};
struct Error : std::runtime_error { using std::runtime_error::runtime_error; };

void Input() {
    pollfd p{STDIN_FILENO, POLLIN, 0};
    while (poll(&p, 1, 0) > 0 && (p.revents & (POLLIN | POLLHUP))) {
        char ch;
        const auto n = read(STDIN_FILENO, &ch, 1);
        if (n == 0) { g_quit = g_stop = true; return; }
        if (n < 0) { if (errno == EINTR) continue; return; }
        if (ch == '\n') {
            std::istringstream words(g_input);
            std::string word, extra;
            words >> word;
            if ((word == "5" || word == "0") && !(words >> extra)) {
                g_stop = true;
                if (word == "0") g_quit = true;
                g_lines.clear();
            } else if (!word.empty()) {
                if (g_lines.size() < 16) g_lines.push_back(g_input);
            }
            g_input.clear();
        } else if (ch != '\r') {
            if (g_input.size() < 256) g_input += ch;
            else { g_stop = true; g_input.clear(); }
        }
        p.revents = 0;
    }
    if (g_signal) g_quit = g_stop = true;
}
void CheckInput() { Input(); if (g_signal || g_stop || g_quit) throw Interrupted{}; }

double Number(const std::string& text) {
    std::size_t used = 0;
    double value;
    try { value = std::stod(text, &used); } catch (...) { throw Error("数值格式错误"); }
    if (used != text.size() || !std::isfinite(value)) throw Error("参数必须是有限数值");
    return value;
}
struct Options {
    std::string interface = "can1", test_socket, state_profile = "auto";
    std::string log_file = "/root/test/docs/TS5009电机测试记录.txt";
    double ratio = 36, speed = 5, timeout = .15, poll = .2;
    double position_gap = 30, speed_gap = 10, mismatch_time = 2, grace = 3;
    double arrive_tolerance = 1, settle_speed = 1;
    double stall_time = 10, move_timeout = 0;
    bool sync_check = true;
};

class Log {
public:
    void Open(const std::string& path) {
        const auto parent=std::filesystem::path(path).parent_path();
        if(!parent.empty()) std::filesystem::create_directories(parent);
        file_.open(path,std::ios::out | std::ios::app);
        if(!file_) throw Error("无法打开中文追加日志："+path);
        std::cout << "中文日志（持续追加）：" << path << '\n';
    }
    void Write(const std::string& text) {
        const auto t = std::time(nullptr);
        char stamp[64]; std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", std::localtime(&t));
        const auto line = std::string(stamp) + " " + text + "\n";
        file_ << line; file_.flush();
        if (!file_) throw Error("日志写入失败，停止运行");
        std::cout << line;
    }
private:
    std::ofstream file_;
};

can_frame Frame(int node, std::uint8_t code, std::uint8_t arg = 0) {
    can_frame frame{}; frame.can_id = 0x140 + node; frame.can_dlc = 8;
    frame.data[0] = code; frame.data[1] = arg; return frame;
}
void Put(can_frame& f, int at, std::int64_t value, int width) {
    const auto unsigned_value = static_cast<std::uint64_t>(value);
    for (int i = 0; i < width; ++i) f.data[at+i] = (unsigned_value >> (8*i)) & 255;
}
std::uint16_t U16(const can_frame& f, int at) { return f.data[at] | (std::uint16_t(f.data[at+1]) << 8); }
std::int16_t I16(const can_frame& f, int at) {
    const auto n = U16(f, at); return static_cast<std::int16_t>(n < 32768 ? n : int(n)-65536);
}
std::int64_t Angle(const can_frame& f) {
    std::uint64_t raw = 0;
    for (int i = 0; i < 7; ++i) raw |= std::uint64_t(f.data[i+1]) << (8*i);
    return std::int64_t(raw) - ((f.data[7]&128) ? (std::int64_t(1)<<56) : 0);
}

class Bus {
public:
    ~Bus() { if (fd_ >= 0) close(fd_); if (!local_.empty()) unlink(local_.c_str()); if (lock_ >= 0) close(lock_); }
    void Open(const Options& opt) {
        timeout_ = opt.timeout;
        if (!opt.test_socket.empty()) {
            if (opt.test_socket.size() >= sizeof(remote_.sun_path)) throw Error("测试套接字路径过长");
            test_ = true; fd_ = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
            remote_.sun_family = AF_UNIX;
            std::strcpy(remote_.sun_path, opt.test_socket.c_str());
            local_ = "/tmp/ts5009_" + std::to_string(getpid()) + ".sock";
            sockaddr_un local{}; local.sun_family = AF_UNIX; std::strcpy(local.sun_path, local_.c_str());
            if (fd_ < 0 || bind(fd_, reinterpret_cast<sockaddr*>(&local), sizeof(local)) < 0) throw Error("测试套接字打开失败");
            return;
        }
        if (opt.interface.size() >= IFNAMSIZ || opt.interface.find('/') != std::string::npos) throw Error("CAN接口名无效");
        lock_ = open(("/run/lock/ts5009_"+opt.interface+".lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        if (lock_ < 0 || flock(lock_, LOCK_EX | LOCK_NB) < 0) throw Error("同接口已有本测试程序运行");
        fd_ = socket(PF_CAN, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, CAN_RAW);
        if (fd_ < 0) throw Error("创建SocketCAN失败");
        int zero = 0;
        if (setsockopt(fd_, SOL_CAN_RAW, CAN_RAW_LOOPBACK, &zero, sizeof(zero)) < 0 ||
            setsockopt(fd_, SOL_CAN_RAW, CAN_RAW_RECV_OWN_MSGS, &zero, sizeof(zero)) < 0) throw Error("关闭本地回显失败");
        std::array<can_filter,4> filters{};
        for (int i=0; i<4; ++i) filters[i] = {canid_t(0x141+i), CAN_SFF_MASK | CAN_EFF_FLAG | CAN_RTR_FLAG};
        if (setsockopt(fd_, SOL_CAN_RAW, CAN_RAW_FILTER, filters.data(), sizeof(filters)) < 0) throw Error("CAN过滤器失败");
        const auto index = if_nametoindex(opt.interface.c_str());
        sockaddr_can addr{}; addr.can_family = AF_CAN; addr.can_ifindex = int(index);
        if (index == 0 || bind(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) throw Error("绑定CAN失败，请检查接口已配置并UP");
    }
    void Drain() {
        can_frame f{};
        for (int i=0; i<4096; ++i) {
            if (recv(fd_, &f, sizeof(f), MSG_DONTWAIT) < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) return;
                if (errno == EINTR) continue;
                throw Error("CAN清理接收失败");
            }
        }
        throw Error("CAN接收持续繁忙，请停止其他控制程序");
    }
    void Send(const can_frame& f) {
        const auto count = test_ ? sendto(fd_, &f, sizeof(f), 0, reinterpret_cast<sockaddr*>(&remote_), sizeof(remote_))
                                 : send(fd_, &f, sizeof(f), 0);
        if (count != sizeof(f)) throw Error("CAN发送失败：" + std::string(std::strerror(errno)));
    }
    std::vector<can_frame> Batch(const std::vector<can_frame>& requests, bool stopping = false, double timeout = 0) {
        if (!stopping) CheckInput();
        Drain();
        for (const auto& f : requests) { if (!stopping) CheckInput(); Send(f); }
        // 所有帧先发出，再统一等待匹配应答；不重发运动帧。
        std::vector<can_frame> replies(requests.size());
        std::vector<bool> got(requests.size(), false);
        const auto deadline = Now()+(timeout>0 ? timeout : timeout_);
        std::size_t count=0;
        while (count < requests.size() && Now() < deadline) {
            if (!stopping) CheckInput();
            pollfd p{fd_, POLLIN, 0};
            if (poll(&p,1,5) < 0) { if (errno == EINTR) continue; throw Error("CAN等待失败"); }
            if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) throw Error("CAN接口异常");
            if (!(p.revents & POLLIN)) continue;
            can_frame f{}; iovec iov{&f,sizeof(f)}; msghdr message{}; message.msg_iov=&iov; message.msg_iovlen=1;
            const auto n = recvmsg(fd_, &message, 0);
            if (n != sizeof(f) || (!test_ && (message.msg_flags & MSG_DONTROUTE)) || f.can_dlc != 8) continue;
            for (std::size_t i=0; i<requests.size(); ++i) {
                if (!got[i] && f.can_id == requests[i].can_id && f.data[0] == requests[i].data[0]) {
                    if ((f.data[0] == 0x88 || f.data[0] == 0x81) && std::memcmp(f.data,requests[i].data,8)!=0) throw Error("运行/停止应答不匹配");
                    replies[i]=f; got[i]=true; ++count; break;
                }
            }
        }
        if (count != requests.size()) throw Error("电机应答超时");
        return replies;
    }
    can_frame Query(int node, std::uint8_t code, std::uint8_t arg=0, bool stopping=false, double timeout=0) {
        try{
            return Batch({Frame(node,code,arg)},stopping,timeout)[0];
        }catch(const std::exception& e){
            char opcode[5];
            std::snprintf(opcode,sizeof(opcode),"0x%02X",unsigned(code));
            throw Error("轴"+std::to_string(node)+" "+opcode+" "+e.what());
        }
    }
private:
    int fd_=-1, lock_=-1; bool test_=false; double timeout_=.15;
    std::string local_; sockaddr_un remote_{};
};

struct Sample {
    std::int64_t angle=0;
    double speed=0, time=0;
    unsigned encoder=0, state=0, error=0, brake=0;
    bool enabled=false;
};
// 0x90 on the 00/10 firmware can mirror the raw value and report no offset.
enum class OriginEvidence { None, Offset, MultiAngle };

unsigned EncoderCountDistance(unsigned a,unsigned b) {
    const auto difference=a>b ? a-b : b-a;
    return std::min(difference,65536U-difference);
}

bool EncoderOffsetOmitted(const can_frame& frame,unsigned motor_state,unsigned expected) {
    return (motor_state==0x00 || motor_state==0x10) && expected!=0 &&
           U16(frame,6)==0 && U16(frame,2)==U16(frame,4);
}

OriginEvidence CheckOrigin(const can_frame& frame,unsigned motor_state,unsigned expected,bool near_angle_zero) {
    constexpr unsigned tolerance=128;
    if(!near_angle_zero)return OriginEvidence::None;
    const auto corrected=U16(frame,2), raw=U16(frame,4), offset=U16(frame,6);
    if(EncoderOffsetOmitted(frame,motor_state,expected))
        return EncoderCountDistance(raw,expected)<=tolerance ? OriginEvidence::MultiAngle : OriginEvidence::None;
    const bool near_encoder_zero=EncoderCountDistance(corrected,0)<=tolerance ||
        (offset<16384 && corrected>=16384-tolerance && corrected<16384);
    return near_encoder_zero && EncoderCountDistance(offset,expected)<=tolerance
        ? OriginEvidence::Offset : OriginEvidence::None;
}

constexpr std::array<int,4> kExtendSign{1,-1,-1,1};

struct Action {
    std::vector<int> nodes, signs;
    std::vector<Sample> start, previous;
    std::vector<double> paths;
    double speed=0, turns=0, started=0, bad_since=0, stall_since=0, last_progress=0;
    int stable=0, id=0;
    std::string label;
};

class App {
public:
    App(Options opt, Log& log) : opt_(std::move(opt)), log_(log) {}
    int Run() {
        bus_.Open(opt_); opened_=true;
        log_.Write("新会话启动，进程="+std::to_string(getpid())+"：接口="+opt_.interface+"，节点1/2=刮条，3/4=毛刷；伸出方向依次为+、-、-、+，减速比="+Format(opt_.ratio));
        log_.Write("独立CAN逐节点成组发帧，不承诺硬件绝对同步；速度°/秒，距离为输出轴圈数。请停止其他CAN控制程序。");
        try {
            for (int node=1; node<=4; ++node) {
                Sample s;
                try { s=Read(node,true); }
                catch(const std::exception& e){
                    log_.Write("启动回读未确认："+std::string(e.what()));
                    continue;
                }
                if(std::abs(s.speed)>.5)log_.Write("启动发现轴"+std::to_string(node)+"在运动。");
                if(s.error)log_.Write("启动发现节点"+std::to_string(node)+"故障=0x"+Hex2(s.error)+"，可输入9复位后再运动。");
            }
            Menu();
            double next=Now()+opt_.poll;
            while (!g_quit && !g_signal) {
                Input();
                if (g_stop) { g_lines.clear(); const bool ok=Stop("菜单停止",active_); g_stop=false; if(!ok) return 1; if(!g_quit) Menu(); }
                if (g_quit || g_signal) break;
                try {
                if (!g_lines.empty()) {
                    const auto line=g_lines.front(); g_lines.pop_front();
                    if (const auto token=km3_travel::ReadbackToken(line);!token.empty()) {
                        Readback(token);
                        Menu();
                    } else if (line.rfind("brake ",0)==0) {
                        Brake(line.substr(6));
                    } else if (line.rfind("hardware-zero ",0)==0) {
                        HardwareZeroCommand(line.substr(14));
                        Menu();
                    } else if (line=="9" || line.rfind("9 ",0)==0) {
                        try { ClearFaults(); }
                        catch (const std::exception& e) { std::cout << "清故障失败：" << e.what() << '\n'; }
                        Menu();
                    } else {
                        try { Start(Parse(line)); }
                        catch (const std::invalid_argument& e) { std::cout << "输入错误：" << e.what() << '\n'; Menu(); }
                    }
                    next=Now();
                }
                if (active_ && Now()>=next) { Poll(); next=Now()+opt_.poll; }
                if (!active_ && g_lines.empty() && travel_.Enabled() && Now()>=next_travel_) SampleTravel();
                } catch (const Interrupted&) {
                    g_lines.clear();
                    if(!Stop("菜单/信号中断停止",true)) return 1;
                    g_stop=false;
                    if(!g_quit && !g_signal) Menu();
                }
                pollfd p{STDIN_FILENO,POLLIN,0}; poll(&p,1,10);
            }
            return Stop("退出停止",active_) ? 0 : 1;
        } catch (const Interrupted&) { return Stop("中断停止",true) ? 0 : 1; }
        catch (const std::exception& e) {
            std::cerr << "故障：" << e.what() << '\n';
            try { log_.Write("故障："+std::string(e.what())+"；禁止重放运动，执行四轴停止。"); } catch (...) {}
            Stop("故障停止",true); return 1;
        }
    }
private:
    static std::string Format(double x) { std::ostringstream out; out<<std::fixed<<std::setprecision(6)<<x; return out.str(); }
    double TravelScale(int node) const {
        return kExtendSign[node-1]/(36000*opt_.ratio);
    }

    void PublishTravel(int node,std::int64_t angle) const {
        travel_.Publish(node,angle,TravelScale(node));
    }
    std::filesystem::path HardwarePath(int node) const {
        const char* directory=std::getenv("KM3_TEST_LIMIT_DIR");
        return std::filesystem::path(directory&&*directory?directory:"/root/test/.km3-travel-limits")/
               ("ts5009-origin-"+std::to_string(node));
    }
    void SaveRomOrigin(int node,unsigned offset,const char* state) {
        const auto path=HardwarePath(node);
        const auto staged=path.string()+".tmp";
        std::ofstream file(staged,std::ios::trunc);
        file<<offset<<' '<<state<<std::endl;
        file.close();
        if(!file){
            std::filesystem::remove(staged);
            throw Error("无法保存 ROM 零点核对记录");
        }
        std::filesystem::rename(staged,path);
    }

    std::string HardwareZero(int node) {
        if(active_)throw Error("正在动作，归零指令未发送");

        const auto speed=I16(bus_.Query(node,0x9C),4)/opt_.ratio;
        const auto before=Angle(bus_.Query(node,0x92));
        poll(nullptr,0,80);
        const auto final_speed=I16(bus_.Query(node,0x9C),4)/opt_.ratio;
        const auto after=Angle(bus_.Query(node,0x92));
        if(std::abs(speed)>opt_.settle_speed || std::abs(final_speed)>opt_.settle_speed ||
           std::abs(double(after-before))/(100*opt_.ratio)>.1)
            throw Error("电机未停稳，归零指令未发送");

        const auto encoder=bus_.Query(node,0x90);
        const auto expected=U16(encoder,4);
        // Keep the attempted record even if the ROM write reply is lost.
        SaveRomOrigin(node,expected,"attempted");
        travel_.NewReference(node);
        can_frame reply{};
        try {
            reply=bus_.Query(node,0x19,0,false,std::max(1.0,opt_.timeout));
        }catch(const std::exception& error){
            throw Error(std::string(error.what())+"；写入结果未确认，请给驱动重新上电后回读");
        }
        // Known firmware can report the offset, echo the command, or use a vendor layout.
        const bool standard=std::all_of(reply.data+1,reply.data+6,[](auto value){return value==0;});
        const auto reported=U16(reply,6);
        const unsigned offset=standard && reported ? reported : expected;
        SaveRomOrigin(node,offset,"pending");
        std::string payload;
        for(const auto byte:reply.data)payload+=" "+Hex2(byte);
        log_.Write("轴"+std::to_string(node)+" 0x19 ROM 回执"+payload+
                   "，写入前原始编码器="+std::to_string(expected)+"，待核对零偏="+std::to_string(offset));
        return "已收到 ROM 写入回执，请给该轴驱动重新上电，再点「回读状态」";
    }

    void HardwareZeroCommand(const std::string& args) {
        std::istringstream input(args);
        std::string axis,token,extra;
        input>>axis>>token;
        if((input>>extra) || (!token.empty() &&
           (token.size()!=16 || token.find_first_not_of("0123456789abcdef")!=std::string::npos)))return;
        std::string result;
        bool ok=false;
        try{
            if(axis.size()!=1 || axis[0]<'1' || axis[0]>'4')throw Error("请指定 1～4 中的一轴");
            result=HardwareZero(axis[0]-'0');
            ok=true;
        }catch(const std::exception& e){result=e.what();}
        result="轴"+axis+" "+result;
        log_.Write("驱动硬件归零 "+result);
        km3_travel::LimitNotice(result);
        if(!token.empty())std::cout<<"TS5009_ZERO "<<token<<(ok ? " ok " : " error ")<<result<<std::endl;
    }

    bool RomOriginReady(int node,const Sample& sample) {
        const auto path=HardwarePath(node);
        if(!std::filesystem::exists(path))return true;
        std::ifstream file(path);
        unsigned offset=0;
        std::string state;
        if(!(file>>offset>>state) || offset>65535)return false;
        // A completed ROM write needs only fresh drive status and position.
        // 0x90 is used to finish a pending hardware-zero operation.
        if(state=="verified" || state=="verified_angle")return true;
        if(state!="pending" && state!="attempted")return false;

        const bool near_angle=std::abs(double(sample.angle))/(100*opt_.ratio)<=.5;
        const auto encoder=bus_.Query(node,0x90);
        const auto evidence=CheckOrigin(encoder,sample.state,offset,near_angle);
        if(evidence==OriginEvidence::None){
            throw Error("ROM 零点待确认（位置 "+Format(sample.angle/(36000*opt_.ratio))+
                        " 圈，原始编码器 "+std::to_string(U16(encoder,4))+
                        "，驱动零偏 "+std::to_string(U16(encoder,6))+
                        "，预期零偏 "+std::to_string(offset)+"）");
        }
        if(evidence==OriginEvidence::MultiAngle){
            SaveRomOrigin(node,offset,"verified_angle");
            log_.Write("节点"+std::to_string(node)+" 0x90 未回传零偏；原始编码器和 0x92 硬件零点位置一致");
        }else{
            SaveRomOrigin(node,U16(encoder,6),"verified");
            log_.Write("节点"+std::to_string(node)+" ROM 零点已由 0x90/0x92 回读确认");
        }
        return true;
    }

    unsigned BrakeState(int node,bool stopping=false) {
        const auto state=bus_.Query(node,0x8C,0x10,stopping).data[1];
        if(state>1)throw Error("抱闸状态未知");
        return state;
    }

    static const char* BrakeLabel(unsigned state) {
        return state ? "抱闸已释放" : "抱闸已闭合";
    }

    void Brake(const std::string& args) {
        std::istringstream input(args);
        std::string axis,mode,token,extra;
        input>>axis>>mode>>token;
        if(token.size()!=16 || token.find_first_not_of("0123456789abcdef")!=std::string::npos)return;
        const auto reply=[&](bool ok,const std::string& detail){
            std::cout<<"TS5009_BRAKE "<<token<<(ok ? " ok " : " error ")<<detail<<std::endl;
        };
        if((input>>extra) || (axis!="all" && (axis.size()!=1 || axis[0]<'1' || axis[0]>'4')) ||
           (mode!="release" && mode!="engage")){
            reply(false,"抱闸命令无效");
            return;
        }
        if(active_){
            reply(false,"TS5009 正在动作，请停稳后操作抱闸");
            return;
        }
        const unsigned target=mode=="release" ? 1 : 0;
        const auto nodes=axis=="all" ? std::vector<int>{1,2,3,4} : std::vector<int>{axis[0]-'0'};
        for(const auto node:nodes){
            try{
                const auto status=bus_.Query(node,0x9C);
                if(std::abs(I16(status,4)/opt_.ratio)>.5)throw Error("电机未停稳");
            }catch(const std::exception& e){
                reply(false,"轴"+std::to_string(node)+" "+e.what()+"，本次抱闸操作未发送");
                return;
            }
        }

        std::vector<can_frame> commands;
        for(const auto node:nodes)commands.push_back(Frame(node,0x8C,target));
        try{
            bus_.Batch(commands);
        }catch(const std::exception& e){
            log_.Write("抱闸指令回执未齐，继续回读各轴状态："+std::string(e.what()));
        }
        poll(nullptr,0,50);
        bool ok=true;
        std::string result;
        for(const auto node:nodes){
            if(!result.empty())result+="；";
            result+="轴"+std::to_string(node)+" ";
            try{
                const auto actual=BrakeState(node);
                result+=BrakeLabel(actual);
                if(actual!=target){
                    ok=false;
                    result+="（与请求不一致）";
                }
            }catch(const std::exception& e){
                ok=false;
                result+="抱闸状态未确认："+std::string(e.what());
            }
        }
        log_.Write(std::string(target ? "释放抱闸 " : "闭合抱闸 ")+result);
        reply(ok,result);
    }

    void Readback(const std::string& token) {
        if(active_){km3_travel::ReadbackReply(token,false,"TS5009 正在动作，请停稳后回读");return;}
        bool ok=true;
        std::string result;
        for(int n=1;n<=4;++n){
            if(!result.empty())result+="；";
            result+="轴"+std::to_string(n)+" ";
            std::optional<Sample> sample;
            try{
                sample=Read(n,false,true);
                result+=Format(sample->angle*TravelScale(n))+
                    " 圈，状态 0x"+Hex2(sample->state)+"，故障 0x"+Hex2(sample->error)+
                    "，"+BrakeLabel(sample->brake);
                if(sample->error)throw Error("驱动故障");
                if(std::abs(sample->speed)>.5)throw Error("未停稳");
                if(!RomOriginReady(n,*sample))throw Error("ROM 零点待确认");
                if(!travel_.Hardware(n))travel_.MarkHardware(n);
                PublishTravel(n,sample->angle);
            }catch(const std::exception& e){
                ok=false;
                if(!sample)travel_.Unavailable(n);
                result+=sample ? "，"+std::string(e.what())+"，动作锁定" :
                    "状态回读失败："+std::string(e.what());
            }
        }
        km3_travel::ReadbackReply(token,ok,result);
    }

    void SampleTravel() {
        next_travel_=Now()+.2;
        const auto node=travel_node_;
        travel_node_=node==4?1:node+1;
        try{
            const auto angle=Angle(bus_.Query(node,0x92));
            PublishTravel(node,angle);
        }catch(const Interrupted&){} // The main loop handles the requested stop.
        catch(const std::exception&){travel_.Unavailable(node);}
    }
    Sample Read(int node, bool stopping=false, bool allow_fault=false) {
        Sample s;
        const auto a=bus_.Query(node,0x9A,0,stopping);
        s.state=a.data[6]; s.error=a.data[7];
        const bool v235=s.state==0x00 || s.state==0x10;
        const bool alternate=s.state==0x20 || s.state==0x30;
        if ((opt_.state_profile=="auto" && !v235 && !alternate) ||
            (opt_.state_profile=="v235" && !v235) || (opt_.state_profile=="20-30" && !alternate)) throw Error("节点"+std::to_string(node)+"状态字未知");
        s.enabled=s.state==0x00 || s.state==0x30;
        if (s.error && !stopping && !allow_fault) throw Error("节点"+std::to_string(node)+"报告故障="+std::to_string(s.error));
        const auto b=bus_.Query(node,0x9C,0,stopping); s.speed=I16(b,4)/opt_.ratio; s.encoder=U16(b,6);
        const auto c=bus_.Query(node,0x92,0,stopping); s.angle=Angle(c); s.time=Now();
        s.brake=BrakeState(node,stopping);
        PublishTravel(node,s.angle);
        return s;
    }
    void ClearFaults() {
        for (int node=1; node<=4; ++node) {
            auto before=Read(node,true);
            if (!before.error) {
                log_.Write("故障复位 节点"+std::to_string(node)+"：无故障，状态字=0x"+Hex2(before.state)+"。");
                continue;
            }
            bus_.Query(node,0x9B);
            auto after=Read(node,true);
            for (int attempt=0; attempt<20 && after.error; ++attempt) {
                poll(nullptr,0,100);
                after=Read(node,true);
            }
            log_.Write("故障复位 节点"+std::to_string(node)+"：故障0x"+Hex2(before.error)
                       +" -> 0x"+Hex2(after.error)+"，状态字=0x"+Hex2(after.state)
                       +(after.error ? "；故障仍在，请检查过温、抱闸和机械负载。" : "；故障已清除。"));
        }
    }
    static std::string Hex2(unsigned value) {
        char text[16]; std::snprintf(text,sizeof(text),"%02X",value); return text;
    }
    Action Parse(const std::string& line) {
        std::istringstream in(line); std::vector<std::string> w; std::string s;
        while(in>>s) w.push_back(s);
        auto invalid=[](const std::string& msg)->void { throw std::invalid_argument(msg); };
        Action a; a.speed=opt_.speed;
        if(w.empty()) invalid("请按菜单输入");
        std::size_t at=1;
        if(w[0]=="6") {
            if(w.size()<3 || w[1].size()!=1 || w[1][0]<'1' || w[1][0]>'4' || (w[2]!="+" && w[2]!="-")) invalid("单轴格式：6 节点 +或- [速度 [圈数]]");
            a.nodes={w[1][0]-'0'}; a.signs={w[2]=="+"?1:-1}; at=3;
            a.label="单轴节点"+w[1]+"方向"+w[2];
        } else {
            const int code=w[0][0]-'0';
            if(w[0].size()!=1 || !((code>=1 && code<=4) || code==7 || code==8))
                invalid("菜单仅接受0..9；5停止，9清故障，0退出");
            if(code<=2){
                a.nodes={1,2};
                a.label="刮条组";
            }else if(code<=4){
                a.nodes={3,4};
                a.label="毛刷组";
            }else{
                a.nodes={1,2,3,4};
                a.label="四轴同时";
            }
            const bool extending=code==1 || code==3 || code==7;
            for(int node:a.nodes)a.signs.push_back(kExtendSign[node-1]*(extending ? 1 : -1));
            a.label+=extending ? "伸出" : "缩回";
        }
        if(w.size()>at+2) invalid("参数太多");
        try {
            if(w.size()>at) a.speed=Number(w[at]);
            if(w.size()>at+1) a.turns=Number(w[at+1]);
            if(a.speed<=0 || (w.size()>at+1 && a.turns<=0)) invalid("速度和圈数须大于0，方向由菜单决定");
            const double speed_raw=a.speed*opt_.ratio*(a.turns>0 ? 1 : 100);
            if(!std::isfinite(speed_raw) || speed_raw<.5 || speed_raw>(a.turns>0 ? 65535.0 : 7200000.0)) invalid("速度超出协议编码范围");
            if(a.turns>0 && (!std::isfinite(a.turns*36000*opt_.ratio) || a.turns*36000*opt_.ratio>4294967295.0)) invalid("圈数超出位置编码范围");
            if(a.turns>0 && std::round(a.turns*36000*opt_.ratio)==0) invalid("距离小于协议最小角度单位");
        } catch(const Error& e) { invalid(e.what()); }
        return a;
    }
    void Start(Action a) {
        // 任何新命令先使全部轴停稳，单轴与成组动作不会混合。
        if(active_ && !Stop("切换动作",true)) throw Error("切换前停止未确认");
        km3_travel::LimitNotice("—");
        km3_travel::Limit limits("ts5009",travel_);
        if(limits.Active() && a.turns<=0){
            km3_travel::LimitNotice("已设置行程限位，请输入有限圈数");
            throw std::invalid_argument("已设置行程限位，请输入有限圈数");
        }
        const double counts_per_turn=36000*opt_.ratio;
        auto span=std::llround(a.turns*counts_per_turn);
        bool limited=false;
        std::vector<km3_travel::AxisLimit> bounds;
        a.id=++operation_; a.started=Now();
        a.start.reserve(a.nodes.size());
        std::vector<can_frame> moves;
        for(std::size_t i=0;i<a.nodes.size();++i) {
            const int node=a.nodes[i];
            if(!travel_.Hardware(node) && std::filesystem::exists(HardwarePath(node))){
                const auto message="节点"+std::to_string(node)+" 硬件坐标未回读，请点击回读状态，整组未运动";
                km3_travel::LimitNotice(message);
                throw std::invalid_argument(message);
            }
            Sample s;
            try{
                s=Read(node);
                if(std::abs(s.speed)>.5)throw Error("电机未停稳");
            }catch(const std::exception& e){
                const auto message="动作前检查失败："+std::string(e.what())+"，整组未运动";
                km3_travel::LimitNotice(message);
                throw std::invalid_argument(message);
            }
            a.start.push_back(s);
            try {
                const auto bound=limits.Get(node,TravelScale(node));
                bounds.push_back(bound);
                const auto room=bound.Room(s.angle,a.signs[i]);
                if(room==0)throw std::invalid_argument("节点"+std::to_string(node)+"已到达"+
                                                       bound.Endpoint(a.signs[i])+"限位，整组未运动");
                if(room<=span){span=room;limited=true;}
            } catch(const std::invalid_argument& error){
                km3_travel::LimitNotice(error.what());
                throw;
            }
        }
        if(limited){
            a.turns=span/counts_per_turn;
            km3_travel::LimitNotice("受行程限位约束，整组最多移动 "+Format(a.turns)+" 圈");
        }
        for(std::size_t i=0;i<a.nodes.size();++i){
            const auto& s=a.start[i];
            auto f=Frame(a.nodes[i],a.turns>0 ? 0xA4 : 0xA2);
            if(a.turns>0) {
                const double target=double(s.angle)+a.signs[i]*span;
                if(target < -2147483648.0 || target > 2147483647.0) throw std::invalid_argument("当前位置加行程超过A4绝对目标范围，未发送运动");
                Put(f,2,std::llround(a.speed*opt_.ratio),2); Put(f,4,std::int64_t(target),4);
            } else Put(f,4,a.signs[i]*std::llround(a.speed*opt_.ratio*100),4);
            moves.push_back(f);
        }
        log_.Write("操作"+std::to_string(a.id)+"开始准备："+a.label+"，目标速度="+Format(a.speed)+"°/秒，"+(a.turns>0 ? "目标距离="+Format(a.turns)+"输出轴圈" : "持续运行，输入5全停"));
        // 先确认全部轴均已使能、松闸，然后才允许发送任何运动帧。
        for(std::size_t i=0;i<a.nodes.size();++i) {
            const int node=a.nodes[i];
            if(!a.start[i].enabled) bus_.Query(node,0x88);
            auto s=Read(node);
            if(!s.enabled) throw Error("使能未确认");
            if(s.brake==0) {
                const auto r=bus_.Query(node,0x8C,1);
                if(r.data[1]!=1) throw Error("释放抱闸未确认");
            }
        }
        const auto ready=Now()+.3;
        while(Now()<ready) { CheckInput(); poll(nullptr,0,5); }
        for(const auto node:a.nodes) { auto s=Read(node); if(!s.enabled || s.brake!=1 || std::abs(s.speed)>.5) throw Error("运动前使能/抱闸/速度条件变化"); }
        for(const auto node:a.nodes)if(!limits.Matches(node))throw Error("准备期间行程零点失效");
        limits_.emplace(std::move(limits));bounds_=std::move(bounds);limited_=limited;
        a.started=Now(); a.previous=a.start; a.paths.assign(a.nodes.size(),0);
        a.stall_since=a.started;
        action_=a; active_=true;
        if(a.speed*opt_.ratio>32767) log_.Write("高速提示：9C速度int16范围不足，反馈速度采用92多圈位置差分，不能证明瞬时峰值。");
        bus_.Batch(moves);
        log_.Write("操作"+std::to_string(a.id)+"已成组下发（先全部发帧，再等待应答），速度幅值相同，镜像方向相反。");
    }
    void Poll() {
        auto& a=action_; std::vector<Sample> samples;
        double total_progress=0; bool all_arrived=true;
        for(std::size_t i=0;i<a.nodes.size();++i) {
            auto s=Read(a.nodes[i]);
            const bool derived_speed=a.speed*opt_.ratio>32767;
            if(derived_speed) {
                const double dt=s.time-a.previous[i].time;
                if(dt<=0) throw Error("编码器反馈时间无效");
                s.speed=double(s.angle-a.previous[i].angle)/(100*opt_.ratio*dt);
            }
            if(!s.enabled || s.brake!=1) throw Error("运行中使能/抱闸状态异常");
            if(!limits_->Matches(a.nodes[i])||bounds_[i].OutsideAfter(s.angle,a.start[i].angle)){
                km3_travel::LimitNotice("越过行程限位或零点失效，执行停止");
                throw Error("越过行程限位或零点失效");
            }
            const double progress=a.signs[i]*double(s.angle-a.start[i].angle)/(100*opt_.ratio);
            a.paths[i]+=std::abs(double(s.angle-a.previous[i].angle))/(100*opt_.ratio);
            total_progress+=progress;
            std::ostringstream out; out<<std::fixed<<std::setprecision(6);
            out<<"操作"<<a.id<<" "<<a.label<<" 节点"<<a.nodes[i]<<" 编码器原始="<<s.encoder
               <<" 多圈角度原始="<<s.angle<<" 反馈速度="<<s.speed<<"°/秒"<<(derived_speed ? "(92位置差分)" : "(9C)")
               <<" 电机轴圈数="<<s.angle/36000.0<<" 输出轴圈数="<<s.angle/(36000*opt_.ratio)
               <<" 本次有向位移="<<double(s.angle-a.start[i].angle)/(100*opt_.ratio)<<"°"
               <<" 本次有向圈数="<<double(s.angle-a.start[i].angle)/(36000*opt_.ratio)
               <<" 累计路程="<<a.paths[i]<<"°("<<a.paths[i]/360<<"圈)";
            log_.Write(out.str());
            const double error=std::abs(progress-a.turns*360);
            all_arrived=all_arrived && a.turns>0 && error<=opt_.arrive_tolerance && std::abs(s.speed)<=opt_.settle_speed;
            samples.push_back(s);
        }
        const double now=Now(), elapsed=now-a.started;
        bool bad=false;
        if(elapsed>opt_.grace) {
            for(std::size_t i=0;i<samples.size();++i)
                if(a.signs[i]*samples[i].speed < -std::max(1.0,a.speed*.1)) bad=true;
            if(opt_.sync_check && samples.size()>=2) {
              for(std::size_t pair=0;pair+1<samples.size();pair+=2) {
                // 顺序采样按时间差给位置差额外容差，避免将采样延迟当失步。
                const auto j=pair,k=pair+1;
                const double p0=a.signs[j]*double(samples[j].angle-a.start[j].angle)/(100*opt_.ratio);
                const double p1=a.signs[k]*double(samples[k].angle-a.start[k].angle)/(100*opt_.ratio);
                const double age=std::abs(samples[j].time-samples[k].time);
                if(std::abs(p0-p1)>opt_.position_gap+a.speed*age ||
                    std::abs(a.signs[j]*samples[j].speed-a.signs[k]*samples[k].speed)>std::max(opt_.speed_gap,a.speed*.5)) bad=true;
              }
            }
        }
        if(bad) { if(a.bad_since==0) a.bad_since=now; if(now-a.bad_since>=opt_.mismatch_time) throw Error("方向错误或组内位置/速度持续偏差，四轴停止"); }
        else a.bad_since=0;
        const double min_progress=opt_.stall_time>0 ? std::min(.05,a.speed*opt_.stall_time*.25) : .05;
        if(std::abs(total_progress-a.last_progress)>=min_progress) { a.last_progress=total_progress; a.stall_since=now; }
        if(opt_.stall_time>0 && !all_arrived && now-a.stall_since>opt_.stall_time && elapsed>opt_.grace) throw Error("长时间无编码器位移，疑似堵转");
        const double timeout=opt_.move_timeout>0 ? opt_.move_timeout : (a.turns>0 ? std::max(30.0,a.turns*360/a.speed*3+15) : 0);
        if(timeout>0 && elapsed>timeout) throw Error("动作超时");
        a.previous=samples;
        a.stable=all_arrived ? a.stable+1 : 0;
        if(a.stable>=3) {
            std::ostringstream done; done<<std::fixed<<std::setprecision(6);
            done<<"操作"<<a.id<<"到位确认（"<<a.label<<"）：";
            for(std::size_t i=0;i<a.nodes.size();++i)
                done<<"节点"<<a.nodes[i]<<"位移"<<a.signs[i]*double(samples[i].angle-a.start[i].angle)/(100*opt_.ratio)
                    <<"°("<<a.signs[i]*double(samples[i].angle-a.start[i].angle)/(36000*opt_.ratio)<<"圈) ";
            log_.Write(done.str()+"；保持本次绝对目标，不发送0x81取消位置目标。");
            active_=false;
            limits_.reset();
            if(limited_)km3_travel::LimitNotice("已到达行程限位，整组定位停止");
            Menu();
        }
    }
    bool Stop(const std::string& why, bool force) {
        if(!opened_) return false;
        const bool had_action=active_;
        const bool send_stop=force || had_action;
        bool ok=true;
        if(send_stop) {
            std::vector<can_frame> stops;
            for(int node=1;node<=4;++node) stops.push_back(Frame(node,0x81));
            // 每个停止帧都尝试发出，任何一轴发送失败不跳过其余轴。
            for(const auto& f:stops) try { bus_.Send(f); } catch(const std::exception& e) { ok=false; std::cerr<<e.what()<<'\n'; }
        } else {
            log_.Write("操作"+std::to_string(operation_)+"结束前检查：无运动中动作，保持当前绝对目标，未发送0x81。");
        }
        // 不依赖ACK确认停止：用新鲜9C/92连续两轮低速且位置稳定核对。
        std::array<Sample,4> prior{};
        std::array<bool,4> final_known{};
        bool previous_good=false, confirmed=false;
        for(int attempt=0;attempt<20 && !confirmed;++attempt) {
            bool round_good=true; std::array<Sample,4> current{};
            for(int node=1;node<=4;++node) {
                try { current[node-1]=Read(node,true); final_known[node-1]=true; if(std::abs(current[node-1].speed)>2.0) round_good=false; }
                catch(const std::exception& e) { final_known[node-1]=false; round_good=false; std::cerr<<"节点"<<node<<"停止核对："<<e.what()<<'\n'; }
            }
            bool stable=previous_good && round_good;
            if(stable) for(int i=0;i<4;++i) if(std::abs(double(current[i].angle-prior[i].angle))/(100*opt_.ratio)>.5) stable=false;
            confirmed=stable; prior=current; previous_good=round_good;
            if(!confirmed) poll(nullptr,0,100);
        }
        active_=false;
        limits_.reset();
        if(had_action) {
            for(std::size_t i=0;i<action_.nodes.size();++i) {
                const int index=action_.nodes[i]-1;
                try {
                    if(!final_known[index]) {
                        log_.Write("操作"+std::to_string(operation_)+" 节点"+std::to_string(index+1)+"最终反馈未知，速度/行程/圈数无法确认。");
                        continue;
                    }
                    const auto& s=prior[index];
                    action_.paths[i]+=std::abs(double(s.angle-action_.previous[i].angle))/(100*opt_.ratio);
                    const double displacement=double(s.angle-action_.start[i].angle)/(100*opt_.ratio);
                    std::ostringstream out; out<<std::fixed<<std::setprecision(6);
                    out<<"操作"<<operation_<<" 最终反馈 节点"<<index+1<<" 编码器原始="<<s.encoder
                       <<" 多圈角度原始="<<s.angle<<" 反馈速度="<<s.speed<<"°/秒(9C，停止采样)"
                       <<" 电机轴圈数="<<s.angle/36000.0<<" 输出轴圈数="<<s.angle/(36000*opt_.ratio)
                       <<" 本次有向位移="<<displacement<<"° 本次有向圈数="<<displacement/360
                       <<" 累计路程="<<action_.paths[i]<<"°("<<action_.paths[i]/360<<"圈)";
                    log_.Write(out.str());
                } catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; ok=false; }
            }
        }
        try { log_.Write("操作"+std::to_string(operation_)+"结束："+why+"；"+(send_stop ? "四轴停止" : "当前位置保持")+(confirmed && ok ? "已由连续反馈确认。" : "未确认！请现场检查或硬件急停。")); }
        catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; ok=false; }
        return ok && confirmed;
    }
    void Menu() {
        std::cout<<"\n1 刮条组伸出（节点1+、2-）\n2 刮条组缩回（节点1-、2+）\n3 毛刷组伸出（节点3-、4+）\n4 毛刷组缩回（节点3+、4-）\n5 全部停止\n6 单独电机控制\n7 四台同时伸出（1+、2-、3-、4+）\n8 四台同时缩回（1-、2+、3+、4-）\n9 四台故障复位\n0 停止并退出\n"
                 <<"格式：1..4、7、8 [速度°/秒 [距离输出轴圈数]]；不加距离持续运行，默认速度"<<opt_.speed<<"°/秒。\n"
                 <<"单轴：6 节点 +或- [速度 [圈数]]，例如6 1 + 5 0.1。定程到位后保持目标，不自动发送0x81。\n请输入并回车（运动时5始终可用）：\n";
    }
    km3_travel::Feedback travel_{"ts5009"};
    std::optional<km3_travel::Limit> limits_;
    std::vector<km3_travel::AxisLimit> bounds_;
    bool limited_=false;
    double next_travel_=0;
    int travel_node_=1;
    Options opt_; Log& log_; Bus bus_; bool opened_=false,active_=false; int operation_=0; Action action_;
};

void Help() {
    std::cout<<"TS5009-36B四电机菜单测试\n编译：g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic ts5009_group_test.cpp -o ts5009_group_test\n"
             <<"运行：./ts5009_group_test [选项]\n默认can1，1M（沿用接口配置、不重置接口），节点1..4，减速比36，速度5°/秒。\n"
             <<"1刮条伸、2刮条缩、3毛刷伸、4毛刷缩、7四台伸、8四台缩；格式：1 [速度 [输出轴圈数]]。\n5全停；9四台故障复位；0退出；6 节点 +/- [速度 [圈数]]单独控制。\n"
             <<"--interface NAME  --ratio N  --speed N  --timeout 秒  --poll 秒\n"
             <<"--state-profile auto|v235|20-30（auto只读识别00/10或20/30，不清圈）\n"
             <<"--position-gap 度（默认30） --speed-gap 度/秒（默认10或目标50%较大者）\n"
             <<"--mismatch-time 秒（默认2） --grace 秒（默认3） --no-sync-check（关闭组内偏差检查）\n"
             <<"--arrive-tolerance 度（默认1） --settle-speed 度/秒（默认1）\n"
             <<"--stall-time 秒（默认10，0关闭） --move-timeout 秒（默认0：定程自动估计、持续运行无限时）\n"
             <<"--test-socket PATH（仅离线：AF_UNIX DGRAM，16字节can_frame，回原客户端地址，无CAN访问）\n"
             <<"中文TXT固定追加/root/test/docs/TS5009电机测试记录.txt，每行带时间，所有动作与会话共用，不覆盖。\n"
             <<"--log-file PATH（可选日志路径，用于离线验收隔离）；速度/行程/圈数来自9C/92反馈。\n"
             <<"组内镜像同指令速度，背靠背发帧；独立CAN命令不能保证硬件绝对同时或瞬时实际速度完全一致。\n"
             <<"定程到位后保持A4绝对目标，不发送0x81；手动停止、故障和退出运动中才发送0x81。\n"
             <<"9C速度为int16电机轴°/秒；目标超过32767时采用92位置差分估速，不保证瞬时峰值可观测。\n"
             <<"无机械限位证据，持续模式需操作者监护；通信异常停止全部，掉总线不能保证机械已停。\n";
}
} // namespace

int main(int argc,char** argv) {
    std::cout<<std::unitbuf;
    Options opt;
    try {
        for(int i=1;i<argc;++i) {
            const std::string key=argv[i];
            if(key=="--help" || key=="-h") { Help(); return 0; }
            if(key=="--no-sync-check") { opt.sync_check=false; continue; }
            if(i+1>=argc) throw Error("选项缺少参数："+key);
            const std::string value=argv[++i];
            if(key=="--interface") opt.interface=value;
            else if(key=="--test-socket") opt.test_socket=value;
            else if(key=="--log-file") opt.log_file=value;
            else if(key=="--state-profile") opt.state_profile=value;
            else {
                const double n=Number(value);
                if(key=="--stall-time" || key=="--move-timeout") { if(n<0) throw Error("超时不能为负"); }
                else if(n<=0) throw Error("选项数值须大于0");
                if(key=="--ratio") opt.ratio=n;
                else if(key=="--speed") opt.speed=n;
                else if(key=="--timeout") opt.timeout=n;
                else if(key=="--poll") opt.poll=n;
                else if(key=="--position-gap") opt.position_gap=n;
                else if(key=="--speed-gap") opt.speed_gap=n;
                else if(key=="--mismatch-time") opt.mismatch_time=n;
                else if(key=="--grace") opt.grace=n;
                else if(key=="--arrive-tolerance") opt.arrive_tolerance=n;
                else if(key=="--settle-speed") opt.settle_speed=n;
                else if(key=="--stall-time") opt.stall_time=n;
                else if(key=="--move-timeout") opt.move_timeout=n;
                else throw Error("未知参数："+key);
            }
        }
        if(opt.state_profile!="auto" && opt.state_profile!="v235" && opt.state_profile!="20-30") throw Error("状态规则无效");
        if(!std::isfinite(36000*opt.ratio) || opt.timeout>10 || opt.poll>10) throw Error("减速比溢出或通信/采样间隔过长");
        struct sigaction handler{}; handler.sa_handler=Signal; sigemptyset(&handler.sa_mask);
        for(const int sig:{SIGINT,SIGTERM,SIGHUP}) sigaction(sig,&handler,nullptr);
        signal(SIGPIPE,SIG_IGN);
        Log log; log.Open(opt.log_file);
        App app(opt,log); return app.Run();
    } catch(const std::exception& e) { std::cerr<<"错误："<<e.what()<<'\n'; return 1; }
}
