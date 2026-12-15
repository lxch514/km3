// Actual executable regression: structurally valid config reaches Host metadata
// preflight. The software model on physical inventory is rejected before HAL.
#include "km3/config.hpp"
#include "km3/driver_host.hpp"
#include "km3/hal/mock_devices.hpp"
#include "km3/middleware/runtime_pipeline.hpp"
#include "test_harness.hpp"
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <sched.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>
#include <thread>
#include <chrono>
namespace {
std::string controller;

}
KM3_TEST(actual_main_preserves_host_invalid_config_after_legal_config_before_hal){
    char temp[]="/tmp/km3-startup-XXXXXX";const auto* created=::mkdtemp(temp);KM3_REQUIRE(created);
    const std::string dir=created;
    nlohmann::json json;std::ifstream input(std::string(KM3_REPO_ROOT)+"/device/config/device.json");input>>json;
    json["device"]["id"]="km3-startup-test-1";
    json["network"]["server_url"]="wss://localhost/api/v1/device/ws";
    json["network"]["listen_address"]="127.0.0.1";json["network"]["direct_allowed_peers"]={"127.0.0.1"};json["network"]["listen_port"]=19239;
    json["storage"]["data_root"]=dir;json["storage"]["recording_root"]=dir+"/recordings";
    json["security"]={{"authorized_users_file",dir+"/trust"},{"device_key_file",dir+"/key"},{"replay_state_file",dir+"/replay"}};
    json["ipc"]={{"command_endpoint","ipc://"+dir+"/command"},{"state_endpoint","ipc://"+dir+"/state"},{"video_endpoint","ipc://"+dir+"/video"}};
    cpu_set_t mask;CPU_ZERO(&mask);KM3_REQUIRE(sched_getaffinity(0,sizeof(mask),&mask)==0);
    std::vector<int> cpus;for(int i=0;i<CPU_SETSIZE && cpus.size()<2;++i)if(CPU_ISSET(i,&mask))cpus.push_back(i);
    KM3_REQUIRE(cpus.size()==2);json["runtime"]["rt_cpus"]={cpus[0]};json["runtime"]["boundary_cpus"]={cpus[1]};json["runtime"]["require_realtime"]=false;
    for(const char* group:{"rs485","rs485_usb","can","usb_can"})json["bus"][group]=nlohmann::json::array();
    json["bus"]["can"].push_back({{"logical","startup.physical"},{"iface","p3f-no-can"},{"protocol","raw"},{"bitrate",1000000}});
    json["instances"][0]["bus"]="startup.physical";
    const auto path=dir+"/device.json";{std::ofstream out(path);out<<json.dump();}
    auto cfg=km3::LoadConfigFile(path);std::printf("startup fixture path=%s loaded=%s\n",path.c_str(),km3::ToString(cfg.code()));KM3_REQUIRE(cfg.ok());KM3_CHECK(km3::ValidateConfig(cfg.value()).ok());KM3_CHECK(km3::ValidateRuntimeConfig(cfg.value()).ok());KM3_CHECK(km3::ValidateDriverConfig(cfg.value()).ok());
    // Same real constructor, explicit owned counter: actual Host.Start fails
    // metadata preflight, rather than a hand-injected exception or formatter.
    km3::middleware::RtBridge bridge(km3::control::SafetyThresholds{});km3::driver::BootId boot{};boot.bytes[0]=1;
    // Counter survives owned factory destruction on the failing constructor.
    struct SharedCounterFactory final : km3::driver::HostTransportFactory {
        unsigned& count;explicit SharedCounterFactory(unsigned& c):count(c){}
        km3::Result<std::unique_ptr<km3::ICanDevice>> CreateCan(const km3::BusEndpoint&)override{++count;return km3::Result<std::unique_ptr<km3::ICanDevice>>::Err(km3::ErrorCode::EInternal);}
        km3::Result<std::unique_ptr<km3::IRs485Device>> CreateSerial(const km3::BusEndpoint&)override{++count;return km3::Result<std::unique_ptr<km3::IRs485Device>>::Err(km3::ErrorCode::EInternal);}
    };
    unsigned calls=0;bool typed=false;
    try{km3::middleware::RuntimePipeline pipeline(cfg.value(),bridge,boot,1024,{}, {},std::make_unique<SharedCounterFactory>(calls));}
    catch(const km3::middleware::RuntimePipelineStartError& e){typed=true;KM3_CHECK(e.Stage()==km3::middleware::RuntimePipelineStartStage::DriverHost);KM3_CHECK(e.Code()==km3::ErrorCode::EInvalidConfig);}
    KM3_CHECK(typed);KM3_CHECK_EQ(calls,0U);
    const auto log=dir+"/process.log";const auto pid=::fork();KM3_REQUIRE(pid>=0);
    if(pid==0){const int fd=::open(log.c_str(),O_CREAT|O_WRONLY|O_TRUNC,0600);if(fd<0)_exit(125);::dup2(fd,1);::dup2(fd,2);::close(fd);::execl(controller.c_str(),controller.c_str(),"--config",path.c_str(),"--require-config",static_cast<char*>(nullptr));_exit(126);}
    std::printf("startup actual executable=%s pid=%ld argv=--config %s --require-config\n",controller.c_str(),static_cast<long>(pid),path.c_str());
    int status=0;bool exited=false;for(unsigned i=0;i<7000;++i){if(::waitpid(pid,&status,WNOHANG)==pid){exited=true;break;}std::this_thread::sleep_for(std::chrono::milliseconds(1));}
    if(!exited){::kill(pid,SIGKILL);::waitpid(pid,&status,0);}KM3_REQUIRE(exited);KM3_CHECK(WIFEXITED(status));KM3_CHECK_EQ(WEXITSTATUS(status),3);
    std::ifstream raw(log);const std::string text((std::istreambuf_iterator<char>(raw)),{});std::printf("actual controller raw:\n%s",text.c_str());
    KM3_CHECK(text.find("config      : ok")!=std::string::npos);
    KM3_CHECK(text.find("DriverHost start: EINVALID_CONFIG")!=std::string::npos);
    KM3_CHECK(text.find("boundary SCHED_OTHER setup") == std::string::npos);
    KM3_CHECK(text.find("realtime    : configuring") == std::string::npos);
    std::filesystem::remove_all(dir);
}
namespace {
struct P3fLifetime {unsigned creates=0,live=0,finalizes=0,live_at_finalize=99;bool fail_second=false;};
P3fLifetime* p3f_lifetime=nullptr;
class P3fOwnedDriver final : public km3::driver::IDriver {
    km3::driver::SoftwareDriver driver_;P3fLifetime& life_;
public:
    static const km3::driver::Operation* Ops(){static const km3::driver::Operation ops[]{km3::driver::Operation::SetThrusterPercent};return ops;}
    explicit P3fOwnedDriver(const km3::driver::DriverFactoryContext& c):driver_(c,Ops(),1),life_(*p3f_lifetime){++life_.live;}
    ~P3fOwnedDriver()override{--life_.live;}
    km3::Result<km3::driver::CommandTicket> Submit(const km3::driver::DriverCommand& c)override{return driver_.Submit(c);}
    km3::Result<km3::driver::CommandTicket> RequestStop(const km3::driver::StopRequest& r)override{return driver_.RequestStop(r);}
    km3::Status ReadSnapshot(km3::driver::InstanceId id,km3::driver::DriverSnapshot& out)const override{return driver_.ReadSnapshot(id,out);}
    km3::Result<km3::driver::ResultEvent> PollResult()override{return driver_.PollResult();}
};
class P3fOwnedFactory final : public km3::driver::HostTransportFactory {
    P3fLifetime& life_;
public:
    explicit P3fOwnedFactory(P3fLifetime& l):life_(l){}
    ~P3fOwnedFactory()override{++life_.finalizes;life_.live_at_finalize=life_.live;}
    km3::Result<std::unique_ptr<km3::ICanDevice>> CreateCan(const km3::BusEndpoint& e)override{++life_.creates;return km3::Result<std::unique_ptr<km3::ICanDevice>>::Ok(std::make_unique<km3::MockCanDevice>(e.logical,km3::CanBackend::SocketCan));}
    km3::Result<std::unique_ptr<km3::IRs485Device>> CreateSerial(const km3::BusEndpoint&)override{return km3::Result<std::unique_ptr<km3::IRs485Device>>::Err(km3::ErrorCode::EInternal);}
};
}
KM3_TEST(p3f_pipeline_owned_factory_reaches_host_and_finalizes_after_adapters_on_all_exits){
    for(bool failed:{false,true}){
        char temp[]="/tmp/km3-owned-startup-XXXXXX";KM3_REQUIRE(::mkdtemp(temp));const std::string dir=temp;
        P3fLifetime life;life.fail_second=failed;p3f_lifetime=&life;
        km3::DeviceConfig cfg;cfg.storage.data_root=dir;cfg.estop_latch_file=dir+"/latch.json";
        cfg.ipc.command_endpoint="ipc://"+dir+"/command";cfg.ipc.state_endpoint="ipc://"+dir+"/state";
        km3::BusEndpoint bus;bus.logical="owned.can";bus.device="test:memory";bus.protocol="raw";bus.baudrate=1000000;cfg.can.push_back(bus);
        for(unsigned i=1;i<=2;++i){km3::DriverInstance x;x.instance_id=static_cast<km3::driver::InstanceId>(i);x.runtime_id="axis"+std::to_string(i);x.inventory_id=x.runtime_id;x.model="owned";x.bus=bus.logical;x.address=i;x.limits={80,1};x.limits_present=true;x.stop_policy_approved=true;x.completion_basis=km3::driver::CompletionBasis::WriteAck;x.max_age_ms=1000;cfg.instances.push_back(x);}
        km3::driver::DriverModelRegistration reg{{km3::driver::kDriverApiVersion,"owned",[](const km3::driver::DriverInstanceConfig& req,km3::driver::DriverFactoryContext& c)->km3::Result<km3::driver::IDriver*>{
            if(req.instance_id==2&&p3f_lifetime->fail_second)return km3::Result<km3::driver::IDriver*>::Err(km3::ErrorCode::EDeviceOffline);
            return km3::Result<km3::driver::IDriver*>::Ok(new P3fOwnedDriver(c));},[](km3::driver::IDriver* p)noexcept{delete p;}},false,"fixture",P3fOwnedDriver::Ops(),1};
        km3::driver::BootId boot{};boot.bytes[0]=1;km3::middleware::RtBridge bridge(km3::control::SafetyThresholds{});bool threw=false;
        try{km3::middleware::RuntimePipeline p(cfg,bridge,boot,1024,{&reg,1},{},std::make_unique<P3fOwnedFactory>(life));KM3_CHECK_EQ(life.live,2U);KM3_CHECK_EQ(life.finalizes,0U);}
        catch(const km3::middleware::RuntimePipelineStartError& e){threw=true;KM3_CHECK(e.Stage()==km3::middleware::RuntimePipelineStartStage::DriverHost);KM3_CHECK(e.Code()==km3::ErrorCode::EDeviceOffline);}
        KM3_CHECK_EQ(threw,failed);KM3_CHECK_EQ(life.creates,1U);KM3_CHECK_EQ(life.live,0U);KM3_CHECK_EQ(life.finalizes,1U);KM3_CHECK_EQ(life.live_at_finalize,0U);
        std::filesystem::remove_all(dir);
    }
    p3f_lifetime=nullptr;
}

int main(int argc,char** argv){if(argc!=2)return 2;controller=argv[1];return km3test::RunAll();}
