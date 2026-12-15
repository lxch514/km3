/**
 * P65MAX-S 四轴菜单测试；六叶树类型41/index0/ch0，CAN FD 1M/5M。
 * 编译：g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -I/root/km3/device/vendor/lys-sdk/include p65max_lift_test.cpp -ldl -o p65max_lift_test
 * 参考 km3_check_online.py 的四轴48字节帧、12字节反馈及 InitCANFD 配置。
 * 启动/退出/菜单7/--read-only 均不发送电机命令。失能会释放保持扭矩。
 */
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <poll.h>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include "lyscan.h"
#include "shared_lys_client.hpp"

namespace {
using Clock=std::chrono::steady_clock;
double Now(){return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();}
volatile std::sig_atomic_t running=1;
void Signal(int){running=0;}
struct Error:std::runtime_error{using std::runtime_error::runtime_error;};
struct Options { unsigned index=0; bool readonly=false; double duration=1.5,reply_timeout=1.5,freshness=5;
    std::string sdk="/root/km3/device/vendor/lys-sdk/lib/liblyscan.so"; };
std::string ReadFile(const std::filesystem::path& p){std::ifstream f(p);std::string s;std::getline(f,s);return s;}
std::uint16_t U16(const UCHAR* p){return p[0]|(std::uint16_t(p[1])<<8);}
void Put16(UCHAR* p,std::uint16_t n){p[0]=n&255;p[1]=n>>8;}
double SignedDecode(std::uint16_t raw,double maximum){return (double(raw)-32768)/(raw<32768?32768:32767)*maximum;}
constexpr double kPi=3.14159265358979323846;
constexpr double kPositionMaxRad=12.5;
constexpr double kHoldKp=100, kHoldKd=1;
constexpr double kHoldTorqueBudget=2.1; // Host observation budget, not a drive torque cap.
constexpr double kHoldPeriod=.010, kHoldReplyTimeout=.050, kHoldFreshness=.100;
constexpr std::uint16_t kHoldKpWire=static_cast<std::uint16_t>(kHoldKp*65535/500+.5);
constexpr std::uint16_t kHoldKdWire=static_cast<std::uint16_t>(kHoldKd*65535/5+.5);
constexpr double kWireKp=kHoldKpWire*500.0/65535, kWireKd=kHoldKdWire*5.0/65535;
const std::vector<unsigned> kAllAxes{1,2,3,4};
enum class HoldState { Off, Active, Suspended };
struct Feedback { bool valid=false; unsigned node=0; std::uint16_t msg=0,raw=0; unsigned status=0,voltage=0;
    double degrees=0,speed=0,torque=0,received=0;int temperature=0; };
Feedback Decode(const LCAN_CANFD_OBJ& f){
    Feedback s;
    if(f.id<1||f.id>4||f.dataLen!=12||f.externFlag||f.remoteFlag)return s;
    s.valid=true;s.node=f.id;s.msg=U16(f.data);s.raw=U16(f.data+2);s.status=f.data[9];s.voltage=f.data[10];
    s.degrees=SignedDecode(s.raw,kPositionMaxRad)*180/kPi;s.speed=SignedDecode(U16(f.data+4),65)*180/kPi;
    s.torque=SignedDecode(U16(f.data+6),100);s.temperature=int(f.data[8])-40;s.received=Now();return s;
}
bool Matched(const Feedback& s,std::uint16_t msg){return s.valid&&s.msg==msg;}
bool AtTarget(const Feedback& feedback,bool enabled){
    return feedback.valid && bool(feedback.status&1)==enabled &&
           (!enabled || !(feedback.status&0x7E));
}
bool DisabledForGroup(const Feedback& feedback,std::uint16_t msg,bool quiet_before_send){
    // Special-command firmware has been observed returning 0 or 0xFFF7
    // without echoing the host sequence. In a quiet session these can prove
    // a fresh disabled state, while remaining uncorrelated acknowledgments.
    return feedback.valid && !(feedback.status&0x7F) &&
           (Matched(feedback,msg) || (quiet_before_send && (feedback.msg==0 || feedback.msg==0xFFF7)));
}
bool AllMatched(const std::array<Feedback,5>& states,std::uint16_t msg){
    return std::all_of(states.begin()+1,states.end(),[msg](const Feedback& s){return Matched(s,msg);});
}
std::array<UCHAR,48> Build(const std::vector<unsigned>& nodes,unsigned command,std::uint16_t msg){
    if(!msg||(command!=0xFC&&command!=0xFD))throw Error("内部指令无效");
    std::array<UCHAR,48> data{};Put16(data.data(),msg);
    // 中性槽为零刚度/零阻尼/零扭矩，仅在未选中轴已被本会话确认失能时使用。
    constexpr UCHAR neutral[10]={0,0x80,0,0x80,0,0,0,0,0,0x80};
    for(unsigned i=0;i<4;++i)std::copy_n(neutral,10,data.begin()+2+10*i);
    for(unsigned node:nodes){if(node<1||node>4)throw Error("节点无效");auto slot=data.begin()+2+10*(node-1);std::fill_n(slot,9,0xFF);slot[9]=static_cast<UCHAR>(command);}
    return data;
}
std::array<UCHAR,48> BuildHold(const std::array<std::uint16_t,5>& positions,std::uint16_t msg){
    std::array<UCHAR,48> data{};
    Put16(data.data(),msg);
    for(unsigned axis=1;axis<=4;++axis){
        auto* slot=data.data()+2+10*(axis-1);
        Put16(slot,positions[axis]);
        Put16(slot+2,0x8000);
        Put16(slot+4,kHoldKpWire);
        Put16(slot+6,kHoldKdWire);
        Put16(slot+8,0x8000);
    }
    return data;
}

const char* HoldSampleIssue(const Feedback& feedback,std::uint16_t target,double now){
    if(!feedback.valid)return "没有有效反馈";
    if(feedback.status&0x7E)return "驱动反馈有故障位";
    if(!(feedback.status&1))return "驱动反馈为失能";
    if(now-feedback.received>kHoldFreshness)return "反馈已过期";
    if(feedback.raw==0 || feedback.raw==0xFFFF)return "位置反馈达到编码边界";
    if(std::abs(feedback.torque)>kHoldTorqueBudget)return "实测力矩超出保持预算";
    const double error=SignedDecode(target,kPositionMaxRad)-SignedDecode(feedback.raw,kPositionMaxRad);
    const double damping=kWireKd*feedback.speed*kPi/180;
    if(std::abs(kWireKp*error)>kHoldTorqueBudget ||
       std::abs(kWireKp*error-damping)>kHoldTorqueBudget)return "预测力矩超出保持预算";
    return nullptr;
}

void Print(const std::array<Feedback,5>& states){
    std::cout<<"节点  使能状态  位置(度)  原始位置  速度(度/秒)  扭矩(Nm) 温度(C) 电压(V) 状态字 MSGID\n";
    for(unsigned n=1;n<=4;++n){const auto& s=states[n];std::cout<<n<<"  ";if(!s.valid){std::cout<<"未收到本轮有效反馈，位置未知\n";continue;}
        std::cout<<((s.status&1)?"使能":"失能")<<"  "<<std::fixed<<std::setprecision(3)<<s.degrees<<"  "<<s.raw<<"  "<<s.speed<<"  "<<s.torque<<"  "<<s.temperature<<"  "<<s.voltage<<"  0x"<<std::hex<<s.status<<"  0x"<<s.msg<<std::dec;
        constexpr std::array<const char*,6> faults{
            "过压","过流","过温","过速","编码器","欠压或预驱故障"};
        for(unsigned i=0;i<faults.size();++i){
            if(s.status&(1U<<(i+1)))std::cout<<" ["<<faults[i]<<"]";
        }
        std::cout<<'\n';}
}
class Channel {
public:
    explicit Channel(Options o):opt_(std::move(o)),msg_(static_cast<std::uint16_t>(std::random_device{}())){}
    ~Channel(){if(owned_){if(initialized_)stop_(41,opt_.index,0);close_(41,opt_.index);}if(lib_)dlclose(lib_);if(usb_)dlclose(usb_);for(int fd:locks_)::close(fd);}
    void Open(){
        if (shared_.OpenIfRequested(shared_lys::Role::P65,
                                    opt_.index == 0 && opt_.sdk == "/root/km3/device/vendor/lys-sdk/lib/liblyscan.so")) {
            std::cout<<"共享六叶树 ch0 CAN FD 1M/5M。启动未发送电机指令。\n";
            return;
        }
        Acquire();
        usb_=dlopen("libusb-1.0.so.0",RTLD_NOW|RTLD_GLOBAL);if(!usb_)throw Error("加载libusb失败："+std::string(dlerror()));
        lib_=dlopen(opt_.sdk.c_str(),RTLD_NOW|RTLD_LOCAL);if(!lib_)throw Error("加载六叶树SDK失败："+std::string(dlerror()));
        Load(open_,"LCAN_OpenDevice");Load(close_,"LCAN_CloseDevice");Load(init_,"LCAN_InitCANFD");Load(stop_,"LCAN_Stop");Load(tx_,"LCAN_TransmitFD");Load(rx_,"LCAN_ReceiveFD");
        const auto result=open_(41,opt_.index);
        if(result==LCAN_STATUS_ONLINE)throw Error("SDK报告已打开，不接管其他会话");
        if(result!=LCAN_STATUS_OK)throw Error("六叶树打开失败，检查USB连接和设备索引，返回值="+std::to_string(result));
        owned_=true;
        LCAN_INITFD_CONFIG cfg{};cfg.abitBaudHz=1000000;cfg.dbitBaudHz=5000000;cfg.abit_timing=0x01400106;cfg.dbit_timing=0x00800001;cfg.fdEn=1;cfg.isoEn=1;
        if(init_(41,opt_.index,0,&cfg)!=LCAN_STATUS_OK)throw Error("六叶树ch0 CAN FD初始化失败");
        initialized_=true; // 此型号InitCANFD自带启动；不重复LCAN_Start。
        std::cout<<"六叶树类型41，索引"<<opt_.index<<"，ch0 CAN FD 1M/5M。启动未发送任何电机指令。\n";
    }
    std::array<Feedback,5> Listen(double seconds){return Collect(seconds,0);}
    bool Holding() const {return hold_state_==HoldState::Active;}
    bool HoldNeedsRelease() const {return hold_state_!=HoldState::Off;}
    void PrintHold() const {
        std::cout<<(Holding()?"当前位置保持中":"保持已中断，关节当前状态需核对")<<'\n';
        Print(hold_feedback_);
    }

    bool StartHold(){
        if(opt_.readonly)throw Error("只读模式禁止当前位置保持");
        if(HoldNeedsRelease()){
            std::cout<<"已有保持操作，请先用5确认四轴失能。\n";
            return false;
        }
        conflict_=false;
        const auto background=Collect(.1,0);
        if(!running || conflict_ || std::any_of(background.begin()+1,background.end(),
            [](const Feedback& s){return s.valid;})){
            std::cout<<"总线未空闲或操作已取消，未启动当前位置保持。\n";
            return false;
        }

        const auto enable_msg=NextMsg();
        owned_feedback_.fill(Feedback{});
        Send(Build(kAllAxes,0xFC,enable_msg));
        hold_feedback_=Collect(.25,enable_msg,true);
        if(!running || conflict_){
            std::cout<<"使能后检测到总线冲突或操作已取消，未发送保持帧。\n";
            return false;
        }
        const auto now=Now();
        for(unsigned axis=1;axis<=4;++axis){
            const auto& s=hold_feedback_[axis];
            hold_targets_[axis]=s.raw;
            auto issue=HoldSampleIssue(s,s.raw,now);
            if(!issue && std::abs(s.speed*kPi/180)>.10)issue="轴未达到启动保持所需的静止条件";
            if(issue){
                Print(observed_);
                std::cout<<"节点"<<axis<<" "<<issue<<"，未发送保持帧。\n";
                return false;
            }
        }

        hold_state_=HoldState::Active;
        next_hold_=0;
        ServiceHold();
        if(!Holding())return false;
        std::cout<<"四轴当前位置保持已开始，目标为本轮编码器位置，Kp="<<kHoldKp<<"，Kd="<<kHoldKd<<"。菜单7查看反馈，5四轴失能。\n";
        Print(hold_feedback_);
        return true;
    }

    void ServiceHold(){
        if(!Holding() || !running || Now()<next_hold_)return;
        if(const auto issue=HoldFeedbackIssue();!issue.empty()){
            SuspendHold(issue);
            return;
        }
        const auto msg=NextMsg();
        next_hold_=Now()+kHoldPeriod;
        try{
            Send(BuildHold(hold_targets_,msg));
            hold_feedback_=Collect(kHoldReplyTimeout,msg);
            if(conflict_){
                SuspendHold("检测到其他控制帧或额外关节");
                return;
            }
            for(unsigned axis=1;axis<=4;++axis){
                if(Matched(hold_feedback_[axis],msg))continue;
                const auto& observed=observed_[axis];
                Print(observed_);
                const auto detail=observed.valid
                    ? "回显 MSGID "+std::to_string(observed.msg)+"，期望 "+std::to_string(msg)
                    : std::string("没有收到本轮回执");
                SuspendHold("节点"+std::to_string(axis)+" "+detail);
                return;
            }
            if(const auto issue=HoldFeedbackIssue();!issue.empty()){
                Print(observed_);
                SuspendHold(issue);
            }
        }catch(const std::exception& e){
            SuspendHold(e.what());
        }
    }

    bool Command(const std::vector<unsigned>& nodes,unsigned code){
        if(opt_.readonly)throw Error("只读模式禁止控制指令");
        if(HoldNeedsRelease()){
            if(nodes.size()!=4 || code!=0xFD){
                std::cout<<"当前位置保持已启动过，请用5确认四轴失能再切换其他操作。\n";
                return false;
            }
            hold_state_=HoldState::Suspended; // No more hold frames after explicit disable.
        }
        // 排出近期反馈，避免将历史MSGID当作新指令回执；从不发重试控制帧。
        conflict_=false;
        const auto background=Collect(.1,0);
        const bool quiet_before_send=std::none_of(background.begin()+1,background.end(),
            [](const Feedback& s){return s.valid;});
        if(!running){std::cout<<"已取消，未发送控制帧。\n";return false;}
        if(conflict_)throw Error("发现其他控制帧或额外关节，拒绝下发四轴指令");
        for(unsigned n=1;n<=4;++n)if(std::find(nodes.begin(),nodes.end(),n)==nodes.end()){
            const auto& s=owned_feedback_[n];
            if(!s.valid||Now()-s.received>opt_.freshness||(s.status&0x7F)!=0){
                std::cout<<"拒绝分组动作：本会话未收到节点"<<n<<"近期无故障的失能反馈。\n可明确选择5进行四轴失能刷新（会释放保持扭矩），或选择6四轴使能。\n";return false;}
        }
        const auto msg=NextMsg();
        // 帧发出前撤销旧授权，即使应答丢失也不把旧disabled数据当作仍有效。
        owned_feedback_.fill(Feedback{});
        if(!running){std::cout<<"已取消，未发送控制帧。\n";return false;}
        Send(Build(nodes,code,msg));
        std::cout<<"已发送一次"<<(code==0xFC?"使能":"失能（释放保持扭矩）")<<"帧，DLC48，MSGID=0x"<<std::hex<<msg<<std::dec<<"，等待匹配反馈。\n";
        const auto replies=Collect(opt_.reply_timeout,msg);
        Print(observed_);
        unsigned at_target=0;
        for(unsigned n=1;n<=4;++n){
            const bool selected=std::find(nodes.begin(),nodes.end(),n)!=nodes.end();
            const bool expected_enabled=selected&&code==0xFC;
            if(AtTarget(observed_[n],expected_enabled))++at_target;
            if(!conflict_ && DisabledForGroup(observed_[n],msg,quiet_before_send)){
                owned_feedback_[n]=observed_[n];
            }
        }
        std::cout<<"目标使能/失能状态："<<at_target<<"/4 轴符合；"
                 <<(AllMatched(replies,msg)?"四轴 MSGID 已匹配。":"四轴 MSGID 未全部回显。")<<'\n';
        if(at_target!=4)std::cout<<"请查看各轴的状态字、故障及缺失反馈；本次指令未自动重发。\n";
        if(code==0xFC)std::cout<<"本次是使能指令，持续位置保持请使用菜单8。\n";
        if(at_target==4 && nodes.size()==4 && code==0xFD)hold_state_=HoldState::Off;
        return at_target==4;
    }
private:
    std::uint16_t NextMsg(){
        do{++msg_;}while(!msg_ || msg_==0xFFF7);
        return msg_;
    }

    void Send(const std::array<UCHAR,48>& data){
        LCAN_CANFD_OBJ frame{};
        frame.id=0;
        frame.flag=LCAN_CANFD_BRS;
        frame.sendType=SEND_MODE_SINGLE;
        frame.dataLen=data.size();
        std::copy(data.begin(),data.end(),frame.data);
        if(shared_.Active())shared_.Send(frame);
        else if(tx_(41,opt_.index,0,&frame,1)!=LCAN_STATUS_OK)throw Error("发送失败，结果未知，不自动重发");
    }

    std::string HoldFeedbackIssue() const {
        const auto now=Now();
        for(unsigned axis=1;axis<=4;++axis){
            if(const auto* issue=HoldSampleIssue(hold_feedback_[axis],hold_targets_[axis],now))
                return "节点"+std::to_string(axis)+" "+issue;
        }
        return {};
    }

    void SuspendHold(const std::string& reason){
        hold_state_=HoldState::Suspended;
        std::cerr<<"保持发送已中断："<<reason<<"。末次保持状态未确认，请现场确认后用5四轴失能。\n";
    }

    template<class T>void Load(T& f,const char* name){f=reinterpret_cast<T>(dlsym(lib_,name));if(!f)throw Error(std::string("SDK缺少符号：")+name);}
    void Lock(const std::string& name,const std::string& marker={}){
        const int fd=::open(name.c_str(),O_CREAT|O_RDWR|O_CLOEXEC|O_NOFOLLOW,0600);if(fd<0)throw Error("不能打开六叶树所有权锁");locks_.push_back(fd);
        if(flock(fd,LOCK_EX|LOCK_NB))throw Error("六叶树模块已被其他程序占用，请先退出PMP/吊点/其他六叶树程序");
        struct stat st{};if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_nlink!=1)throw Error("所有权锁文件不可靠");
        if(!marker.empty()){if(st.st_size==0){if(write(fd,marker.data(),marker.size())!=static_cast<ssize_t>(marker.size()))throw Error("写锁标记失败");}
            else{char buf[128]{};const auto n=pread(fd,buf,sizeof(buf),0);if(n!=static_cast<ssize_t>(marker.size())||std::memcmp(buf,marker.data(),marker.size()))throw Error("所有权锁标记不匹配");}}
    }
    void Acquire(){
        const std::string dir="/data/km3/hwtools/lys-ownership";
        if(std::filesystem::create_directories(dir))std::filesystem::permissions(dir,std::filesystem::perms::owner_all);
        std::vector<std::filesystem::path> devices;
        for(const auto& e:std::filesystem::directory_iterator("/sys/bus/usb/devices"))if(ReadFile(e.path()/"idVendor")=="3068"&&ReadFile(e.path()/"idProduct")=="0009")devices.push_back(e.path());
        if(devices.size()!=1)throw Error("要求唯一六叶树3068:0009 USB模块，当前数量="+std::to_string(devices.size()));
        const auto d=devices[0];const auto bus=std::stoul(ReadFile(d/"busnum")),dev=std::stoul(ReadFile(d/"devnum"));
        std::ostringstream usb_path;usb_path<<"/dev/bus/usb/"<<std::setw(3)<<std::setfill('0')<<bus<<"/"<<std::setw(3)<<dev;
        struct stat target{};if(stat(usb_path.str().c_str(),&target))throw Error("USB节点已断开");
        for(const auto& p:std::filesystem::directory_iterator("/proc")){
            const auto pid=p.path().filename().string();if(pid.empty()||pid[0]<'0'||pid[0]>'9'||pid==std::to_string(getpid()))continue;
            std::error_code ec;std::filesystem::directory_iterator files(p.path()/"fd",ec);if(ec)continue;
            for(const auto& file:files){struct stat s{};if(!stat(file.path().c_str(),&s)&&S_ISCHR(s.st_mode)&&s.st_rdev==target.st_rdev)throw Error("USB模块正被进程"+pid+"使用");}
        }
        std::string topology=d.filename().string();std::replace(topology.begin(),topology.end(),'.','-');
        Lock(dir+"/usb-port-v1-bus-"+topology+".lock","km3-lys-physical-port-v1\n");
        Lock(dir+"/index-41-"+std::to_string(opt_.index)+".lock","km3-lys-ownership-v1\n");
        Lock(dir+"/pmp4010-ch1.lock");Lock(dir+"/p65max-ch0.lock");
    }
    std::array<Feedback,5> Collect(double seconds,std::uint16_t match,bool accept_special=false){
        std::array<Feedback,5> states{};observed_.fill(Feedback{});const auto end=Now()+seconds;
        while(running&&Now()<end){
            LCAN_CANFD_OBJ frames[64]{};const auto count=shared_.Active()?shared_.Receive(frames,64):rx_(41,opt_.index,0,frames,64,0);if(count>64)throw Error("SDK接收失败");
            for(unsigned i=0;i<count;++i){const auto& f=frames[i];
                if(!f.externFlag&&!f.remoteFlag&&(f.id==0||f.id==5||f.id==6)){conflict_=true;owned_feedback_.fill(Feedback{});}
                const auto s=Decode(f);if(!s.valid)continue;observed_[s.node]=s;
                if(owned_feedback_[s.node].valid&&((s.status&0x7F)!=0))owned_feedback_[s.node]=Feedback{};
                if(!match || Matched(s,match) || (accept_special && (s.msg==0 || s.msg==0xFFF7)))states[s.node]=s;
            }
            if(match && (accept_special
                ? std::all_of(states.begin()+1,states.end(),[](const Feedback& s){return s.valid;})
                : AllMatched(states,match)))break;
            poll(nullptr,0,2);
        }
        return states;
    }
    shared_lys::Client shared_;
    Options opt_;void* usb_=nullptr;void* lib_=nullptr;bool owned_=false,initialized_=false,conflict_=false;
    std::uint16_t msg_;
    HoldState hold_state_=HoldState::Off;
    double next_hold_=0;
    std::array<std::uint16_t,5> hold_targets_{};
    std::vector<int> locks_;
    std::array<Feedback,5> owned_feedback_{},observed_{},hold_feedback_{};
    decltype(&LCAN_OpenDevice)open_=nullptr;decltype(&LCAN_CloseDevice)close_=nullptr;decltype(&LCAN_InitCANFD)init_=nullptr;decltype(&LCAN_Stop)stop_=nullptr;decltype(&LCAN_TransmitFD)tx_=nullptr;decltype(&LCAN_ReceiveFD)rx_=nullptr;
};
void Menu(){std::cout<<"\n1 前机身失能  2 前机身使能\n3 后机身失能  4 后机身使能\n5 四轴全部失能（释放保持扭矩）  6 四轴全部使能\n7 读取状态  8 四轴使能并保持当前位置  0 退出（不改电机状态）\n分组1..4要求未选中轴有近期本会话失能反馈；读状态无反馈不能判定离线。\n请输入："<<std::flush;}
bool Line(std::string& line,Channel& channel){
    line.clear();
    while(running){
        pollfd p{STDIN_FILENO,POLLIN,0};
        const int n=poll(&p,1,channel.Holding()?10:100);
        if(n<0){if(errno==EINTR)continue;throw Error("菜单输入失败");}
        if(!n){channel.ServiceHold();continue;}
        if(p.revents&(POLLIN|POLLHUP)){
            char c;
            const auto got=read(STDIN_FILENO,&c,1);
            if(got==0)return false;
            if(got<0){if(errno==EINTR)continue;throw Error("菜单读取失败");}
            if(c=='\n')return true;
            if(c!='\r'){if(line.size()>128)throw Error("输入过长");line+=c;}
        }
    }
    return false;
}
int SelfTest(){
    const auto data=Build({1,2,3,4},0xFD,0x1234);if(data.size()!=48||data[0]!=0x34||data[1]!=0x12)throw Error("48字节帧头自检失败");
    for(unsigned i=0;i<4;++i){for(unsigned j=0;j<9;++j)if(data[2+i*10+j]!=0xFF)throw Error("失能黄金槽错误");if(data[11+i*10]!=0xFD)throw Error("失能指令码错误");}
    for(unsigned i=42;i<48;++i)if(data[i])throw Error("FD填充错误");
    if(SignedDecode(0x8000,12.5)!=0||SignedDecode(0,12.5)!=-12.5||SignedDecode(0xFFFF,12.5)!=12.5)throw Error("角度端点错误");
    LCAN_CANFD_OBJ f{};f.id=3;f.dataLen=12;const UCHAR reply[12]={0x34,0x12,0,0x80,0,0x80,0,0x80,65,1,48,0};std::copy_n(reply,12,f.data);
    if(!Matched(Decode(f),0x1234)||Matched(Decode(f),1)||Decode(f).degrees!=0||Decode(f).temperature!=25)throw Error("反馈/MSGID自检失败");
    f.externFlag=1;if(Decode(f).valid)throw Error("扩展帧误收");f.externFlag=0;f.dataLen=11;if(Decode(f).valid)throw Error("短帧误收");f.dataLen=12;f.id=5;if(Decode(f).valid)throw Error("额外节点误收");
    f.id=3;std::copy_n(reply,12,f.data);
    auto status=Decode(f);status.msg=0;
    if(!AtTarget(status,true)||AtTarget(status,false)||Matched(status,0x1234))
        throw Error("零MSGID使能状态自检失败");
    status.status=0;
    if(!AtTarget(status,false)||!DisabledForGroup(status,0x1234,true)||DisabledForGroup(status,0x1234,false))
        throw Error("零MSGID失能状态自检失败");
    status.status=4;
    if(AtTarget(status,true)||DisabledForGroup(status,0x1234,true))
        throw Error("故障状态误判");
    const std::array<std::uint16_t,5> positions{0,32393,32872,33117,31786};
    const auto hold=BuildHold(positions,0x9876);
    if(U16(hold.data())!=0x9876)throw Error("保持帧头错误");
    for(unsigned axis=1;axis<=4;++axis){
        const auto* slot=hold.data()+2+10*(axis-1);
        if(U16(slot)!=positions[axis]||U16(slot+2)!=0x8000||U16(slot+4)!=13107||
           U16(slot+6)!=13107||U16(slot+8)!=0x8000)throw Error("保持编码错误");
    }
    status.status=1;status.received=1;status.torque=0;status.speed=0;
    if(HoldSampleIssue(status,status.raw,1.01) || !HoldSampleIssue(status,status.raw,1.11) ||
       !HoldSampleIssue(status,0xFA00,1.01))throw Error("保持反馈保护自检失败");
    std::cout<<"自检通过：48字节帧、12字节反馈、零MSGID状态、当前位置保持编码与反馈门限。\n";return 0;
}
double Number(const std::string& s){std::size_t used=0;const auto n=std::stod(s,&used);if(used!=s.size()||!std::isfinite(n))throw Error("数值无效");return n;}
void Help(){std::cout<<"P65MAX-S四轴测试，默认六叶树类型41/index0/ch0，FD 1M/5M。\n"
    <<"菜单1/2前失能/使能，3/4后失能/使能，5/6全部失能/使能，7读取，8四轴使能并保持当前位置，0退出。\n"
    <<"--read-only --duration 秒：仅被动读取，启动和退出均无控制帧，无反馈不等于离线。\n"
    <<"--index N或--index=N（0..63） --reply-timeout 秒（默认1.5） --freshness 秒（默认5）\n"
    <<"--sdk PATH（动态库测试/诊断） --selftest（纯离线） --help\n"
    <<"主动获取反馈依赖明确使能/失能操作；失能会释放保持扭矩，不冒充只读查询。\n"
    <<"同一只USB-CAN不能同时运行PMP、吊点或其他SDK程序；本程序遇占用即拒绝。\n";}
} // namespace
int main(int argc,char** argv){
    std::cout<<std::unitbuf;
    try{Options o;for(int i=1;i<argc;++i){std::string key=argv[i];if(key=="--help"||key=="-h"){Help();return 0;}if(key=="--selftest")return SelfTest();if(key=="--read-only"){o.readonly=true;continue;}
            std::string val;if(key.rfind("--index=",0)==0){val=key.substr(8);key="--index";}else{if(i+1>=argc)throw Error("参数缺少数值");val=argv[++i];}
            if(key=="--sdk"){o.sdk=val;continue;}const auto n=Number(val);if(key=="--index"){if(n<0||n>63||std::floor(n)!=n)throw Error("设备索引须为0..63");o.index=static_cast<unsigned>(n);}
            else{if(n<=0||n>300)throw Error("时限须大于0且不超过300秒");if(key=="--duration")o.duration=n;else if(key=="--reply-timeout")o.reply_timeout=n;else if(key=="--freshness")o.freshness=n;else throw Error("未知参数："+key);}}
        struct sigaction sa{};sa.sa_handler=Signal;sigemptyset(&sa.sa_mask);sigaction(SIGINT,&sa,nullptr);sigaction(SIGTERM,&sa,nullptr);sigaction(SIGHUP,&sa,nullptr);
        Channel ch(o);ch.Open();
        if(o.readonly){const auto states=ch.Listen(o.duration);Print(states);const bool any=std::any_of(states.begin()+1,states.end(),[](const Feedback& s){return s.valid;});if(!any)std::cout<<"监听期间没有有效反馈，位置未知；没有发送使能或失能帧。\n";return any?0:2;}
        bool failed=false;
        while(running){
            Menu();
            std::string line;
            if(!Line(line,ch))break;
            std::istringstream in(line);
            int choice;
            std::string extra;
            if(!(in>>choice)||(in>>extra)||choice<0||choice>8){
                std::cout<<"请输入0..8的菜单数字。\n";
                continue;
            }
            if(choice==0){
                if(!ch.HoldNeedsRelease())break;
                std::cout<<"保持操作尚未确认释放，先用5确认四轴失能。\n";
                continue;
            }
            if(choice==7){
                if(ch.HoldNeedsRelease())ch.PrintHold();
                else Print(ch.Listen(o.duration));
                continue;
            }
            if(choice==8){
                if(!ch.StartHold())failed=true;
                continue;
            }
            std::vector<unsigned> nodes;
            if(choice<=2)nodes={1,2};
            else if(choice<=4)nodes={3,4};
            else nodes=kAllAxes;
            const auto command=(choice==2||choice==4||choice==6)?0xFCU:0xFDU;
            if(!ch.Command(nodes,command))failed=true;
        }
        if(ch.HoldNeedsRelease())std::cerr<<"程序退出，保持释放未确认，请现场确认关节状态。\n";
        return failed?1:0;
    }catch(const std::exception& e){std::cerr<<"错误："<<e.what()<<'\n';return 1;}
}
