/**
 * @file pmp4010_lift_test.cpp
 * @brief PMP4010B 机身抬降四电机独立菜单测试，节点1/2前机身、3/4后机身，组内镜像同速同发。
 * @hardware 六叶树 USBCANFD-2 类型41 通道1；经典CAN 1Mbps；CANopen节点1..4
 * @note 编译：g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -I/root/km3/device/vendor/lys-sdk/include pmp4010_lift_test.cpp -ldl -o pmp4010_lift_test
 */
// CANopen逐帧成组下发，不是硬件同步触发；仅操作菜单触发使能及运动。
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <deque>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <linux/can.h>
#include <poll.h>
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
#include <optional>
namespace {
using Clock=std::chrono::steady_clock;
double Now(){return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();}
struct Error:std::runtime_error{using std::runtime_error::runtime_error;};
struct Interrupted{};
constexpr std::array<int,5> kSingleInputSign{0,1,-1,-1,1}; // 菜单8：保留单轴带符号速度的换向规则
constexpr std::array<int,5> kExtendSign{0,-1,-1,-1,-1}; // 实测四轴伸出时，编码器位移均为负
volatile std::sig_atomic_t interrupted=0;
bool stop_requested=false,quit_requested=false;
std::deque<std::string> lines;
std::string input;
void Signal(int){interrupted=1;}
void Input(){
    pollfd p{STDIN_FILENO,POLLIN,0};
    while(poll(&p,1,0)>0&&(p.revents&(POLLIN|POLLHUP))){
        char ch;const auto n=read(STDIN_FILENO,&ch,1);
        if(n==0){quit_requested=stop_requested=true;break;}
        if(n<0){if(errno==EINTR)continue;throw Error("菜单输入失败");}
        if(ch=='\n'){
            std::istringstream in(input);std::string key,extra;in>>key;
            if((key=="5"||key=="0")&&!(in>>extra)){stop_requested=true;quit_requested|=key=="0";lines.clear();}
            // Keep only the latest pending menu intent; stop/exit wins this input batch.
            else if(!key.empty()&&!stop_requested){lines.clear();lines.push_back(input);}
            input.clear();
        }else if(ch!='\r'){if(input.size()<200)input+=ch;else{input.clear();stop_requested=true;}}
        p.revents=0;
    }
    if(interrupted)quit_requested=stop_requested=true;
}
void Check(){Input();if(stop_requested||quit_requested||interrupted)throw Interrupted{};}
std::string Hex(std::uint32_t x){std::ostringstream s;s<<"0x"<<std::hex<<std::uppercase<<x;return s.str();}
double Number(const std::string& s){std::size_t p=0;double n;try{n=std::stod(s,&p);}catch(...){throw std::invalid_argument("数值格式错误");}if(p!=s.size()||!std::isfinite(n))throw std::invalid_argument("须为有限数值");return n;}
struct Options{
    unsigned index=0;double mm_per_rev=4,speed=5,accel=20,poll=.2,timeout=.3,stop_timeout=8,move_timeout=0;
    double position_tolerance=.2,speed_tolerance=.3,position_gap=2,speed_gap=2,mismatch_time=1.5,grace=1;
    bool sync_check=true;
    std::string test_socket,sdk="/root/km3/device/vendor/lys-sdk/lib/liblyscan.so",log_file="/root/test/docs/pmp4010_操作记录.txt";
};
class Log{
public:
    void Open(const std::string& path){auto parent=std::filesystem::path(path).parent_path();if(!parent.empty())std::filesystem::create_directories(parent);file_.open(path,std::ios::app);if(!file_)throw Error("日志无法打开："+path);}
    void Write(const std::string& text){auto t=std::time(nullptr);std::tm tm{};localtime_r(&t,&tm);char stamp[40];std::strftime(stamp,sizeof(stamp),"%Y-%m-%d %H:%M:%S",&tm);auto line=std::string(stamp)+" "+text+"\n";file_<<line;file_.flush();if(!file_)throw Error("日志写入失败");std::cout<<line;}
private:std::ofstream file_;
};
std::uint32_t U32(const unsigned char*p){return std::uint32_t(p[0])|(std::uint32_t(p[1])<<8)|(std::uint32_t(p[2])<<16)|(std::uint32_t(p[3])<<24);}
std::int32_t Signed(std::uint32_t x){return static_cast<std::int32_t>(x<=INT32_MAX?std::int64_t(x):std::int64_t(x)-4294967296LL);}
can_frame Frame(unsigned node,unsigned code,unsigned index,unsigned sub,std::uint32_t value){can_frame f{};f.can_id=0x600+node;f.can_dlc=8;f.data[0]=code;f.data[1]=index&255;f.data[2]=index>>8;f.data[3]=sub;for(int i=0;i<4;++i)f.data[4+i]=(value>>(8*i))&255;return f;}
class Bus{
public:
    explicit Bus(const Options&o):o_(o){}
    ~Bus(){if(owned_){if(initialized_)stop_(41,o_.index,1);close_(41,o_.index);}if(fd_>=0)::close(fd_);if(!local_.empty())unlink(local_.c_str());if(lib_)dlclose(lib_);if(usb_)dlclose(usb_);for(int f:locks_)::close(f);}
    void Open(){
        if(!o_.test_socket.empty()){
            if(o_.test_socket.size()>=sizeof(remote_.sun_path))throw Error("测试路径过长");
            fd_=socket(AF_UNIX,SOCK_DGRAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);remote_.sun_family=AF_UNIX;std::strcpy(remote_.sun_path,o_.test_socket.c_str());
            sockaddr_un a{};a.sun_family=AF_UNIX;local_="/tmp/pmp_"+std::to_string(getpid())+".sock";std::strcpy(a.sun_path,local_.c_str());
            if(fd_<0||bind(fd_,reinterpret_cast<sockaddr*>(&a),sizeof(a))<0)throw Error("离线套接字失败");
            return;
        }
        if (shared_.OpenIfRequested(shared_lys::Role::Pmp,
                                    o_.index == 0 && o_.sdk == "/root/km3/device/vendor/lys-sdk/lib/liblyscan.so")) return;
        const std::string dir="/data/km3/hwtools/lys-ownership";
        if(std::filesystem::create_directories(dir))std::filesystem::permissions(dir,std::filesystem::perms::owner_all);
        Lease(dir+"/index-41-"+std::to_string(o_.index)+".lock",true);Lease(dir+"/pmp4010-ch1.lock",false);Lease(dir+"/p65max-ch0.lock",false);
        usb_=dlopen("libusb-1.0.so.0",RTLD_NOW|RTLD_GLOBAL);if(!usb_)throw Error("libusb加载失败");
        lib_=dlopen(o_.sdk.c_str(),RTLD_NOW|RTLD_LOCAL);if(!lib_)throw Error("SDK加载失败："+std::string(dlerror()));
        Load(open_,"LCAN_OpenDevice");Load(close_,"LCAN_CloseDevice");Load(init_,"LCAN_InitCANFD");Load(stop_,"LCAN_Stop");Load(tx_,"LCAN_Transmit");Load(rx_,"LCAN_Receive");
        const auto r=open_(41,o_.index);if(r!=1)throw Error("USB设备非本程序独占打开，状态="+std::to_string(r));owned_=true;
        LCAN_INITFD_CONFIG c{};c.abitBaudHz=1000000;c.dbitBaudHz=5000000;c.abit_timing=0x01400106;c.dbit_timing=0x00800001;c.fdEn=0;c.isoEn=1;
        if(init_(41,o_.index,1,&c)!=1)throw Error("六叶树通道1初始化失败");
        initialized_=true;
    }
    void Send(const can_frame&f){
        if(fd_>=0){if(sendto(fd_,&f,sizeof(f),0,reinterpret_cast<sockaddr*>(&remote_),sizeof(remote_))!=sizeof(f))throw Error("离线发送失败");return;}
        LCAN_CAN_OBJ a{};a.id=f.can_id;a.dataLen=f.can_dlc;a.sendType=SEND_MODE_SINGLE;std::copy_n(f.data,8,a.data);
        if (shared_.Active()) shared_.Send(a);
        else if(tx_(41,o_.index,1,&a,1)!=1)throw Error("CAN发送失败");
    }
    bool Receive(can_frame&f){
        if(fd_>=0){auto n=recv(fd_,&f,sizeof(f),MSG_DONTWAIT);if(n<0&&(errno==EAGAIN||errno==EWOULDBLOCK))return false;if(n!=sizeof(f))throw Error("离线接收错误");return true;}
        LCAN_CAN_OBJ a{};auto n=shared_.Active()?static_cast<unsigned>(shared_.Receive(a)):rx_(41,o_.index,1,&a,1,0);if(n==0)return false;if(n!=1)throw Error("CAN接收失败");if(a.externFlag||a.remoteFlag||a.dataLen>8)return false;f={};f.can_id=a.id;f.can_dlc=a.dataLen;std::copy_n(a.data,a.dataLen,f.data);return true;
    }
private:
    void Lease(const std::string&p,bool marker){int f=open(p.c_str(),O_RDWR|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600);if(f<0)throw Error("所有权锁打开失败");locks_.push_back(f);if(flock(f,LOCK_EX|LOCK_NB)<0)throw Error("六叶树模块被其他程序占用");if(marker){struct stat s{};if(fstat(f,&s)<0||!S_ISREG(s.st_mode))throw Error("无效锁");const std::string m="km3-lys-ownership-v1\n";if(s.st_size==0){if(write(f,m.data(),m.size())!=static_cast<ssize_t>(m.size()))throw Error("锁标记写入失败");}else{char b[64]{};if(pread(f,b,sizeof(b),0)!=static_cast<ssize_t>(m.size())||std::memcmp(b,m.data(),m.size()))throw Error("锁标记不匹配");}}}
    template<class T>void Load(T&v,const char*n){v=reinterpret_cast<T>(dlsym(lib_,n));if(!v)throw Error(std::string("SDK缺符号：")+n);}
    shared_lys::Client shared_;
    Options o_;int fd_=-1;std::string local_;sockaddr_un remote_{};std::vector<int>locks_;void*lib_=nullptr,*usb_=nullptr;bool owned_=false,initialized_=false;
    decltype(&LCAN_OpenDevice)open_=nullptr;decltype(&LCAN_CloseDevice)close_=nullptr;decltype(&LCAN_InitCANFD)init_=nullptr;decltype(&LCAN_Stop)stop_=nullptr;decltype(&LCAN_Transmit)tx_=nullptr;decltype(&LCAN_Receive)rx_=nullptr;
};
struct Req{unsigned node,index,sub,width;bool write;std::uint32_t value=0;};
struct Sample{std::uint16_t status=0,fault=0;unsigned error_register=0;std::int32_t position=0,velocity=0;int mode=0;double speed=0;};
struct Axis{double scale=0;unsigned velocity_unit=0;};
struct Action{std::vector<unsigned>nodes;std::vector<int>signs;std::vector<std::int32_t>origins,targets,previous;std::vector<double>paths;double speed=5,distance=0,started=0,bad_since=0;unsigned id=0,stable=0;};
class App{
public:
    App(const Options&o,Log&l):o_(o),log_(l),bus_(o){}
    int Run(){
        bus_.Open();
        try{
            LogText("新会话：六叶树41/索引"+std::to_string(o_.index)+"/ch1经典1M，节点1/2前、3/4后；机械每电机轴转="+std::to_string(o_.mm_per_rev)+"mm。");
            Menu();double next=Now();
            while(!quit_requested&&!interrupted){
                Input();
                if(stop_requested){lines.clear();if(touched_&&!Stop("菜单全停"))return 1;stop_requested=false;if(!quit_requested)Menu();}
                if(quit_requested||interrupted)break;
                try{
                    if(!lines.empty()){auto s=lines.front();lines.pop_front();try{if(const auto token=km3_travel::ReadbackToken(s);!token.empty()){Readback(token);Menu();}else if(s.rfind("hardware-zero ",0)==0){try{HardwareZero(s.substr(14));}catch(const std::invalid_argument& e){km3_travel::LimitNotice(e.what());}Menu();}else if(!s.empty()&&s[0]=='9'){ResetAll();Menu();}else Start(Parse(s));}catch(const std::invalid_argument&e){std::cout<<"输入错误："<<e.what()<<'\n';Menu();}next=Now();}
                    if(active_&&Now()>=next){Poll();next=Now()+o_.poll;}
                    if(!active_&&lines.empty()&&travel_.Enabled()&&Now()>=next_travel_)SampleTravel();
                }catch(const Interrupted&){lines.clear();if(touched_&&!Stop("中断停止"))return 1;stop_requested=false;if(!quit_requested&&!interrupted)Menu();}
                poll(nullptr,0,10);
            }
            return !touched_||Stop("退出停止")?0:1;
        }catch(const Interrupted&){return !touched_||Stop("中断")?0:1;}
        catch(const std::exception&e){SafeLog("故障："+std::string(e.what())+"；会话锁止，不重放运动。");if(touched_)Stop("异常停止");return 1;}
    }
private:
    void LogText(const std::string&s){log_.Write(s);}
    void SafeLog(const std::string&s)noexcept{try{LogText(s);}catch(...){std::cerr<<s<<'\n';}}
    void Observe(const can_frame& f,bool stopping,bool travel_only){
        std::string event;
        if(f.can_id>=0x81&&f.can_id<=0x84&&f.can_dlc>=2&&(f.data[0]||f.data[1]))event="EMCY："+Hex(f.can_id);
        if(f.can_id>=0x701&&f.can_id<=0x704&&f.can_dlc==1&&f.data[0]==0){
            const auto node=f.can_id-0x700;
            travel_.NewReference(node);
            travel_scale_[node]=0;
            if(touched_)event="节点重启";
        }
        if(event.empty()||stopping)return;
        if(!travel_only)throw Error(event);
        if(travel_drive_event_.empty())travel_drive_event_=event;
    }
    std::vector<std::uint32_t> Batch(const std::vector<Req>&q,bool stopping=false,bool travel_only=false){
        if(!stopping){
            Check();
            if(!travel_only&&!travel_drive_event_.empty())throw Error(travel_drive_event_);
            can_frame old{};for(unsigned i=0;i<4096&&bus_.Receive(old);++i)Observe(old,false,travel_only);
        }
        std::vector<bool>got(q.size());std::vector<std::uint32_t>result(q.size());
        for(const auto&r:q){if(!stopping)Check();auto f=Frame(r.node,r.write?(r.width==1?0x2F:r.width==2?0x2B:0x23):0x40,r.index,r.sub,r.value);bus_.Send(f);}
        const auto end=Now()+o_.timeout;std::size_t count=0;
        while(count<q.size()&&Now()<end){
            if(!stopping)Check();
            can_frame f{};if(!bus_.Receive(f)){poll(nullptr,0,2);continue;}Observe(f,stopping,travel_only);
            for(std::size_t i=0;i<q.size();++i){const auto&r=q[i];if(got[i]||f.can_id!=0x580+r.node)continue;
                if(f.can_dlc!=8||f.data[1]!=(r.index&255)||f.data[2]!=(r.index>>8)||f.data[3]!=r.sub){if(stopping)continue;throw Error("SDO对象/长度失配，节点"+std::to_string(r.node));}
                if(f.data[0]==0x80)throw Error("SDO abort："+Hex(U32(f.data+4))+" 对象"+Hex(r.index));
                const unsigned expected=r.write?0x60:(r.width==1?0x4F:r.width==2?0x4B:0x43);if(f.data[0]!=expected)throw Error("SDO宽度/命令错误");
                result[i]=U32(f.data+4)&(r.width==1?255U:r.width==2?65535U:UINT32_MAX);got[i]=true;++count;break;
            }
        }
        if(count!=q.size())throw Error("SDO超时，不重发运动");
        return result;
    }
    std::uint32_t Get(unsigned n,unsigned i,unsigned w,unsigned sub=0,bool stopping=false){return Batch({{n,i,sub,w,false}},stopping)[0];}
    void Put(unsigned n,unsigned i,unsigned w,std::uint32_t v){touched_=true;Batch({{n,i,0,w,true,v}});}
    void VerifyPut(unsigned n,unsigned i,unsigned w,std::uint32_t v){Put(n,i,w,v);if(Get(n,i,w)!=v)throw Error("写后回读不一致："+Hex(i));}
    double PositionScale(unsigned n,bool travel_only=false){
        auto read=[&](unsigned index,unsigned sub){return Batch({{n,index,sub,4,false}},false,travel_only)[0];};
        const auto increments=read(0x608F,1),revs=read(0x608F,2),motor=read(0x6091,1),output=read(0x6091,2);
        if(!increments||!revs||!motor||!output)throw Error("编码器/齿轮标定为0，禁止猜比例");
        return double(increments)*output/revs/motor/o_.mm_per_rev;
    }
    void PublishTravel(unsigned n,std::int32_t position) const {
        if(travel_scale_[n]>0)travel_.Publish(n,position,kExtendSign[n]/travel_scale_[n]);
    }
    void SampleTravel(){
        next_travel_=Now()+.2;
        const auto n=travel_node_;
        travel_node_=n==4?1:n+1;
        try{
            if(travel_scale_[n]==0)travel_scale_[n]=PositionScale(n,true);
            PublishTravel(n,Signed(Batch({{n,0x6064,0,4,false}},false,true)[0]));
        }catch(const Interrupted&){} // The main loop handles the requested stop.
        catch(const std::exception&){travel_.NewReference(n);}
    }
    void Calibration(unsigned n){
        axes_[n].scale=PositionScale(n);
        travel_scale_[n]=axes_[n].scale;
        axes_[n].velocity_unit=Get(n,0x2006,2,0x12);if(axes_[n].velocity_unit>1)throw Error("606C速度单位选择器未知");
        LogText("节点"+std::to_string(n)+"实际比例="+std::to_string(axes_[n].scale)+"计数/mm，606C单位码="+std::to_string(axes_[n].velocity_unit));
    }
    Sample Read(unsigned n,bool stopping=false){
        Sample s;s.status=Get(n,0x6041,2,0,stopping);s.position=Signed(Get(n,0x6064,4,0,stopping));s.velocity=Signed(Get(n,0x606C,4,0,stopping));
        if(axes_[n].scale>0)s.speed=axes_[n].velocity_unit==1?s.velocity/axes_[n].scale:s.velocity*o_.mm_per_rev/60.0;
        else s.speed=s.velocity;
        if(!stopping){s.mode=Signed(Get(n,0x6061,1));s.fault=Get(n,0x603F,2);s.error_register=Get(n,0x1001,1);
            // E06反应码3可暂停锁轴而不进Fault，且实机1001可能为0；live Warning必须阻断整组。
            if(s.status&(8|0x80))throw Error("节点"+std::to_string(n)+"当前故障/活动警报 状态="+Hex(s.status)+" 历史603F="+Hex(s.fault)+" 错误分类1001="+Hex(s.error_register)+"，不自动清错");
            if(s.fault||(s.status&0x80))LogText("节点"+std::to_string(n)+"诊断：状态="+Hex(s.status)+" 历史603F="+Hex(s.fault)+" 分类1001="+Hex(s.error_register));
        }PublishTravel(n,s.position);return s;
    }
    void WaitState(unsigned n,unsigned mask,unsigned wanted){auto end=Now()+5;while(Now()<end){Check();auto s=Get(n,0x6041,2);if(s&8)throw Error("使能过程故障");if(s&0x2000)throw Error("节点"+std::to_string(n)+"跟随误差");if((s&mask)==wanted)return;poll(nullptr,0,10);}throw Error("状态转换未确认");}
    void Enable(unsigned n){auto s=Get(n,0x6041,2);if((s&0x6F)==0x27)return;if((s&0x4F)==0x40||(s&0x6F)==0x21||(s&0x6F)==0x23){Put(n,0x6040,2,6);WaitState(n,0x6F,0x21);Put(n,0x6040,2,7);WaitState(n,0x6F,0x23);}else if((s&0x6F)!=7)throw Error("不可使能状态="+Hex(s));Put(n,0x6040,2,15);WaitState(n,0x6F,0x27);}
    std::int32_t Counts(double x,unsigned n){const auto v=std::round(x*axes_[n].scale);if(!std::isfinite(v)||v<INT32_MIN||v>INT32_MAX)throw Error("位移/速度超出int32编码");return static_cast<std::int32_t>(v);}
    Action Parse(const std::string&line){
        std::istringstream in(line);std::vector<std::string>w;std::string x;while(in>>x)w.push_back(x);if(w.empty())throw std::invalid_argument("空命令");Action a;a.speed=o_.speed;std::size_t at=1;
        if(w[0]=="8"){if(w.size()<3||w[1].size()!=1||w[1][0]<'1'||w[1][0]>'4')throw std::invalid_argument("单轴格式8 节点 带符号速度 [距离]");unsigned n=w[1][0]-'0';double v=Number(w[2]);if(v==0)throw std::invalid_argument("速度不能为0");a.nodes={n};a.signs={kSingleInputSign[n]*(v>0?1:-1)};a.speed=std::abs(v);at=3;if(w.size()>at)a.distance=Number(w[at++]);if(w.size()>at)throw std::invalid_argument("参数太多");}
        else {if(w[0].size()!=1)throw std::invalid_argument("菜单错误");int k=w[0][0]-'0';if(k>=1&&k<=4){unsigned n=k<=2?1:3;int s=(k==1||k==3)?1:-1;a.nodes={n,n+1};a.signs={kExtendSign[n]*s,kExtendSign[n+1]*s};}else if(k==6||k==7){int s=k==6?1:-1;a.nodes={1,2,3,4};a.signs={kExtendSign[1]*s,kExtendSign[2]*s,kExtendSign[3]*s,kExtendSign[4]*s};}else throw std::invalid_argument("菜单错误");if(w.size()>at)a.speed=Number(w[at++]);if(w.size()>at)a.distance=Number(w[at++]);if(w.size()>at)throw std::invalid_argument("参数太多");}
        if(a.speed<=0||a.distance<0)throw std::invalid_argument("速度须正、距离须非负");
        return a;
    }
    void ResetAll(){
        std::vector<Req> q;
        for(unsigned n=1;n<=4;++n)q.push_back({n,0x6040,0,2,true,0});
        touched_=true;Batch(q);
        auto end=Now()+2;bool disabled=false;
        while(Now()<end&&!disabled){disabled=true;for(unsigned n=1;n<=4;++n)if((Get(n,0x6041,2)&0x6F)!=0x40)disabled=false;if(!disabled)poll(nullptr,0,20);}
        if(!disabled)LogText("部分节点脱使能未确认，继续尝试故障复位");
        q.clear();for(unsigned n=1;n<=4;++n)q.push_back({n,0x6040,0,2,true,0x80});Batch(q);
        end=Now()+5;bool cleared=false;
        while(Now()<end&&!cleared){cleared=true;for(unsigned n=1;n<=4;++n){if(Get(n,0x603F,2)!=0)cleared=false;if(Get(n,0x6041,2)&0x80)cleared=false;}if(!cleared)poll(nullptr,0,20);}
        if(!cleared)throw Error("故障复位后603F/警告未清除");
        LogText("四节点故障复位完成：603F=0，警告位清除");
    }
    void Readback(const std::string& token){
        if(active_){km3_travel::ReadbackReply(token,false,"机身抬降正在动作，请停稳后回读");return;}
        bool ok=true;
        std::string result;
        try{
            km3_travel::Limit lock("pmp",travel_);
            for(unsigned n=1;n<=4;++n){
                if(!result.empty())result+="；";
                result+="轴"+std::to_string(n)+" ";
                try{
                    if(axes_[n].scale<=0)Calibration(n);
                    const auto sample=Read(n);
                    if(std::abs(sample.speed)>o_.speed_tolerance)
                        throw std::invalid_argument("未停稳");
                    travel_.MarkHardware(n);
                    PublishTravel(n,sample.position);
                    result+=std::to_string(sample.position*kExtendSign[n]/travel_scale_[n])+
                        " mm，状态字 "+Hex(sample.status);
                }catch(const std::exception& e){ok=false;result+=e.what();}
            }
        }catch(const std::exception& e){ok=false;result=e.what();}
        km3_travel::ReadbackReply(token,ok,result);
    }

    void HardwareZero(const std::string& selection){
        if(active_)throw std::invalid_argument("机身抬降正在运行，请停稳后归零");
        km3_travel::Limit lock("pmp",travel_);
        std::vector<unsigned> nodes;
        if(selection=="all")nodes={1,2,3,4};
        else if(selection.size()==1 && selection[0]>='1' && selection[0]<='4')nodes={unsigned(selection[0]-'0')};
        else throw std::invalid_argument("硬件归零轴号不合法");
        for(unsigned n:nodes){
            Calibration(n);
            const auto a=Read(n);
            poll(nullptr,0,80);
            const auto b=Read(n);
            if(std::abs(a.speed)>o_.speed_tolerance || std::abs(b.speed)>o_.speed_tolerance ||
               std::abs(std::int64_t(b.position)-a.position)>2)
                throw std::invalid_argument("节点"+std::to_string(n)+"未停稳，未执行硬件归零");
        }
        for(unsigned n:nodes){
            travel_.NewReference(n);
            if(Get(n,0x2002,2,1)!=0)throw std::invalid_argument("请先将驱动设为CiA402控制");
            VerifyPut(n,0x6098,1,35);
            VerifyPut(n,0x607C,4,0);
            VerifyPut(n,0x6060,1,6);
            if(Get(n,0x6061,1)!=6)throw Error("回原模式未确认");
            Enable(n);
            Put(n,0x6040,2,0x0F);
            Put(n,0x6040,2,0x1F);
            const auto deadline=Now()+3;
            for(;;){
                const auto sw=Get(n,0x6041,2);
                if(sw&(0x2000|8))throw Error("硬件归零报错");
                if((sw&0x1400)==0x1400)break;
                if(Now()>=deadline)throw Error("硬件归零未完成");
                poll(nullptr,0,10);
            }
            Put(n,0x6040,2,0x0F);
            const auto zero=Read(n);
            if(std::abs(double(zero.position)/axes_[n].scale)>o_.position_tolerance || std::abs(zero.speed)>o_.speed_tolerance)
                throw Error("节点"+std::to_string(n)+"硬件零点回读未确认");
            travel_.MarkHardware(n);
            PublishTravel(n,zero.position);
            km3_travel::LimitNotice("节点"+std::to_string(n)+"硬件零点已回读确认");
        }
    }
    void Start(Action a){
        if(active_&&!Stop("切换动作"))throw Error("原动作未确认停止");
        km3_travel::LimitNotice("—");
        km3_travel::Limit limits("pmp",travel_);
        if(limits.Active() && a.distance<=0){
            km3_travel::LimitNotice("已设置行程限位，请输入有限行程");
            throw std::invalid_argument("已设置行程限位，请输入有限行程");
        }
        a.id=++operation_;
        for(auto n:a.nodes)Calibration(n);
        std::vector<Sample>before;for(auto n:a.nodes){auto s=Read(n);if(std::abs(s.speed)>o_.speed_tolerance)throw Error("动作前电机未停稳");before.push_back(s);}
        std::vector<km3_travel::AxisLimit> bounds;
        bool limited=false;
        try {
            for(std::size_t i=0;i<a.nodes.size();++i){
                const auto n=a.nodes[i];
                const auto bound=limits.Get(n,kExtendSign[n]/axes_[n].scale);
                bounds.push_back(bound);
                const auto room=bound.Room(before[i].position,a.signs[i]);
                if(room==0)throw std::invalid_argument("节点"+std::to_string(n)+"已到达"+
                                                       bound.Endpoint(a.signs[i])+"限位，整组未运动");
                if(room<=Counts(a.distance,n)){
                    a.distance=std::min(a.distance,room/axes_[n].scale);
                    limited=true;
                }
            }
        } catch(const std::invalid_argument& error){
            km3_travel::LimitNotice(error.what());
            throw;
        }
        if(limited)km3_travel::LimitNotice("受行程限位约束，整组最多移动 "+std::to_string(a.distance)+" mm");
        // 先核实整个组，任何一轴不合格都不会触发其它轴。
        std::vector<std::int32_t>vel;
        for(std::size_t i=0;i<a.nodes.size();++i){auto n=a.nodes[i];auto v=Counts(a.speed,n);if(v<=0)throw Error("速度低于协议分辨率");vel.push_back(v);a.origins.push_back(before[i].position);auto delta=std::min<std::int64_t>(Counts(a.distance,n),bounds[i].Room(before[i].position,a.signs[i]));if(a.distance>0&&delta==0)throw Error("距离低于协议分辨率");auto target=std::int64_t(before[i].position)+a.signs[i]*std::int64_t(delta);if(target<INT32_MIN||target>INT32_MAX)throw Error("绝对目标越界");a.targets.push_back(target);}
        LogText("操作"+std::to_string(a.id)+"准备，速度="+std::to_string(a.speed)+"mm/s，距离="+(a.distance>0?std::to_string(a.distance)+"mm":"持续"));
        std::vector<Req> zeroes;for(auto n:a.nodes)zeroes.push_back({n,0x60FF,0,4,true,0});touched_=true;Batch(zeroes);for(auto n:a.nodes)if(Get(n,0x60FF,4)!=0)throw Error("成组使能前零速度未确认");
        for(std::size_t i=0;i<a.nodes.size();++i){auto n=a.nodes[i];if(Get(n,0x2002,2,1)!=0){touched_=true;Batch({{n,0x2002,1,2,true,0}});if(Get(n,0x2002,2,1)!=0)throw Error("CiA402控制方式未确认");}VerifyPut(n,0x6060,1,a.distance>0?1:3);if(Get(n,0x6061,1)!=(a.distance>0?1U:3U))throw Error("模式未确认");Enable(n);
            if(a.distance>0){VerifyPut(n,0x6081,4,vel[i]);auto accel=Counts(o_.accel,n);if(accel<=0)throw Error("加速度不可编码");VerifyPut(n,0x6083,4,accel);VerifyPut(n,0x6084,4,accel);}}
        for(auto n:a.nodes){auto s=Read(n);if((s.status&0x6F)!=0x27||s.mode!=(a.distance>0?1:3)||std::abs(s.speed)>o_.speed_tolerance)throw Error("成组触发前状态异常");}
        for(const auto n:a.nodes)if(!limits.Matches(n))throw Error("准备期间行程零点失效");
        limits_.emplace(std::move(limits));bounds_=std::move(bounds);limited_=limited;
        a.started=Now();a.previous=a.origins;a.paths.assign(a.nodes.size(),0);action_=a;active_=true;touched_=true;
        std::vector<Req>q;
        if(a.distance>0){
            // E06 6.3.4: bit5=1 selects immediate absolute-position update.
            // 0F/1F queues a waypoint and can leave paired axes on different old moves.
            for(auto n:a.nodes)q.push_back({n,0x6040,0,2,true,0x2F});
            Batch(q);
            for(auto n:a.nodes)WaitState(n,0x1000,0);
            q.clear();
            for(std::size_t i=0;i<a.nodes.size();++i)q.push_back({a.nodes[i],0x607A,0,4,true,static_cast<std::uint32_t>(a.targets[i])});
            Batch(q);
            for(std::size_t i=0;i<a.nodes.size();++i)
                if(Signed(Get(a.nodes[i],0x607A,4))!=a.targets[i])throw Error("成组目标位置读回不一致，未触发定位");
            q.clear();
            for(auto n:a.nodes)q.push_back({n,0x6040,0,2,true,0x3F});
            Batch(q);
            for(auto n:a.nodes)WaitState(n,0x1000,0x1000);
            q.clear();
            for(auto n:a.nodes)q.push_back({n,0x6040,0,2,true,0x2F});
            Batch(q);
            for(auto n:a.nodes)WaitState(n,0x1000,0);
        }
        else {for(std::size_t i=0;i<a.nodes.size();++i)q.push_back({a.nodes[i],0x60FF,0,4,true,static_cast<std::uint32_t>(a.signs[i]*vel[i])});Batch(q);}
        LogText("操作"+std::to_string(a.id)+"整组运动帧已连续下发，随后统一收ACK；并非硬件同步。");
    }
    void Record(std::size_t i,const Sample&s,const std::string&stage){auto&a=action_;auto n=a.nodes[i];a.paths[i]+=std::abs(double(std::int64_t(s.position)-a.previous[i]))/axes_[n].scale;a.previous[i]=s.position;std::ostringstream out;out<<std::fixed<<std::setprecision(5)<<"操作"<<a.id<<" "<<stage<<" 节点"<<n<<" 状态="<<Hex(s.status)<<" 编码器="<<s.position<<" 实测速度="<<s.speed<<"mm/s 目标计数="<<a.targets[i]<<" 本次位移="<<double(std::int64_t(s.position)-a.origins[i])/axes_[n].scale<<"mm 累计路程="<<a.paths[i]<<"mm";LogText(out.str());}
    void Poll(){
        auto&a=action_;std::vector<Sample>s;bool arrived=a.distance>0;
        for(std::size_t i=0;i<a.nodes.size();++i){auto n=a.nodes[i];auto x=Read(n);if((x.status&0x6F)!=0x27||x.mode!=(a.distance>0?1:3))throw Error("运动中使能/模式改变");if(!limits_->Matches(n)||bounds_[i].OutsideAfter(x.position,a.origins[i])){km3_travel::LimitNotice("越过行程限位或零点失效，执行快停");throw Error("越过行程限位或零点失效");}Record(i,x,"过程");arrived=arrived&&(x.status&0x400)&&std::abs(double(std::int64_t(x.position)-a.targets[i]))/axes_[n].scale<=o_.position_tolerance&&std::abs(x.speed)<=o_.speed_tolerance;s.push_back(x);}
        auto now=Now();bool bad=false;if(o_.sync_check&&now-a.started>o_.grace)for(std::size_t i=0;i+1<s.size();i+=2){auto n=a.nodes[i],m=a.nodes[i+1];double p=a.signs[i]*double(std::int64_t(s[i].position)-a.origins[i])/axes_[n].scale,r=a.signs[i+1]*double(std::int64_t(s[i+1].position)-a.origins[i+1])/axes_[m].scale;if(std::abs(p-r)>o_.position_gap+a.speed*o_.poll||std::abs(a.signs[i]*s[i].speed-a.signs[i+1]*s[i+1].speed)>std::max(o_.speed_gap,a.speed*.5))bad=true;}
        if(bad){if(a.bad_since==0)a.bad_since=now;if(now-a.bad_since>=o_.mismatch_time)throw Error("组内位置/速度持续偏差");}else a.bad_since=0;
        const double budget=o_.move_timeout>0?o_.move_timeout:(a.distance>0?std::max(30.0,a.distance/a.speed*3+15):0);if(budget>0&&now-a.started>budget)throw Error("运动超时，未确认到位");
        a.stable=arrived?a.stable+1:0;if(a.stable>=3){LogText("操作"+std::to_string(a.id)+"编码器连续反馈到位完成");active_=false;limits_.reset();if(limited_)km3_travel::LimitNotice("已到达行程限位，整组定位停止");Menu();}
    }
    bool Stop(const std::string&why)noexcept{
        bool ok=true; // 快停发送不依赖RX或日志，单轴异常不能跳过其它轴。
        for(unsigned n=1;n<=4;++n)try{bus_.Send(Frame(n,0x2B,0x6040,0,2));}catch(const std::exception&e){ok=false;std::cerr<<e.what()<<'\n';}
        SafeLog("操作"+std::to_string(operation_)+"全组快停："+why);
        const auto end=Now()+o_.stop_timeout;std::array<Sample,5>prior{};bool previous=false,confirmed=false;
        while(Now()<end&&!confirmed){bool good=true;std::array<Sample,5>current{};for(unsigned n=1;n<=4;++n)try{current[n]=Read(n,true);const auto sw=current[n].status;const bool inactive=(sw&0x4F)==0x40||(sw&0x6F)==0x21||(sw&0x6F)==0x23||(sw&0x6F)==7;if(!inactive||std::abs(current[n].speed)>o_.speed_tolerance)good=false;}catch(const std::exception&e){good=false;std::cerr<<e.what()<<'\n';}
            bool stable=previous&&good;if(stable)for(unsigned n=1;n<=4;++n){double tolerance=axes_[n].scale>0?o_.position_tolerance*axes_[n].scale:2;if(std::abs(double(std::int64_t(current[n].position)-prior[n].position))>tolerance)stable=false;}confirmed=stable;prior=current;previous=good;if(!confirmed)poll(nullptr,0,50);}
        if(active_)for(std::size_t i=0;i<action_.nodes.size();++i)try{if(confirmed)Record(i,prior[action_.nodes[i]],"停止最终反馈");else SafeLog("节点"+std::to_string(action_.nodes[i])+"最终速度/路程未知");}catch(...){ok=false;}
        active_=false;limits_.reset();SafeLog(confirmed&&ok?"停止已由连续位置/速度反馈确认。":"停止未确认，请现场检查。");return confirmed&&ok;
    }
    void Menu(){std::cout<<"\n1伸出(1/2轴) 2缩回(1/2轴) 3伸出(3/4轴) 4缩回(3/4轴) 5四轴全停 6四轴伸出 7四轴缩回 8单轴 9故障复位 0停止退出\n格式：编号 [速度mm/s [距离mm]]，无距离持续；默认速度"<<o_.speed<<"。\n单轴：8 节点 带符号速度 [距离]（伸出速度符号：1轴负、2轴正、3轴正、4轴负）。请输入并回车：\n";}
    km3_travel::Feedback travel_{"pmp"};
    std::optional<km3_travel::Limit> limits_;
    std::vector<km3_travel::AxisLimit> bounds_;
    bool limited_=false;
    std::array<double,5>travel_scale_{};
    double next_travel_=0;
    unsigned travel_node_=1;
    std::string travel_drive_event_;
    Options o_;Log&log_;Bus bus_;std::array<Axis,5>axes_{};bool touched_=false,active_=false;unsigned operation_=0;Action action_;
};
void Help(){std::cout<<"PMP4010B四轴菜单测试，六叶树类型41/index0/ch1经典1M。\n1/2操作1、2号轴伸缩，3/4操作3、4号轴伸缩，5全停，6/7四轴伸缩，8节点 带符号速度 [距离]，9四节点故障复位，0退出。\n编号 [速度mm/s [距离mm]]，默认5mm/s、无距离持续。\n--index 0..63 --mm-per-rev N（电机轴每转毫米，默认工程设置4） --speed N --accel N\n--position-gap mm（默认2） --speed-gap mm/s（默认2或目标50%较大者） --mismatch-time 秒（1.5） --grace 秒（1） --no-sync-check\n--position-tolerance mm（0.2） --speed-tolerance mm/s（0.3） --poll 秒（0.2） --sdo-timeout 秒（0.3） --stop-timeout 秒（8） --move-timeout 秒（0自动）\n--test-socket PATH（仅离线16byte CAN frame DGRAM，不加载SDK） --sdk PATH --log-file PATH\n日志固定追加/root/test/docs/pmp4010_操作记录.txt。先全部准备、再成组发帧后收ACK；CANopen逐帧不是硬件同步。\n校准必读608F/6091，606C按2006:12换算；不猜标定、不自动清603F。停止/通信异常不重放运动。\nUSB模块禁止与P65/IM程序独立进程同时占用。\n";}
}
int main(int argc,char**argv){std::cout<<std::unitbuf;try{Options o;for(int i=1;i<argc;++i){std::string k=argv[i];if(k=="--help"||k=="-h"){Help();return 0;}if(k=="--no-sync-check"){o.sync_check=false;continue;}if(i+1>=argc)throw Error("缺参数");std::string v=argv[++i];if(k=="--test-socket")o.test_socket=v;else if(k=="--sdk")o.sdk=v;else if(k=="--log-file")o.log_file=v;else{double n=Number(v);if(k=="--index"||k=="--index="){if(n<0||n>63||std::floor(n)!=n)throw Error("索引须0..63整数");o.index=n;}else if(k=="--move-timeout"){if(n<0)throw Error("时限须非负");o.move_timeout=n;}else{if(n<=0)throw Error("参数须大于0");if(k=="--mm-per-rev")o.mm_per_rev=n;else if(k=="--speed")o.speed=n;else if(k=="--accel")o.accel=n;else if(k=="--position-gap")o.position_gap=n;else if(k=="--speed-gap")o.speed_gap=n;else if(k=="--mismatch-time")o.mismatch_time=n;else if(k=="--grace")o.grace=n;else if(k=="--position-tolerance")o.position_tolerance=n;else if(k=="--speed-tolerance")o.speed_tolerance=n;else if(k=="--poll")o.poll=n;else if(k=="--sdo-timeout")o.timeout=n;else if(k=="--stop-timeout")o.stop_timeout=n;else throw Error("未知选项："+k);}}}
    struct sigaction a{};a.sa_handler=Signal;sigemptyset(&a.sa_mask);for(int s:{SIGINT,SIGTERM,SIGHUP})sigaction(s,&a,nullptr);signal(SIGPIPE,SIG_IGN);Log log;log.Open(o.log_file);App app(o,log);return app.Run();}catch(const std::exception&e){std::cerr<<"错误："<<e.what()<<'\n';return 1;}}
