#include "km3/hal/serial_rs485_device.hpp"
#include "km3/hal/modbus_codec.hpp"
#include "km3/clock.hpp"
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/serial.h>

namespace km3 {
namespace {
speed_t Baud(std::uint32_t value) {
    switch(value) {
    case 1200:return B1200;case 2400:return B2400;case 4800:return B4800;case 9600:return B9600;
    case 19200:return B19200;case 38400:return B38400;case 57600:return B57600;
    case 115200:return B115200;case 230400:return B230400;
    // OID 编码器固定 2.5 Mbaud（raw 只读事务），缺这一档编码器串口打不开。
    case 2500000:return B2500000;default:return 0;
    }
}
// 把内核 485 状态机显式关掉并回读核对。
// 端口本身没有 485 配置能力（ioctl 不存在）时视为已满足：这类 UART 根本没有内核
// 状态机，方向完全由外部收发器负责，正是 TransceiverAuto 要的形态。
// 能读能写但关不掉、或关掉后回读仍是启用，一律失败——不留"看着能用"的中间态。
bool DisableKernelRs485(int fd) {
    serial_rs485 current{};
    if(ioctl(fd,TIOCGRS485,&current)<0)
        return errno==ENOTTY || errno==EINVAL;
    if(current.flags&SER_RS485_ENABLED) {
        serial_rs485 off{};off.flags=0;
        if(ioctl(fd,TIOCSRS485,&off)<0)return false;
    }
    serial_rs485 after{};
    if(ioctl(fd,TIOCGRS485,&after)<0)return false;
    return (after.flags&SER_RS485_ENABLED)==0;
}
Status Wait(int fd,short events,std::uint64_t deadline) {
    for(;;) {
        const auto now=MonotonicUs();if(now>=deadline)return Status(ErrorCode::ECommandTimeout);
        const auto ms=(deadline-now+999U)/1000U;
        pollfd item{fd,events,0};const int rc=poll(&item,1,static_cast<int>(ms>INT_MAX?INT_MAX:ms));
        if(rc<0 && errno==EINTR)continue;
        if(rc==0)return Status(ErrorCode::ECommandTimeout);
        if(rc<0 || (item.revents&(POLLERR|POLLNVAL)))return Status(ErrorCode::EDeviceError);
        if(item.revents&events)return Status::Ok();
        if(item.revents&POLLHUP)return Status(ErrorCode::EDeviceOffline);
    }
}
Status Delay(std::uint64_t us,std::uint64_t deadline) {
    const auto end=MonotonicUs()+us;
    while(MonotonicUs()<end) {
        const auto now=MonotonicUs();if(now>=deadline)return Status(ErrorCode::ECommandTimeout);
        const auto until=end<deadline?end:deadline;
        const auto delay=until>now?until-now:0;
        timespec t{static_cast<time_t>(delay/1000000),static_cast<long>((delay%1000000)*1000)};
        if(nanosleep(&t,nullptr)<0 && errno!=EINTR)return Status(ErrorCode::EDeviceError);
    }
    return MonotonicUs()<=deadline?Status::Ok():Status(ErrorCode::ECommandTimeout);
}
}
SerialRs485Device::SerialRs485Device(std::string logical,std::string path,Rs485Backend backend,SerialConfig config,SerialDirectionMode direction)
    :logical_(std::move(logical)),path_(std::move(path)),backend_(backend),config_(config),direction_(direction) {}
SerialRs485Device::~SerialRs485Device() { Close(); }
Status SerialRs485Device::Open() noexcept {
    if(poisoned_)return Status(ErrorCode::ECommandRejected);
    if(fd_>=0)return Status(ErrorCode::EDeviceBusy);
    const auto baud=Baud(config_.baudrate);
    if(!baud || config_.read_timeout_ms<=0 || config_.read_timeout_ms>60000 || config_.direction_delay_us<0 || config_.direction_delay_us>1000000 ||
        config_.data_bits<5 || config_.data_bits>8 || (config_.stop_bits!=1 && config_.stop_bits!=2) ||
        (config_.parity!='N' && config_.parity!='E' && config_.parity!='O'))return Status(ErrorCode::EInvalidConfig);
    char resolved[PATH_MAX]{};
    if(!realpath(path_.c_str(),resolved))return Status(ErrorCode::ENotFound);
    if(direction_==SerialDirectionMode::PseudoTerminal) {
        const std::string name(resolved);
        if(name.rfind("/dev/pts/",0)!=0 || name.size()<=9)return Status(ErrorCode::EInvalidConfig);
        for(std::size_t i=9;i<name.size();++i)if(name[i]<'0'||name[i]>'9')return Status(ErrorCode::EInvalidConfig);
    }
    fd_=open(resolved,O_RDWR|O_NOCTTY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);
    if(fd_<0)return Status(ErrorCode::EDeviceError);
    auto fail=[&](){Close();return Status(ErrorCode::EDeviceError);};
    termios attributes{};if(tcgetattr(fd_,&attributes)<0)return fail();
    cfmakeraw(&attributes);attributes.c_cflag|=CLOCAL|CREAD;attributes.c_cflag&=~(CSIZE|PARENB|PARODD|CSTOPB|CRTSCTS);
    switch(config_.data_bits){case 5:attributes.c_cflag|=CS5;break;case 6:attributes.c_cflag|=CS6;break;case 7:attributes.c_cflag|=CS7;break;default:attributes.c_cflag|=CS8;}
    if(config_.parity!='N')attributes.c_cflag|=PARENB;
    if(config_.parity=='O')attributes.c_cflag|=PARODD;
    if(config_.stop_bits==2)attributes.c_cflag|=CSTOPB;
    attributes.c_cc[VMIN]=0;attributes.c_cc[VTIME]=0;
    if(cfsetispeed(&attributes,baud)<0 || cfsetospeed(&attributes,baud)<0 || tcsetattr(fd_,TCSANOW,&attributes)<0)return fail();
    // 内核方向档设 485 状态机；TransceiverAuto 正好相反，必须把内核状态机显式关掉：
    // 上一次打开（旧版本、stty、别的进程）留下的 485 配置一直挂在 tty 上，不清就从
    // 第一帧起卡在"未发完"——2026-11-19 真机证实（残留 flags=0x3 时首帧必超时，
    // 清掉后 50/50 帧通过）。两种模式都要求能真的打开这个 tty，下面 tcflush/TIOCEXCL
    // 的失败照旧拒绝，不存在"忽略失败但照样说可用"的路径。
    if(direction_==SerialDirectionMode::KernelRs485) {
        serial_rs485 rs{};rs.flags=SER_RS485_ENABLED|SER_RS485_RTS_ON_SEND;
        rs.delay_rts_before_send = static_cast<std::uint32_t>((config_.direction_delay_us+999)/1000);
        rs.delay_rts_after_send = static_cast<std::uint32_t>((config_.direction_delay_us+999)/1000);
        // 内核控制发送/接收方向；硬件不支持则拒绝，不猜GPIO或偷用全双工。
        if(ioctl(fd_,TIOCSRS485,&rs)<0)return fail();
    } else if(direction_==SerialDirectionMode::TransceiverAuto) {
        if(!DisableKernelRs485(fd_))return fail();
    }
    if(tcflush(fd_,TCIOFLUSH)<0 || ioctl(fd_,TIOCEXCL)<0)return fail();
    return Status::Ok();
}
Status SerialRs485Device::Close() noexcept {if(fd_>=0){ioctl(fd_,TIOCNXCL);close(fd_);fd_=-1;}return Status::Ok();}
Status SerialRs485Device::RecoverSession() {
    // 只重建被毒化的会话；正常的句柄不动，避免把别人的在途事务一起打断。
    if(!poisoned_)return Status::Ok();
    Close();
    poisoned_=false;
    const auto reopened=Open();
    if(!reopened.ok()){poisoned_=true;return reopened;}
    // 打开时已 TCIFLUSH；静默期内到达的残帧同样不能留到新会话，这里再排一次。
    if(tcflush(fd_,TCIOFLUSH)<0){poisoned_=true;Close();return Status(ErrorCode::EDeviceError);}
    ++stats_.sessions_recovered;
    return Status::Ok();
}
DeviceStatus SerialRs485Device::StatusOf() const {
    DeviceStatus s;s.state=poisoned_?DeviceStatusEnum::Error:(fd_>=0?DeviceStatusEnum::Open:DeviceStatusEnum::Closed);
    s.last_ok_us=stats_.last_ok_us;s.error_count=stats_.timeouts+stats_.crc_errors+stats_.framing_errors;
    if(poisoned_)s.detail="事务失配或超时；禁止重试，需外部确认对端清空后新建对象";
    return s;
}
Status SerialRs485Device::Poison(ErrorCode code) {
    poisoned_=true;if(code==ErrorCode::ECommandTimeout)++stats_.timeouts;
    else if(code==ErrorCode::EVerifyFailed)++stats_.crc_errors;else ++stats_.framing_errors;
    return Status(code);
}
Status SerialRs485Device::WriteAndDrain(const std::vector<std::uint8_t>& bytes,std::uint64_t deadline) {
    std::size_t sent=0;
    while(sent<bytes.size()) {
        auto wait=Wait(fd_,POLLOUT,deadline);if(!wait.ok())return wait;
        const auto n=write(fd_,bytes.data()+sent,bytes.size()-sent);
        if(n<0 && (errno==EINTR || errno==EAGAIN))continue;
        if(n<=0)return Status(ErrorCode::EDeviceError);
        sent+=static_cast<std::size_t>(n);
    }
    // 有截止期限的TX drain：先内核队列，再物理发送移位器。不能调用可能无限等的tcdrain。
    // TIOCSERGETLSR/SER_TEMT 只在设过内核 485 状态机时才有意义；TransceiverAuto 与伪终端
    // 只判 TIOCOUTQ，否则会在"收发器自己换向"的端口上永远等不到 TEMT。
    for(;;) {
        int queued=0;if(ioctl(fd_,TIOCOUTQ,&queued)<0)return Status(ErrorCode::EDeviceError);
        bool empty=queued==0;
        if(empty && direction_==SerialDirectionMode::KernelRs485) {
            int bits=0;if(ioctl(fd_,TIOCSERGETLSR,&bits)<0)return Status(ErrorCode::EDeviceError);
            empty=(bits&TIOCSER_TEMT)!=0;
        }
        if(empty)break;
        auto status=Delay(100,deadline);if(!status.ok())return status;
    }
    return Delay(static_cast<std::uint64_t>(config_.direction_delay_us),deadline);
}
Result<std::vector<std::uint8_t>> SerialRs485Device::Exchange(const std::vector<std::uint8_t>& bytes,std::size_t length,bool is_modbus) {
    if(poisoned_)return Result<std::vector<std::uint8_t>>::Err(ErrorCode::ECommandRejected);
    if(fd_<0)return Result<std::vector<std::uint8_t>>::Err(ErrorCode::EDeviceOffline);
    if(bytes.empty() || bytes.size()>256 || length>256)return Result<std::vector<std::uint8_t>>::Err(ErrorCode::EInvalidRequest);
    const auto deadline=MonotonicUs()+static_cast<std::uint64_t>(config_.read_timeout_ms)*1000U;
    // 未发前已有输入意味着归属不明；不flush后假装下一应答可信。
    pollfd prior{fd_,POLLIN,0};if(poll(&prior,1,0)>0 && (prior.revents&POLLIN))return Result<std::vector<std::uint8_t>>::Err(Poison(ErrorCode::EVerifyFailed).code());
    ++stats_.tx_transactions;
    auto status=WriteAndDrain(bytes,deadline);if(!status.ok())return Result<std::vector<std::uint8_t>>::Err(Poison(status.code()).code());
    std::vector<std::uint8_t> result;result.reserve(length);
    while(result.size()<length) {
        status=Wait(fd_,POLLIN,deadline);if(!status.ok())return Result<std::vector<std::uint8_t>>::Err(Poison(status.code()).code());
        std::uint8_t buffer[256];const auto n=read(fd_,buffer,length-result.size());
        if(n<0 && (errno==EINTR||errno==EAGAIN))continue;
        if(n<=0)return Result<std::vector<std::uint8_t>>::Err(Poison(ErrorCode::EDeviceOffline).code());
        result.insert(result.end(),buffer,buffer+n);
        if(is_modbus && result.size()>=2 && (result[1]&0x80U))length=5;
    }
    if(result.size()!=length)return Result<std::vector<std::uint8_t>>::Err(Poison(ErrorCode::EVerifyFailed).code());
    if(length){++stats_.rx_transactions;if(!is_modbus)stats_.last_ok_us=MonotonicUs();}
    return Result<std::vector<std::uint8_t>>::Ok(std::move(result));
}
Result<std::vector<std::uint8_t>> SerialRs485Device::Transact(const std::vector<std::uint8_t>& request,std::size_t length) {
    if(length==0)return Result<std::vector<std::uint8_t>>::Err(ErrorCode::EInvalidRequest);
    // FC0F 使用标准 Modbus 异常帧长度（5字节）；其余原始事务保持固定长度。
    const bool coil_batch = request.size() >= 10 && request[0] >= 1 && request[0] <= 247 &&
        request[1] == 0x0f && length == 8 && modbus::VerifyCrc(request) &&
        (static_cast<unsigned>(request[4]) * 256U + request[5]) >= 1U &&
        (static_cast<unsigned>(request[4]) * 256U + request[5]) <= 1968U &&
        static_cast<unsigned>(request[2]) * 256U + request[3] +
            static_cast<unsigned>(request[4]) * 256U + request[5] <= 65536U &&
        request[6] == (static_cast<unsigned>(request[4]) * 256U + request[5] + 7U) / 8U &&
        request.size() == 9U + request[6];
    auto response = Exchange(request,length,coil_batch);
    if (!coil_batch || !response.ok()) return response;
    const auto& frame = response.value();
    const bool valid_exception = frame.size() == 5 && frame[0] == request[0] &&
        frame[1] == 0x8f && frame[2] != 0 && modbus::VerifyCrc(frame);
    const bool valid_echo = frame.size() == 8 && modbus::VerifyCrc(frame) &&
        frame[0] == request[0] && frame[1] == request[1] &&
        frame[2] == request[2] && frame[3] == request[3] &&
        frame[4] == request[4] && frame[5] == request[5];
    if (!valid_exception && !valid_echo)
        return Result<std::vector<std::uint8_t>>::Err(Poison(ErrorCode::EVerifyFailed).code());
    if (valid_echo) stats_.last_ok_us = MonotonicUs();
    return response;
}
Status SerialRs485Device::WriteOnly(const std::vector<std::uint8_t>& bytes) {
    auto result=Exchange(bytes,0,false);return result.ok()?Status::Ok():Status(result.code());
}
Result<ModbusResponse> SerialRs485Device::ModbusRead(std::uint8_t addr,ModbusFunction function,std::uint16_t reg,std::uint16_t count) {
    auto request=modbus::EncodeRead(addr,function,reg,count);if(!request.ok())return Result<ModbusResponse>::Err(request.code());
    const auto start=MonotonicUs();auto response=Exchange(request.value(),5+2*count,true);if(!response.ok())return Result<ModbusResponse>::Err(response.code());
    auto decoded=modbus::DecodeRead(response.value(),addr,function,count);
    if(!decoded.ok()){if(decoded.code()!=ErrorCode::ECommandRejected)Poison(decoded.code());return decoded;}
    stats_.last_ok_us=MonotonicUs();decoded.value().round_trip_us=stats_.last_ok_us-start;return decoded;
}
Status SerialRs485Device::ModbusWrite(std::uint8_t addr,ModbusFunction function,std::uint16_t reg,const std::vector<std::uint16_t>& values) {
    auto request=modbus::EncodeWrite(addr,function,reg,values);if(!request.ok())return Status(request.code());
    auto response=Exchange(request.value(),8,true);if(!response.ok())return Status(response.code());
    auto status=modbus::VerifyWrite(response.value(),request.value());
    if(!status.ok() && status.code()!=ErrorCode::ECommandRejected)Poison(status.code());
    if(status.ok())stats_.last_ok_us=MonotonicUs();
    return status;
}
}
