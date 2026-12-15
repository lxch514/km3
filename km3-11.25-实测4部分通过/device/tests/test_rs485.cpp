#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fcntl.h>
#include <memory>
#include <poll.h>
#include <thread>
#include <unistd.h>
#include "km3/clock.hpp"
#include "km3/hal/modbus_codec.hpp"
#include "km3/hal/mock_devices.hpp"
#include "km3/hal/serial_rs485_device.hpp"
#include "test_harness.hpp"
using namespace km3;
namespace {
struct Pty {
    int master=-1;std::string slave;
    Pty(){master=posix_openpt(O_RDWR|O_NOCTTY|O_CLOEXEC);if(master>=0&&grantpt(master)==0&&unlockpt(master)==0){char name[256]{};if(ptsname_r(master,name,sizeof(name))==0)slave=name;}}
    ~Pty(){if(master>=0)close(master);}
};
std::vector<std::uint8_t> Request(int master,std::size_t count=8){
    std::vector<std::uint8_t> bytes;const auto end=MonotonicUs()+1000000;
    while(bytes.size()<count&&MonotonicUs()<end){pollfd p{master,POLLIN,0};if(poll(&p,1,20)<=0)continue;std::uint8_t b[256];const auto n=read(master,b,count-bytes.size());if(n>0)bytes.insert(bytes.end(),b,b+n);else break;}return bytes;
}
std::vector<std::uint8_t> Reply(std::uint8_t address=1){std::vector<std::uint8_t> response{address,3,2,0x12,0x34};modbus::AppendCrc(response);return response;}
SerialConfig Config(int timeout=250){SerialConfig c;c.read_timeout_ms=timeout;c.direction_delay_us=0;return c;}
}
KM3_TEST(shared_modbus_codec_has_known_crc_limits_and_exact_ack_checks) {
    auto read=modbus::EncodeRead(1,ModbusFunction::ReadHoldingRegisters,0,1);KM3_REQUIRE(read.ok());
    KM3_CHECK(read.value()==std::vector<std::uint8_t>({1,3,0,0,0,1,0x84,0x0a}));
    KM3_CHECK(!modbus::EncodeRead(0,ModbusFunction::ReadHoldingRegisters,0,1).ok());
    KM3_CHECK(!modbus::EncodeRead(1,ModbusFunction::ReadHoldingRegisters,65535,2).ok());
    KM3_CHECK(!modbus::EncodeWrite(1,ModbusFunction::WriteSingleRegister,0,{1,2}).ok());
    auto write=modbus::EncodeWrite(1,ModbusFunction::WriteSingleRegister,5,{7});KM3_REQUIRE(write.ok());KM3_CHECK(modbus::VerifyWrite(write.value(),write.value()).ok());
    auto wrong=write.value();wrong[3]=6;wrong.resize(6);modbus::AppendCrc(wrong);KM3_CHECK(!modbus::VerifyWrite(wrong,write.value()).ok());
    auto response=Reply();KM3_CHECK(modbus::DecodeRead(response,1,ModbusFunction::ReadHoldingRegisters,1).ok());
    response.back()^=1;KM3_CHECK(modbus::DecodeRead(response,1,ModbusFunction::ReadHoldingRegisters,1).code()==ErrorCode::EVerifyFailed);
}
KM3_TEST(pty_partial_response_is_collected_within_one_absolute_deadline) {
    Pty p;KM3_REQUIRE(!p.slave.empty());SerialRs485Device device("fixture.serial",p.slave,Rs485Backend::NativeSerial,Config(),SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(device.Open().ok());std::atomic<bool> request_ok{false};
    std::thread peer([&]{auto req=Request(p.master);request_ok=modbus::VerifyCrc(req);auto reply=Reply();for(auto byte:reply){write(p.master,&byte,1);std::this_thread::sleep_for(std::chrono::milliseconds(1));}});
    auto result=device.ModbusRead(1,ModbusFunction::ReadHoldingRegisters,0,1);peer.join();
    KM3_CHECK(request_ok);KM3_REQUIRE(result.ok());KM3_CHECK_EQ(result.value().registers[0],std::uint16_t{0x1234});KM3_CHECK(result.value().round_trip_us>0);
    KM3_CHECK_EQ(device.Stats().tx_transactions,std::uint64_t{1});KM3_CHECK(!device.IsPoisoned());
}
KM3_TEST(modbus_exception_is_explicit_failure_and_does_not_fake_a_write_ack) {
    Pty p;KM3_REQUIRE(!p.slave.empty());SerialRs485Device device("fixture.serial",p.slave,Rs485Backend::NativeSerial,Config(),SerialDirectionMode::PseudoTerminal);KM3_REQUIRE(device.Open().ok());
    std::thread peer([&]{Request(p.master);std::vector<std::uint8_t> exception{1,0x86,2};modbus::AppendCrc(exception);write(p.master,exception.data(),exception.size());Request(p.master);auto reply=Reply();write(p.master,reply.data(),reply.size());});
    auto status=device.ModbusWrite(1,ModbusFunction::WriteSingleRegister,0,{1});auto read=device.ModbusRead(1,ModbusFunction::ReadHoldingRegisters,0,1);peer.join();
    KM3_CHECK(status.code()==ErrorCode::ECommandRejected);KM3_CHECK(!device.IsPoisoned());KM3_CHECK(read.ok());
}
KM3_TEST(crc_or_wrong_address_poison_the_connection_instead_of_retrying) {
    for(bool wrong_address:{false,true}){
        Pty p;KM3_REQUIRE(!p.slave.empty());SerialRs485Device device("fixture.serial",p.slave,Rs485Backend::NativeSerial,Config(),SerialDirectionMode::PseudoTerminal);KM3_REQUIRE(device.Open().ok());
        std::thread peer([&]{Request(p.master);auto reply=Reply(wrong_address?2:1);if(!wrong_address)reply.back()^=1;write(p.master,reply.data(),reply.size());});
        auto result=device.ModbusRead(1,ModbusFunction::ReadHoldingRegisters,0,1);peer.join();KM3_CHECK(!result.ok());KM3_CHECK(result.code()==ErrorCode::EVerifyFailed);KM3_CHECK(device.IsPoisoned());
        auto retry=device.ModbusRead(1,ModbusFunction::ReadHoldingRegisters,0,1);KM3_CHECK(retry.code()==ErrorCode::ECommandRejected);KM3_CHECK_EQ(device.Stats().tx_transactions,std::uint64_t{1});
    }
}
KM3_TEST(timeout_late_same_address_response_cannot_satisfy_a_new_transaction) {
    Pty p;KM3_REQUIRE(!p.slave.empty());SerialRs485Device device("fixture.serial",p.slave,Rs485Backend::NativeSerial,Config(25),SerialDirectionMode::PseudoTerminal);KM3_REQUIRE(device.Open().ok());
    std::thread peer([&]{Request(p.master);std::this_thread::sleep_for(std::chrono::milliseconds(70));auto reply=Reply();write(p.master,reply.data(),reply.size());});
    const auto start=MonotonicUs();auto timed=device.ModbusRead(1,ModbusFunction::ReadHoldingRegisters,0,1);const auto elapsed=MonotonicUs()-start;
    auto retry=device.ModbusRead(1,ModbusFunction::ReadHoldingRegisters,0,1);peer.join();
    KM3_CHECK(timed.code()==ErrorCode::ECommandTimeout);KM3_CHECK(elapsed<500000);KM3_CHECK(retry.code()==ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(device.Stats().tx_transactions,std::uint64_t{1});KM3_CHECK(device.Close().ok());KM3_CHECK(device.Open().code()==ErrorCode::ECommandRejected);
}
KM3_TEST(write_requires_verified_matching_echo_and_mock_uses_the_same_codec) {
    Pty p;KM3_REQUIRE(!p.slave.empty());SerialRs485Device device("fixture.serial",p.slave,Rs485Backend::NativeSerial,Config(),SerialDirectionMode::PseudoTerminal);KM3_REQUIRE(device.Open().ok());
    std::atomic<bool> valid_request{false};std::thread peer([&]{auto request=Request(p.master);valid_request=modbus::VerifyCrc(request);write(p.master,request.data(),request.size());});
    auto result=device.ModbusWrite(1,ModbusFunction::WriteSingleRegister,10,{22});peer.join();KM3_CHECK(valid_request);KM3_CHECK(result.ok());
    MockRs485Device mock("fixture.mock",Rs485Backend::NativeSerial,Config());KM3_REQUIRE(mock.Open().ok());KM3_REQUIRE(mock.ModbusWrite(1,ModbusFunction::WriteSingleRegister,10,{22}).ok());
    auto request=modbus::EncodeWrite(1,ModbusFunction::WriteSingleRegister,10,{22});KM3_CHECK(mock.SentBytes().back()==request.value());
    mock.Faults().crc_error=true;KM3_CHECK(mock.ModbusWrite(1,ModbusFunction::WriteSingleRegister,10,{99}).code()==ErrorCode::EVerifyFailed);
    mock.Faults().crc_error=false;auto old=mock.ModbusRead(1,ModbusFunction::ReadHoldingRegisters,10,1);KM3_REQUIRE(old.ok());KM3_CHECK_EQ(old.value().registers[0],std::uint16_t{22});
}
KM3_TEST(mismatched_write_echo_and_partial_timeout_are_not_success) {
    for(bool partial:{false,true}){
        Pty p;KM3_REQUIRE(!p.slave.empty());SerialRs485Device device("fixture.serial",p.slave,Rs485Backend::NativeSerial,Config(40),SerialDirectionMode::PseudoTerminal);KM3_REQUIRE(device.Open().ok());
        std::thread peer([&]{auto request=Request(p.master);if(partial)write(p.master,request.data(),3);else{request[3]^=1;request.resize(6);modbus::AppendCrc(request);write(p.master,request.data(),request.size());}});
        auto result=device.ModbusWrite(1,ModbusFunction::WriteSingleRegister,10,{22});peer.join();KM3_CHECK(!result.ok());KM3_CHECK(device.IsPoisoned());
    }
}
KM3_TEST(pty_mode_rejects_non_pty_before_opening_a_physical_device) {
    SerialRs485Device device("fixture.invalid","/dev/null",Rs485Backend::NativeSerial,Config(),SerialDirectionMode::PseudoTerminal);
    KM3_CHECK(device.Open().code()==ErrorCode::EInvalidConfig);KM3_CHECK(!device.IsOpen());
}
// 收发器自动换向档：不设内核 485 状态机，连续多帧收发都不卡在排空判据上。
// 伪终端没有 485 状态机，这一档若还去设 TIOCSRS485，Open 就会失败；
// 排空若还去查 TIOCSERGETLSR，第二帧起就会等不到 TEMT。
KM3_TEST(transceiver_auto_skips_kernel_direction_and_survives_many_frames) {
    Pty p;KM3_REQUIRE(!p.slave.empty());
    SerialRs485Device device("fixture.serial",p.slave,Rs485Backend::NativeSerial,Config(),SerialDirectionMode::TransceiverAuto);
    KM3_REQUIRE(device.Open().ok());
    constexpr int kFrames=32;std::atomic<int> served{0};
    std::thread peer([&]{for(int i=0;i<kFrames;++i){auto request=Request(p.master);if(request.size()!=8U)break;auto reply=Reply();if(write(p.master,reply.data(),reply.size())!=static_cast<ssize_t>(reply.size()))break;++served;}});
    int completed=0;
    for(int i=0;i<kFrames;++i){auto result=device.ModbusRead(1,ModbusFunction::ReadHoldingRegisters,0,1);if(!result.ok()||result.value().registers[0]!=std::uint16_t{0x1234})break;++completed;}
    peer.join();
    KM3_CHECK_EQ(completed,kFrames);KM3_CHECK_EQ(served.load(),kFrames);
    KM3_CHECK_EQ(device.Stats().tx_transactions,std::uint64_t{kFrames});KM3_CHECK(!device.IsPoisoned());
}
// 内核档仍然要求真的拿到 485 状态机：伪终端上打开必须失败，不能忽略 ioctl 失败。
KM3_TEST(kernel_direction_mode_refuses_a_port_without_kernel_485_state_machine) {
    Pty p;KM3_REQUIRE(!p.slave.empty());
    SerialRs485Device device("fixture.serial",p.slave,Rs485Backend::NativeSerial,Config(),SerialDirectionMode::KernelRs485);
    KM3_CHECK(device.Open().code()==ErrorCode::EDeviceError);KM3_CHECK(!device.IsOpen());
}
KM3_TEST_MAIN()
