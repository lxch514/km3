// IM57EC20 单步吊点测试。支持配置毫米换算及手动设置当前点为驱动零点。
// 编译: g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -I/root/km3/device/vendor/lys-sdk/include im57ec20_step_test.cpp -ldl -o im57ec20_step_test
// 六叶树 USBCANFD-2 类型41，设备索引0，SDK通道1，经典CAN 1Mbps，节点5。
// 对象/握手依据 km3 im57ec20.cpp；USB配置依据 lys_can_device.cpp 与 lyscan.h。
// 仅在手动归零成功后保存运动参数。不重发动作边沿或自动复位故障。
//./im57ec20_step_test
//./im57ec20_step_test --step 2000 --away-sign -1

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <deque>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <linux/can.h>
#include <poll.h>
#include <optional>
#include <string_view>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <fcntl.h>
#include <unistd.h>
#include <vector>
#include "lyscan.h"
#include "shared_lys_client.hpp"
#include "km3_travel_limits.hpp"

namespace {
using Clock=std::chrono::steady_clock;
double Now(){return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();}
struct Error:std::runtime_error{using std::runtime_error::runtime_error;};
struct Interrupted{};
struct MoveRejected:Error{using Error::Error;};
volatile std::sig_atomic_t signal_stop=0;
bool stop_requested=false,quit_requested=false,busy=false;
std::string input;
bool input_overflow=false;
void Signal(int){signal_stop=1;}
std::string Hex(std::uint64_t n,int width=4){std::ostringstream s;s<<"0x"<<std::hex<<std::uppercase<<std::setw(width)<<std::setfill('0')<<n;return s.str();}
struct Options{
    unsigned index=0,channel=1,node=5;std::int32_t step=1000;int away_sign=-1;
    std::uint32_t velocity=0,accel=0,decel=0,tolerance=50,speed_tolerance=10;
    double timeout=30,sdo_timeout=.3,stop_timeout=3,poll=.1;
    double counts_per_mm=0,mm_per_motor_rev=0;
    std::optional<std::int32_t> min_position,max_position;
    std::uint32_t max_velocity=0;
    std::string sdk="/root/km3/device/vendor/lys-sdk/lib/liblyscan.so",test_socket;
    std::string log_file="/root/test/docs/IM57EC20吊点测试记录.txt";
};
double Number(const std::string& s){std::size_t used=0;const auto n=std::stod(s,&used);if(used!=s.size()||!std::isfinite(n))throw Error("参数须为有限数值");return n;}
bool ApplyMotionOption(Options& opt,const std::string& key,double value){
    if(key=="--counts-per-mm"){
        if(value<=0)throw Error("每毫米计数须大于0");
        opt.counts_per_mm=value;
    }else if(key=="--mm-per-motor-rev"){
        if(value<=0)throw Error("电机每转的吊点位移须大于0 mm");
        opt.mm_per_motor_rev=value;
    }else if(key=="--position-min-counts"||key=="--position-max-counts"){
        if(std::floor(value)!=value||value<INT32_MIN||value>INT32_MAX)
            throw Error("位置边界须为有符号32位整数");
        (key=="--position-min-counts"?opt.min_position:opt.max_position)=static_cast<std::int32_t>(value);
    }else if(key=="--max-velocity"){
        if(std::floor(value)!=value||value<=0||value>UINT32_MAX)
            throw Error("速度上限须为正32位整数");
        opt.max_velocity=static_cast<std::uint32_t>(value);
    }else return false;
    return true;
}

void LoadMotionConfig(Options& opt){
    const std::string path="/etc/km3/im57-test-motion.conf";
    if(!std::filesystem::exists(path))return;
    std::ifstream file(path);
    if(!file)throw Error("无法读取 "+path);
    for(std::string line;std::getline(file,line);){
        const auto comment=line.find('#');
        if(comment!=std::string::npos)line.erase(comment);
        std::istringstream fields(line);
        std::string key,value,extra;
        if(!(fields>>key))continue;
        if(!(fields>>value)||(fields>>extra)||!ApplyMotionOption(opt,"--"+key,Number(value)))
            throw Error("吊点运动配置无效: "+key);
    }
}

struct Motion {
    int direction;
    std::int32_t counts;
    std::optional<double> distance_mm;
    std::optional<std::uint32_t> velocity;
};
std::optional<Motion> pending_motion;
std::optional<std::string> pending_home;
std::string pending_readback;

// Node 5 field trace: target 15033294 settled at -956706, one 15990000-count wrap.
constexpr std::int64_t kFeedbackPeriod=15990000;
std::int64_t PositionDelta(std::int64_t a,std::int64_t b){
    auto d=(a-b)%kFeedbackPeriod;
    if(d>kFeedbackPeriod/2)d-=kFeedbackPeriod;
    if(d<-kFeedbackPeriod/2)d+=kFeedbackPeriod;
    return d;
}

void Acknowledge(const std::string& request, const char* state, const char* message) {
    if(!request.empty())std::cout<<"IM57_ACK "<<request<<' '<<state<<'\n';
    if(message && *message)std::cout<<message<<'\n';
}

bool ValidRequestToken(std::string_view token) {
    return token.size()==16 && token.find_first_not_of("0123456789abcdef")==std::string_view::npos;
}

void HomeReply(const std::string& token, bool ok, const std::string& detail) {
    if(!token.empty())std::cout<<"IM57_ZERO "<<token<<(ok?" ok ":" error ")<<detail<<'\n';
    km3_travel::LimitNotice(detail);
}

void ParseInput(const Options& opt) {
    std::istringstream words(input);
    std::string first,request;
    if(!(words>>first))return;
    if(first[0]=='@'){
        request=first.substr(1);
        if(!ValidRequestToken(request)||!(words>>first)){
            Acknowledge({},"invalid","请求格式无效。");
            return;
        }
    }
    std::vector<std::string> args;
    for(std::string item;words>>item;)args.push_back(std::move(item));
    if((first=="0"||first=="3")&&args.empty()){
        stop_requested=true;
        quit_requested=quit_requested||first=="0";
        pending_motion.reset();
        Acknowledge(request,"stop","已收到停止请求，等待停止核对。");
        return;
    }
    if(first=="read-state" && args.size()==1 && request.empty()){
        const auto token=km3_travel::ReadbackToken(first+" "+args[0]);
        if(token.empty())return;
        if(busy||pending_motion||pending_home||stop_requested||quit_requested||signal_stop||!pending_readback.empty())
            km3_travel::ReadbackReply(token,false,"吊点正在处理动作，请停稳后回读");
        else pending_readback=token;
        return;
    }
    if(first=="hardware-zero" && request.empty()){
        if(!args.empty() && (args.size()!=1 || !ValidRequestToken(args[0]))){
            km3_travel::LimitNotice("硬件归零请求格式无效");
            return;
        }
        const auto token=args.empty()?std::string{}:args[0];
        if(busy||pending_motion||pending_home||stop_requested||quit_requested||signal_stop||!pending_readback.empty())
            HomeReply(token,false,"吊点正在处理动作，归零未执行");
        else pending_home=token;
        return;
    }
    if(first!="1"&&first!="2"){
        Acknowledge(request,"invalid","输入无效：1/2 [距离mm 或 --distance-counts 计数] [--velocity 原始值]，3停，0退出。");
        return;
    }
    if(busy||pending_motion||pending_home||stop_requested||quit_requested||signal_stop||!pending_readback.empty()){
        Acknowledge(request,"busy","吊点正在动作或停止，本次命令未受理。");
        return;
    }
    Motion command{first=="1"?1:2,opt.step,std::nullopt,std::nullopt};
    std::size_t i=0;
    try {
        if(i<args.size()&&args[i]=="--distance-counts"){
            if(i+1>=args.size())throw MoveRejected("缺少距离计数。");
            const auto value=Number(args[i+1]);
            if(value<1||value!=std::floor(value)||value>INT32_MAX)
                throw MoveRejected("距离计数须为正32位整数。");
            command.counts=static_cast<std::int32_t>(value);
            i+=2;
        }else if(i<args.size()&&args[i]!="--velocity"){
            if(!opt.counts_per_mm){Acknowledge(request,"uncalibrated","未配置吊点每圈位移，不能从毫米换算到电机脉冲。");return;}
            const auto mm=Number(args[i++]);
            const auto raw=mm*opt.counts_per_mm;
            if(mm<=0||!std::isfinite(raw)||raw<0.5||raw>INT32_MAX)
                throw MoveRejected("距离换算超出可用计数范围。");
            command.distance_mm=mm;
            command.counts=static_cast<std::int32_t>(std::llround(raw));
        }
        if(i<args.size()){
            if(args[i]!="--velocity"||i+2!=args.size())throw MoveRejected("速度格式为 --velocity 正整数。");
            const auto value=Number(args[i+1]);
            if(value<=0||value!=std::floor(value)||value>UINT32_MAX||
               (opt.max_velocity&&value>opt.max_velocity)){
                Acknowledge(request,"velocity_limit","速度须为正整数且不得超过允许范围。");
                return;
            }
            command.velocity=static_cast<std::uint32_t>(value);
        }
    }catch(const std::exception&){
        Acknowledge(request,"invalid","距离或速度无效，未受理。");
        return;
    }
    pending_motion=command;
    Acknowledge(request,"accepted","");
}

void Input(const Options& opt){
    pollfd p{STDIN_FILENO,POLLIN,0};
    while(poll(&p,1,0)>0&&(p.revents&(POLLIN|POLLHUP))){
        char ch;
        const auto n=read(STDIN_FILENO,&ch,1);
        if(n==0){quit_requested=stop_requested=true;pending_motion.reset();break;}
        if(n<0){if(errno==EINTR)continue;throw Error("读取菜单输入失败");}
        if(ch=='\n'){
            if(!input_overflow)ParseInput(opt);
            input.clear();
            input_overflow=false;
        }else if(ch!='\r'&&!input_overflow){
            if(input.size()<128)input+=ch;
            else {input_overflow=true;stop_requested=true;pending_motion.reset();}
        }
        p.revents=0;
    }
    if(signal_stop){quit_requested=stop_requested=true;pending_motion.reset();}
}
class Log{
public:
    void Open(const std::string& path){auto parent=std::filesystem::path(path).parent_path();if(!parent.empty())std::filesystem::create_directories(parent);file_.open(path,std::ios::app);if(!file_)throw Error("不能打开中文追加日志："+path);std::cout<<"中文日志："<<path<<'\n';}
    void Write(const std::string& text){const auto t=std::time(nullptr);std::tm tm{};localtime_r(&t,&tm);char stamp[40];std::strftime(stamp,sizeof(stamp),"%Y-%m-%d %H:%M:%S",&tm);const auto line=std::string(stamp)+" "+text+"\n";file_<<line;file_.flush();if(!file_)throw Error("日志写入失败");std::cout<<line;}
private:std::ofstream file_;
};
can_frame Frame(unsigned id,std::initializer_list<unsigned char> bytes){can_frame f{};f.can_id=id;f.can_dlc=static_cast<unsigned char>(bytes.size());std::copy(bytes.begin(),bytes.end(),f.data);return f;}
std::uint32_t U32(const unsigned char* p){return std::uint32_t(p[0])|(std::uint32_t(p[1])<<8)|(std::uint32_t(p[2])<<16)|(std::uint32_t(p[3])<<24);}
std::int32_t Signed(std::uint32_t v){return static_cast<std::int32_t>(v<=2147483647U?std::int64_t(v):std::int64_t(v)-4294967296LL);}
class Bus{
public:
    explicit Bus(const Options& opt):opt_(opt){}
    ~Bus(){
        if(owned_){if(started_)stop_(41,opt_.index,opt_.channel);close_(41,opt_.index);}
        if(fd_>=0)::close(fd_);
        if(!local_.empty())unlink(local_.c_str());
        if(lib_)dlclose(lib_);
        if(usb_)dlclose(usb_);
        for(int lock:locks_)::close(lock);
    }
    void Open(){
        if(!opt_.test_socket.empty()){
            if(opt_.test_socket.size()>=sizeof(remote_.sun_path))throw Error("测试套接字路径过长");
            fd_=socket(AF_UNIX,SOCK_DGRAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);remote_.sun_family=AF_UNIX;std::strcpy(remote_.sun_path,opt_.test_socket.c_str());
            sockaddr_un local{};local.sun_family=AF_UNIX;local_="/tmp/im57_"+std::to_string(getpid())+".sock";std::strcpy(local.sun_path,local_.c_str());
            if(fd_<0||bind(fd_,reinterpret_cast<sockaddr*>(&local),sizeof(local))<0)throw Error("测试套接字打开失败");
            return;
        }
        if (shared_.OpenIfRequested(shared_lys::Role::Im57,
                                    opt_.index == 0 && opt_.channel == 1 && opt_.node == 5 &&
                                    opt_.sdk == "/root/km3/device/vendor/lys-sdk/lib/liblyscan.so")) return;
        const std::string directory="/data/km3/hwtools/lys-ownership";
        if(std::filesystem::create_directories(directory))std::filesystem::permissions(directory,std::filesystem::perms::owner_all,std::filesystem::perm_options::replace);
        Lock(directory+"/index-41-"+std::to_string(opt_.index)+".lock",true);
        // 与已存在PMP测试程序互斥。SDK Open可能影响整个模块，不能与其他六叶树控制程序同时运行。
        Lock(directory+"/pmp4010-ch1.lock",false);
        usb_=dlopen("libusb-1.0.so.0",RTLD_NOW|RTLD_GLOBAL);if(!usb_)throw Error("加载libusb失败："+std::string(dlerror()));
        lib_=dlopen(opt_.sdk.c_str(),RTLD_NOW|RTLD_LOCAL);if(!lib_)throw Error("加载六叶树SDK失败："+std::string(dlerror()));
        Load(open_,"LCAN_OpenDevice");Load(close_,"LCAN_CloseDevice");Load(init_,"LCAN_InitCANFD");Load(start_,"LCAN_Start");Load(stop_,"LCAN_Stop");Load(tx_,"LCAN_Transmit");Load(rx_,"LCAN_Receive");
        const auto result=open_(41,opt_.index);
        if(result==LCAN_STATUS_ONLINE)throw Error("SDK报告设备已被打开；不接管、不关闭其他会话");
        if(result!=LCAN_STATUS_OK)throw Error("六叶树设备打开失败："+std::to_string(result)+"，请检查USB连接与设备索引；lsusb应能看到3068:0009");
        owned_=true;LCAN_INITFD_CONFIG config{};config.abitBaudHz=1000000;config.dbitBaudHz=5000000;config.abit_timing=0x01400106;config.dbit_timing=0x00800001;config.fdEn=0;config.isoEn=1;
        if(init_(41,opt_.index,opt_.channel,&config)!=LCAN_STATUS_OK)throw Error("六叶树经典CAN初始化失败");
        if(start_(41,opt_.index,opt_.channel)!=LCAN_STATUS_OK)throw Error("六叶树通道启动失败");
        started_=true;
    }
    void Send(const can_frame& f){
        if(fd_>=0){if(sendto(fd_,&f,sizeof(f),0,reinterpret_cast<sockaddr*>(&remote_),sizeof(remote_))!=sizeof(f))throw Error("测试总线发送失败");return;}
        LCAN_CAN_OBJ raw{};raw.id=f.can_id;raw.sendType=SEND_MODE_SINGLE;raw.dataLen=f.can_dlc;std::copy_n(f.data,f.can_dlc,raw.data);
        if (shared_.Active()) shared_.Send(raw);
        else if(tx_(41,opt_.index,opt_.channel,&raw,1)!=LCAN_STATUS_OK)throw Error("六叶树CAN发送失败");
    }
    bool Receive(can_frame& f){
        if(fd_>=0){const auto n=recv(fd_,&f,sizeof(f),MSG_DONTWAIT);if(n<0&&(errno==EAGAIN||errno==EWOULDBLOCK))return false;if(n!=sizeof(f))throw Error("测试帧长度错误");return true;}
        LCAN_CAN_OBJ raw{};
        const auto count=shared_.Active()?static_cast<unsigned>(shared_.Receive(raw)):rx_(41,opt_.index,opt_.channel,&raw,1,0);
        if(count==0)return false;
        if(count!=1)throw Error("六叶树CAN接收失败");
        if(raw.externFlag||raw.remoteFlag||raw.dataLen>8)return false;
        f={};f.can_id=raw.id;f.can_dlc=raw.dataLen;std::copy_n(raw.data,raw.dataLen,f.data);return true;
    }
private:
    void Lock(const std::string& path,bool marker){
        const int fd=open(path.c_str(),O_CREAT|O_RDWR|O_CLOEXEC|O_NOFOLLOW,0600);if(fd<0)throw Error("不能打开USB所有权锁");locks_.push_back(fd);
        if(flock(fd,LOCK_EX|LOCK_NB)<0)throw Error("六叶树设备正被其他程序占用，请先退出相关程序");
        if(marker){struct stat st{};if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)||st.st_nlink!=1)throw Error("USB锁文件不可靠");
            const std::string expected="km3-lys-ownership-v1\n";if(st.st_size==0){if(write(fd,expected.data(),expected.size())!=static_cast<ssize_t>(expected.size()))throw Error("写USB锁标记失败");}
            else{char data[64]{};auto n=pread(fd,data,sizeof(data),0);if(n!=static_cast<ssize_t>(expected.size())||std::memcmp(data,expected.data(),expected.size()))throw Error("USB锁标记不匹配");}}
    }
    template<class T>void Load(T& target,const char* name){target=reinterpret_cast<T>(dlsym(lib_,name));if(!target)throw Error(std::string("SDK缺少符号：")+name);}
    shared_lys::Client shared_;
    Options opt_;int fd_=-1;std::string local_;sockaddr_un remote_{};std::vector<int> locks_;void* usb_=nullptr;void* lib_=nullptr;bool owned_=false,started_=false;
    decltype(&LCAN_OpenDevice)open_=nullptr;decltype(&LCAN_CloseDevice)close_=nullptr;decltype(&LCAN_InitCANFD)init_=nullptr;decltype(&LCAN_Start)start_=nullptr;decltype(&LCAN_Stop)stop_=nullptr;decltype(&LCAN_Transmit)tx_=nullptr;decltype(&LCAN_Receive)rx_=nullptr;
};
struct Sample{std::uint16_t status=0;std::int32_t position=0,speed=0;};
class App{
public:
    App(const Options& opt,Log& log):opt_(opt),log_(log),bus_(opt){}
    int Run(){
        bus_.Open();
        try{
            LogText("新会话，进程="+std::to_string(getpid())+"，六叶树类型41/设备索引"+std::to_string(opt_.index)+"/SDK通道"+std::to_string(opt_.channel)+"，经典CAN=1Mbps，节点="+Hex(opt_.node,2)+"，每步="+std::to_string(opt_.step)+"原始计数");
            const auto vendor=Upload(0x1018,1,4),product=Upload(0x1018,2,4);
            LogText("身份：厂商="+Hex(vendor)+"，产品="+Hex(product));
            if(vendor!=0x04CD||product!=0x5AB9)throw Error("身份与IM57EC20驱动证据不一致，拒绝动作");
            if(opt_.mm_per_motor_rev>0){
                const auto pulses_per_rev=Upload(0x2001,0,4);
                opt_.counts_per_mm=pulses_per_rev/opt_.mm_per_motor_rev;
                if(!pulses_per_rev||!std::isfinite(opt_.counts_per_mm)||opt_.counts_per_mm<=0)
                    throw Error("驱动每转计数无效，无法换算毫米");
                LogText("毫米换算：每圈 "+std::to_string(pulses_per_rev)+" 脉冲，吊点每圈 "+
                        std::to_string(opt_.mm_per_motor_rev)+" mm，每毫米 "+
                        std::to_string(opt_.counts_per_mm)+" 脉冲。");
            }
            profile_velocity_=Upload(0x6081,0,4);
            std::cout<<"IM57_STATE ready\n";
            Menu();
            while(!quit_requested&&!signal_stop){
                Input(opt_);
                if(stop_requested){
                    if(pending_home){
                        HomeReply(*pending_home,false,"硬件归零请求已由停止指令取消");
                        pending_home.reset();
                    }
                    if(touched_&&!Stop("菜单停止"))return 1;
                    stop_requested=false;
                    pending_motion.reset();
                    if(!quit_requested){std::cout<<"IM57_STATE stopped\n";Menu();}
                }
                if(quit_requested||signal_stop)break;
                if(!pending_readback.empty()){
                    const auto token=std::move(pending_readback);
                    pending_readback.clear();
                    busy=true;
                    try{Readback(token);}
                    catch(const std::exception& e){km3_travel::ReadbackReply(token,false,e.what());}
                    catch(const Interrupted&){km3_travel::ReadbackReply(token,false,"回读已取消");}
                    busy=false;
                }
                if(pending_home){
                    const auto token=std::move(*pending_home);
                    pending_home.reset();
                    busy=true;
                    try{
                        const auto detail=HardwareZero();
                        SafeLog(detail);
                        HomeReply(token,true,detail);
                    }catch(const std::invalid_argument& e){
                        HomeReply(token,false,e.what());
                    }catch(const Interrupted&){
                        HomeReply(token,false,"硬件归零已中断，等待停止核对");
                    }catch(const std::exception& e){
                        HomeReply(token,false,e.what());
                        throw;
                    }
                    busy=false;
                    if(!quit_requested&&!signal_stop)Menu();
                }
                if(pending_motion){
                    const Motion command=*pending_motion;
                    pending_motion.reset();
                    busy=true;
                    std::cout<<"IM57_STATE moving\n";
                    try{Step(command);}
                    catch(const MoveRejected& e){LogText(std::string("动作拒绝：")+e.what());std::cout<<"IM57_STATE rejected\n";}
                    catch(const Interrupted&){
                        pending_motion.reset();
                        if(touched_&&!Stop("中断定位"))return 1;
                        stop_requested=false;
                        std::cout<<"IM57_STATE stopped\n";
                    }
                    busy=false;
                    if(!quit_requested&&!signal_stop)Menu();
                }
                if (travel_.Enabled() && Now() >= next_travel_) SampleTravel();
                poll(nullptr,0,10);
            }
            return !touched_||Stop("退出停止")?0:1;
        }catch(const Interrupted&){return !touched_||Stop("初始化中断")?0:1;}
        catch(const std::exception& e){std::cout<<"IM57_STATE fault\n";std::cerr<<"故障："<<e.what()<<'\n';SafeLog("故障："+std::string(e.what())+"，本会话禁止后续动作");if(touched_)Stop("异常停止");return 1;}
    }
private:
    void Check(){Input(opt_);if(stop_requested||quit_requested||signal_stop)throw Interrupted{};}
    void LogText(const std::string& s){log_.Write(s);}
    void SafeLog(const std::string& s)noexcept{try{LogText(s);}catch(...){std::cerr<<s<<'\n';}}
    void Observe(const can_frame& f,bool stopping,bool travel_only){
        std::string event;
        if(f.can_id==0x80+opt_.node&&f.can_dlc>=2&&(f.data[0]||f.data[1]))
            event="收到EMCY="+Hex(f.data[0]|unsigned(f.data[1])<<8);
        if(f.can_id==0x700+opt_.node&&f.can_dlc==1&&f.data[0]==0){
            travel_.NewReference(1);
            if(touched_)event="节点重新启动，锁止动作";
        }
        if(event.empty()||stopping)return;
        if(!travel_only)throw Error(event);
        if(travel_drive_event_.empty())travel_drive_event_=event;
    }
    void SampleTravel(){
        next_travel_=Now()+.75;
        try{
            PublishTravel(Signed(U32(Exchange(0x6064,0,4,false,0,false,true).data+4)));
        }catch(const Interrupted&){} // The main loop handles the requested stop.
        catch(const std::exception&){travel_.NewReference(1);}
    }
    void PublishTravel(std::int32_t position) const {
        if(opt_.counts_per_mm>0)travel_.Publish(1,PositionDelta(position,0),opt_.away_sign/opt_.counts_per_mm);
    }
    can_frame Exchange(std::uint16_t index,unsigned sub,unsigned width,bool download,std::uint32_t value,bool stopping=false,bool travel_only=false){
        if(!stopping){
            Check();
            if(!travel_only&&!travel_drive_event_.empty())throw Error(travel_drive_event_);
            can_frame old{};for(unsigned n=0;n<4096&&bus_.Receive(old);++n)Observe(old,false,travel_only);
        }
        auto f=Frame(0x600+opt_.node,{static_cast<unsigned char>(download?(width==1?0x2F:width==2?0x2B:0x23):0x40),static_cast<unsigned char>(index),static_cast<unsigned char>(index>>8),static_cast<unsigned char>(sub),0,0,0,0});
        if(download)for(unsigned i=0;i<width;++i)f.data[4+i]=static_cast<unsigned char>(value>>(8*i));
        // STOP必须先发帧，不能被日志异常阻挡。
        if(stopping)bus_.Send(f);
        const auto message=std::string(download?"SDO写 ":"SDO读 ")+Hex(index)+":"+std::to_string(sub)+(download?"，值="+Hex(value,8):"");
        if(stopping)SafeLog(message);else{if(!travel_only)LogText(message);Check();bus_.Send(f);}
        const auto deadline=Now()+opt_.sdo_timeout;
        while(Now()<deadline){
            if(!stopping)Check();
            can_frame r{};if(!bus_.Receive(r)){poll(nullptr,0,2);continue;}Observe(r,stopping,travel_only);
            if(r.can_id!=0x580+opt_.node)continue;
            if(r.can_dlc!=8||r.data[1]!=f.data[1]||r.data[2]!=f.data[2]||r.data[3]!=sub){if(stopping)continue;throw Error("SDO索引、子索引或长度不匹配，禁止继续运动");}
            if(r.data[0]==0x80)throw Error("SDO abort "+Hex(U32(r.data+4),8)+" 对象"+Hex(index));
            const auto expected=download?0x60:(width==1?0x4F:width==2?0x4B:0x43);
            if(r.data[0]!=expected)throw Error("SDO应答命令或宽度错误："+Hex(index));
            const auto result=U32(r.data+4);if(stopping)SafeLog("SDO应答 "+Hex(index)+"，值="+Hex(result,8));else if(!travel_only)LogText("SDO应答 "+Hex(index)+"，值="+Hex(result,8));return r;
        }
        throw Error("SDO应答超时："+Hex(index)+"；不重发运动边沿");
    }
    std::uint32_t Upload(std::uint16_t i,unsigned sub,unsigned width,bool stop=false){auto r=Exchange(i,sub,width,false,0,stop);const auto v=U32(r.data+4);return width==1?v&255:width==2?v&65535:v;}
    void Download(std::uint16_t i,unsigned width,std::uint32_t value,bool stopping=false){Exchange(i,0,width,true,value,stopping);}
    Sample Read(bool stopping=false){Sample s;s.status=static_cast<std::uint16_t>(Upload(0x6041,0,2,stopping));s.position=Signed(Upload(0x6064,0,4,stopping));s.speed=Signed(Upload(0x606C,0,4,stopping));if(!stopping){const auto fault=Upload(0x603F,0,2);if((s.status&8)||fault)throw Error("驱动故障，状态="+Hex(s.status)+" 故障码="+Hex(fault));}PublishTravel(s.position);return s;}
    template<class Predicate>void WaitStatus(Predicate accepts,const std::string& name){
        const auto end=Now()+std::min(5.0,opt_.timeout);
        while(Now()<end){Check();const auto status=Upload(0x6041,0,2);if(status&8)throw Error("驱动故障，无法"+name);if(accepts(status))return;poll(nullptr,0,10);}throw Error(name+"未确认");
    }
    void Control(unsigned value){touched_=true;Download(0x6040,2,value);}
    std::string SavedZeroIdentity(){
        const auto serial=Upload(0x1018,4,4);
        return std::to_string(opt_.index)+" "+std::to_string(opt_.channel)+" "+
               std::to_string(opt_.node)+" "+std::to_string(serial);
    }
    void SyncLimitDirectory(){
        const auto directory=km3_travel::LimitDirectory();
        const int fd=::open(directory.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC);
        if(fd<0)throw Error("无法打开吊点零点记录目录");
        const int synced=::fsync(fd);
        ::close(fd);
        if(synced<0)throw Error("无法同步吊点零点记录目录");
    }
    void SaveDriveMotionParameters(){
        try{
            Exchange(0x1010,3,4,true,0x65766173);
            const auto end=Now()+4;
            do{
                poll(nullptr,0,100);
                if(Upload(0x1010,3,4)==1){
                    LogText("0x1010:03 已回读保存完成");
                    break;
                }
                if(Now()>=end)throw Error("0x1010:03 完成标志未确认");
            }while(true);
        }catch(const std::exception& e){
            throw Error("吊点已归零，驱动保存未确认："+std::string(e.what()));
        }
    }
    void RecordSavedZero(const std::string& identity){
        Check();
        const auto path=km3_travel::LimitDirectory()/"im57-hardware-zero";
        const auto staging=path.string()+"."+std::to_string(getpid())+".tmp";
        const auto entry=identity+"\n";
        const int fd=::open(staging.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
        if(fd<0)throw Error("驱动已保存，无法创建上电回读记录");
        const bool written=::write(fd,entry.data(),entry.size())==static_cast<ssize_t>(entry.size());
        const bool synced=written && ::fsync(fd)==0;
        const bool closed=::close(fd)==0;
        if(!synced || !closed || ::rename(staging.c_str(),path.c_str())!=0){
            ::unlink(staging.c_str());
            throw Error("驱动已保存，上电回读记录写入失败");
        }
        SyncLimitDirectory();
    }
    bool AtHardwareZero(const Sample& sample) const{
        return std::abs(std::int64_t(sample.position))<=opt_.tolerance &&
               std::abs(std::int64_t(sample.speed))<=opt_.speed_tolerance;
    }
    void Readback(const std::string& token){
        km3_travel::Limit lock("im57",travel_);
        if(opt_.counts_per_mm<=0)throw std::invalid_argument("吊点毫米换算未配置");
        const auto generation=travel_.Generation(1);
        const auto initial=Read();
        auto sample=initial;
        for(unsigned i=0;i<3;++i){
            if(i){
                poll(nullptr,0,50);
                sample=Read();
            }
            if(std::abs(std::int64_t(sample.speed))>opt_.speed_tolerance ||
               std::abs(PositionDelta(sample.position,initial.position))>opt_.tolerance)
                throw std::invalid_argument("吊点位置或速度未稳定，请停稳后回读");
        }
        Check();
        if(generation!=travel_.Generation(1))
            throw std::invalid_argument("驱动在回读期间重新启动，请重新回读");
        // Use the drive's existing coordinate for travel limits at any stationary position.
        if(!travel_.Hardware(1))travel_.MarkHardware(1);
        PublishTravel(sample.position);
        km3_travel::ReadbackReply(token,true,"吊点坐标已确认，当前位置 "+std::to_string(
            PositionDelta(sample.position,0)*opt_.away_sign/opt_.counts_per_mm)+" mm，状态字 "+Hex(sample.status));
    }

    std::string HardwareZero(){
        km3_travel::Limit lock("im57",travel_);
        if(opt_.counts_per_mm<=0)throw std::invalid_argument("吊点毫米换算未配置");
        if(opt_.min_position)throw std::invalid_argument("驱动原始计数限位已配置，须先重新核定边界");
        const auto a=Read();
        poll(nullptr,0,80);
        const auto b=Read();
        if(std::abs(std::int64_t(a.speed))>opt_.speed_tolerance ||
           std::abs(std::int64_t(b.speed))>opt_.speed_tolerance || std::abs(PositionDelta(b.position,a.position))>2)
            throw std::invalid_argument("吊点未停稳，硬件归零未执行");
        const auto identity=SavedZeroIdentity();
        Upload(0x1010,3,4);
        Check();
        const auto receipt=km3_travel::LimitDirectory()/"im57-hardware-zero";
        if(std::filesystem::remove(receipt))SyncLimitDirectory();
        travel_.NewReference(1);
        Check();touched_=true;bus_.Send(Frame(0,{1,static_cast<unsigned char>(opt_.node)}));
        Download(0x6098,1,35);
        if(Upload(0x6098,0,1)!=35)throw Error("当前点归零方式未确认");
        Download(0x6060,1,6);
        const auto deadline=Now()+2;
        while(Upload(0x6061,0,1)!=6){if(Now()>=deadline)throw Error("回原模式未确认");poll(nullptr,0,10);}
        auto state=Upload(0x6041,0,2)&0x6f;
        if(state!=0x27){
            if(state==0x40||state==0x21||state==0x23){
                Control(6);WaitStatus([](unsigned x){return(x&0x6f)==0x21;},"归零准备");
                Control(7);WaitStatus([](unsigned x){return(x&0x6f)==0x23;},"归零开启");
            }else if(state!=7)throw Error("当前驱动状态不能归零");
            Control(15);WaitStatus([](unsigned x){return(x&0x6f)==0x27;},"归零使能");
        }
        Control(15);
        constexpr unsigned homing_completed=0x9400; // 6041h bits 15, 12 and 10.
        bool waiting_for_completion=(Upload(0x6041,0,2)&homing_completed)!=homing_completed;
        Control(0x1F);
        WaitStatus([&](unsigned status){
            if(status&0x2000)throw Error("驱动回原失败，状态字 "+Hex(status));
            if(!(status&0x1000))waiting_for_completion=true;
            return waiting_for_completion && (status&0x6F)==0x27 &&
                   (status&homing_completed)==homing_completed;
        },"本次硬件归零状态");
        Control(15);

        const auto settle_deadline=Now()+2;
        unsigned stable=0;
        Sample zero;
        while(Now()<settle_deadline){
            zero=Read();
            if(zero.status&0x2000)throw Error("驱动回原失败，状态字 "+Hex(zero.status));
            if((zero.status&0x6F)!=0x27)throw Error("归零回读时驱动使能状态变化，状态字 "+Hex(zero.status));
            // Use raw 6064h here. A full wrap is not a hardware zero.
            const bool settled=(zero.status&0x8000) && AtHardwareZero(zero);
            stable=settled?stable+1:0;
            if(stable==3){
                SaveDriveMotionParameters();
                zero=Read();
                if(!(zero.status&0x8000) || !AtHardwareZero(zero))
                    throw Error("驱动已保存，保存后零点回读未通过");
                RecordSavedZero(identity);
                travel_.MarkHardware(1);
                PublishTravel(zero.position);
                return "吊点硬件归零已保存，驱动位置 "+std::to_string(zero.position)+" 计数";
            }
            poll(nullptr,0,50);
        }
        throw Error("硬件零点位置未稳定，位置 "+std::to_string(zero.position)+
                    " 计数，速度 "+std::to_string(zero.speed)+"，状态字 "+Hex(zero.status));
    }
    void Step(const Motion& command){
        auto before=Read();
        const auto settle_end=Now()+1.0;
        while(std::abs(std::int64_t(before.speed))>opt_.speed_tolerance&&Now()<settle_end){
            Check();
            poll(nullptr,0,25);
            before=Read();
        }
        if(std::abs(std::int64_t(before.speed))>opt_.speed_tolerance)
            throw MoveRejected("动作前仍有反馈速度，请停稳后重新下发，本次没有触发定位。");
        const int direction=opt_.away_sign*(command.direction==1?1:-1);
        auto span=std::int64_t(command.counts);
        km3_travel::AxisLimit bound;
        std::optional<km3_travel::Limit> limits;
        km3_travel::LimitNotice("—");
        try {
            limits.emplace("im57",travel_);
            bound=limits->Get(1,opt_.counts_per_mm>0 ? opt_.away_sign/opt_.counts_per_mm : 0);
        } catch (const std::invalid_argument& error) {
            km3_travel::LimitNotice(error.what());
            throw MoveRejected(error.what());
        }
        const auto room=bound.Room(PositionDelta(before.position,0),direction);
        if (room==0) {
            const auto message=std::string("已到达")+bound.Endpoint(direction)+"限位";
            km3_travel::LimitNotice(message+"，未发送运动");
            throw MoveRejected(message);
        }
        const bool limited=room<=span;
        if (limited) {
            span=room;
            km3_travel::LimitNotice("受行程限位约束，本次最多移动 "+
                std::to_string(span/opt_.counts_per_mm)+" mm");
        }
        if(span>=kFeedbackPeriod/2)
            throw MoveRejected("单次行程超过驱动计数回绕的可判定范围");
        const auto delta=span*direction;
        const auto target=std::int64_t(before.position)+delta;
        if(target<INT32_MIN||target>INT32_MAX)
            throw MoveRejected("目标超出有符号32位范围。");
        if(opt_.min_position&&(before.position<*opt_.min_position||before.position>*opt_.max_position||
                               target<*opt_.min_position||target>*opt_.max_position))
            throw MoveRejected("当前位置或目标超出已配置的安全位置范围。");
        const auto tolerance=command.distance_mm?std::min<std::int64_t>(opt_.tolerance,std::abs(delta)/4):opt_.tolerance;
        ++operation_;
        LogText("操作"+std::to_string(operation_)+"开始："+(command.direction==1?"离开":"靠近")+
                "，起点="+std::to_string(before.position)+"，位移="+std::to_string(delta)+
                "，目标="+std::to_string(target)+"（原始计数）"+
                (command.distance_mm?"，请求距离="+std::to_string(*command.distance_mm)+" mm":""));
        Check();touched_=true;bus_.Send(Frame(0,{1,static_cast<unsigned char>(opt_.node)}));LogText("已发送定向NMT Start，仅节点"+std::to_string(opt_.node));
        const auto mode=static_cast<std::int8_t>(Upload(0x6061,0,1));
        if(mode!=1){Download(0x6060,1,1);const auto end=Now()+2;while(static_cast<std::int8_t>(Upload(0x6061,0,1))!=1){if(Now()>end)throw Error("PP模式未确认");poll(nullptr,0,10);}}
        const std::array<std::uint16_t,3> indices{0x6081,0x6083,0x6084};const std::array<std::uint32_t,3> overrides{command.velocity.value_or(opt_.velocity),opt_.accel,opt_.decel};
        for(unsigned i=0;i<indices.size();++i){
            auto value=Upload(indices[i],0,4);
            if(overrides[i]&&overrides[i]!=value){
                Download(indices[i],4,overrides[i]);
                value=Upload(indices[i],0,4);
                if(value!=overrides[i])throw Error("轮廓参数读回不一致");
            }
            if(!value)throw Error("轮廓参数"+Hex(indices[i])+"为0，请通过--velocity/--accel/--decel指定原始值");
            if(i==0){
                if(opt_.max_velocity&&value>opt_.max_velocity)throw Error("当前驱动速度超过配置的实机上限");
                profile_velocity_=value;
            }
            LogText("沿用/确认轮廓参数 "+Hex(indices[i])+"="+std::to_string(value)+"（设备原始单位）");
        }
        auto state=Upload(0x6041,0,2)&0x6F;
        if(state!=0x27){
            if(state==0x40||state==0x21||state==0x23){Control(6);WaitStatus([](unsigned s){return(s&0x6F)==0x21;},"准备使能");Control(7);WaitStatus([](unsigned s){return(s&0x6F)==0x23;},"切换开启");}
            else if(state!=7)throw Error("当前CiA402状态不能使能："+Hex(state));
            Control(15);WaitStatus([](unsigned s){return(s&0x6F)==0x27;},"使能");
        }
        Download(0x607A,4,static_cast<std::uint32_t>(target));if(Signed(Upload(0x607A,0,4))!=target)throw Error("目标位置读回错误");
        Control(15);WaitStatus([](unsigned s){return!(s&0x1000);},"定位应答位清零");
        Control(0x3F);WaitStatus([](unsigned s){return(s&0x1000)!=0;},"新定位边沿应答");
        Control(15);WaitStatus([](unsigned s){return!(s&0x1000);},"定位应答位落下");
        const auto end=Now()+opt_.timeout;unsigned stable=0;
        while(Now()<end){
            Check();const auto s=Read();if((s.status&0x6F)!=0x27)throw Error("定位期间使能状态异常");
            if(!limits->Matches(1) || bound.OutsideAfter(PositionDelta(s.position,0),PositionDelta(before.position,0))){
                km3_travel::LimitNotice("越过行程限位或零点失效，执行停止");
                throw Error("越过行程限位或零点失效");
            }
            LogText("操作"+std::to_string(operation_)+"过程：状态="+Hex(s.status)+"，位置="+std::to_string(s.position)+"，速度原始="+std::to_string(s.speed)+"，本次位移="+std::to_string(PositionDelta(s.position,before.position))+"，目标差="+std::to_string(PositionDelta(target,s.position)));
            if((s.status&0x400)&&std::abs(PositionDelta(target,s.position))<=tolerance&&std::abs(std::int64_t(s.speed))<=opt_.speed_tolerance)++stable;else stable=0;
            if(stable>=3){
                const auto traveled=PositionDelta(s.position,before.position);
                const auto measured_mm=command.distance_mm?std::to_string(std::abs(traveled)/opt_.counts_per_mm):"-";
                LogText("操作"+std::to_string(operation_)+"到位完成，实际位移="+std::to_string(traveled)+
                        (command.distance_mm?" 计数（"+measured_mm+" mm）":" 计数"));
                std::cout<<"IM57_DONE "<<traveled<<' '<<measured_mm<<"\nIM57_STATE done\n";
                if(limited)km3_travel::LimitNotice("已到达行程限位，定位停止");
                return;
            }
            const auto next=Now()+opt_.poll;while(Now()<next){Check();poll(nullptr,0,5);}
        }
        throw Error("定位超时，目标未确认");
    }
    bool Stop(const std::string& why)noexcept{
        try{
            // 不依赖普通定位的应答状态，不重试快停边沿。
            Download(0x6040,2,2,true);SafeLog("操作"+std::to_string(operation_)+"快停请求："+why);
            const auto end=Now()+opt_.stop_timeout;Sample prior{};bool previous=false;unsigned stable=0;
            while(Now()<end){
                const auto s=Read(true);const bool low=std::abs(std::int64_t(s.speed))<=opt_.speed_tolerance;
                const bool qs=(s.status&0x6F)==7;
                SafeLog("停止核对：状态="+Hex(s.status)+"，位置="+std::to_string(s.position)+"，速度原始="+std::to_string(s.speed));
                if(qs&&low&&previous&&std::abs(PositionDelta(s.position,prior.position))<=opt_.tolerance)++stable;else stable=0;
                if(stable>=1){SafeLog("停止已由连续位置/速度反馈确认；不代表机械承载或抱闸已确认。");return true;}
                prior=s;previous=low&&qs;poll(nullptr,0,50);
            }
        }catch(const std::exception& e){std::cerr<<"快停核对失败："<<e.what()<<'\n';}
        SafeLog("停止未确认，输出状态未知，请现场检查或使用独立急停。");return false;
    }
    void Menu(){
        std::cout<<"\n1 离开 / 2 靠近 [距离mm 或 --distance-counts 计数] [--velocity 原始值]\n3 停止 / 0 停止并退出\n"
                 <<"终端默认点动 "<<opt_.step<<" 原始计数，离开符号 "<<opt_.away_sign<<"。\n"
                 <<"IM57_CONFIG "<<(opt_.counts_per_mm>0?1:0)<<' '<<opt_.max_velocity<<'\n'
                 <<"IM57_INPUTS "<<opt_.step<<' '<<profile_velocity_<<'\n';
        if(opt_.counts_per_mm>0){
            std::ostringstream scale;
            scale<<std::setprecision(std::numeric_limits<double>::max_digits10)<<opt_.counts_per_mm;
            std::cout<<"IM57_SCALE "<<scale.str()<<'\n';
        }
    }
    Options opt_;Log& log_;Bus bus_;bool touched_=false;unsigned operation_=0;
    std::uint32_t profile_velocity_=0;
    km3_travel::Feedback travel_{"im57",5};
    double next_travel_=0;
    std::string travel_drive_event_;
};
void Help(){std::cout<<"IM57EC20吊点单步菜单测试\n编译：g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -I/root/km3/device/vendor/lys-sdk/include im57ec20_step_test.cpp -ldl -o im57ec20_step_test\n"
    <<"运行：./im57ec20_step_test [选项]\n默认六叶树USBCANFD-2类型41/设备索引0/SDK通道1（第二物理口），经典CAN1Mbps，节点0x05。\n"
    <<"1/2 [距离mm 或 --distance-counts 计数] [--velocity 原始值]：离开/靠近。终端不填距离时按 --step 点动。3停止、0退出。\n"
    <<"hardware-zero：在停稳位置执行驱动归零并保存运动参数，须配置毫米换算。\n"
    <<"毫米距离须配置 --mm-per-motor-rev 或 --counts-per-mm。位置边界和 --max-velocity 可选。\n"
    <<"正式配置 /etc/km3/im57-test-motion.conf，每行：mm-per-motor-rev、counts-per-mm、position-min-counts、position-max-counts 或 max-velocity 加空格和值。\n"
    <<"--index N --channel 0或1 --node 1..127 --step 正整数 --away-sign 1或-1\n"
    <<"--velocity N --accel N --decel N（原始值，仅RAM覆盖并读回；省略沿用设备非零值）\n"
    <<"--tolerance N（默认50计数） --speed-tolerance N（默认10原始值）\n"
    <<"--timeout 秒（默认30单步时限） --sdo-timeout 秒（默认0.3） --stop-timeout 秒（默认3） --poll 秒（默认0.1）\n"
    <<"--sdk PATH --log-file PATH --test-socket PATH（离线Unix DGRAM16字节can_frame，不加载USB SDK）\n"
    <<"日志固定追加/root/test/docs/IM57EC20吊点测试记录.txt，含时间、配置、SDO与动作过程。\n"
    <<"USB模块不能与其他六叶树控制程序同时打开，尤其PMP测试；SDK初始化可能影响整个模块。\n"
    <<"不自动复位、归零或重发动作；通信异常会尝试快停并退出，掉线时无法保证机械停止。\n";}
}
int main(int argc,char** argv){
    std::cout<<std::unitbuf;
    try{
        Options opt;
        const bool simulated=std::any_of(argv+1,argv+argc,[](const char* arg){return std::string_view(arg)=="--test-socket";});
        if(!simulated)LoadMotionConfig(opt);
        for(int i=1;i<argc;++i){const std::string key=argv[i];if(key=="--help"||key=="-h"){Help();return 0;}if(i+1>=argc)throw Error("选项缺少参数");const std::string value=argv[++i];
            if(key=="--sdk")opt.sdk=value;else if(key=="--log-file")opt.log_file=value;else if(key=="--test-socket")opt.test_socket=value;
            else{const auto n=Number(value);const bool integer=std::floor(n)==n;
                if(key=="--away-sign"){if(n!=1&&n!=-1)throw Error("方向须为1或-1");opt.away_sign=int(n);}
                else if(ApplyMotionOption(opt,key,n)){}
                else if(key=="--timeout"||key=="--sdo-timeout"||key=="--stop-timeout"||key=="--poll"){
                    if(n<=0||n>3600)throw Error("时间参数超出范围");
                    if(key=="--timeout")opt.timeout=n;else if(key=="--sdo-timeout")opt.sdo_timeout=n;else if(key=="--stop-timeout")opt.stop_timeout=n;else opt.poll=n;
                }else{
                    if(!integer||n<0||n>UINT32_MAX)throw Error("参数须为非负32位整数");
                    const auto v=static_cast<std::uint32_t>(n);
                    if(key=="--index"){if(v>63)throw Error("SDK设备索引须为0..63");opt.index=v;}else if(key=="--channel"){if(v>1)throw Error("通道须为0或1");opt.channel=v;}
                    else if(key=="--node"){if(v<1||v>127)throw Error("节点须为1..127");opt.node=v;}
                    else if(key=="--step"){if(v<1||v>INT32_MAX)throw Error("步长须为正int32");opt.step=static_cast<std::int32_t>(v);}
                    else if(key=="--velocity"||key=="--accel"||key=="--decel"){if(v==0)throw Error("轮廓参数须大于0");if(key=="--velocity")opt.velocity=v;else if(key=="--accel")opt.accel=v;else opt.decel=v;}
                    else if(key=="--tolerance")opt.tolerance=v;else if(key=="--speed-tolerance")opt.speed_tolerance=v;else throw Error("未知参数："+key);
                }
            }
        }
        if(opt.min_position.has_value()!=opt.max_position.has_value()||
           (opt.min_position&&*opt.min_position>=*opt.max_position))throw Error("位置下限和上限必须同时配置且下限小于上限");
        if(opt.mm_per_motor_rev>0&&opt.counts_per_mm>0)throw Error("每转位移和每毫米计数只能配置一项");
        if(opt.max_velocity&&opt.velocity>opt.max_velocity)throw Error("启动速度超过允许上限");
        struct sigaction action{};action.sa_handler=Signal;sigemptyset(&action.sa_mask);for(int s:{SIGINT,SIGTERM,SIGHUP})sigaction(s,&action,nullptr);signal(SIGPIPE,SIG_IGN);
        Log log;log.Open(opt.log_file);App app(opt,log);return app.Run();
    }catch(const std::exception& e){std::cerr<<"错误："<<e.what()<<'\n';return 1;}
}
