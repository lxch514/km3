#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <atomic>
#include <thread>
int main(int argc, char** argv) {
    if (argc != 3 && argc != 4) return 2;
    const bool sdk_deep = argc == 4 && std::strcmp(argv[2], "--sdk-deepbind") == 0;
    const bool sdk_first = sdk_deep || (argc == 4 && std::strcmp(argv[2], "--sdk-local") == 0);
    const bool first_race = argc == 3 && std::strcmp(argv[1], "--first-prepare-race") == 0;
    const bool backend_deep = argc == 3 && std::strcmp(argv[1], "--backend-deepbind") == 0;
    const bool early = first_race || (argc == 3 && std::strcmp(argv[1], "--early-foreign") == 0);
    if (argc == 4 && !::dlopen(argv[1], RTLD_NOW | (sdk_first ? RTLD_LOCAL : RTLD_GLOBAL) | (sdk_deep ? RTLD_DEEPBIND : 0))) return 2;
    void* backend = ::dlopen(argv[argc - 1], RTLD_NOW | (sdk_first || early ? RTLD_GLOBAL : RTLD_LOCAL) | (backend_deep ? RTLD_DEEPBIND : 0));
    if (!backend) { std::fprintf(stderr, "%s\n", ::dlerror()); return 2; }
    auto preflight = reinterpret_cast<int (*)()>(::dlsym(backend, "TestIdentityPreflight"));
    auto sdk_calls = reinterpret_cast<int (*)()>(::dlsym(backend, "FakeLysCalls"));
    auto usb_calls = reinterpret_cast<int (*)()>(::dlsym(backend, "FakeUsbOpenCalls"));
    if (!preflight || !sdk_calls || !usb_calls) return 2;
    if (early) {
        auto foreign = reinterpret_cast<int (*)(unsigned)>(::dlsym(backend, "FakeForeignResult"));
        auto fault = reinterpret_cast<void (*)(int)>(::dlsym(backend, "FakeUsbFault"));
        if (!foreign || !fault) return 2;
        int first=0,error=-7;
        if (!first_race) { first=foreign(0); fault(15); error=foreign(0); fault(0); }
        std::atomic<bool> start{false}; std::atomic<int> bad{0}; int prepared = 0;
        std::thread caller([&] { while (!start.load()) {} for (int i=0;i<10000;++i) if (foreign(0)!=0) ++bad; });
        std::thread initializer([&] { while (!start.load()) {} prepared=preflight(); });
        start=true; caller.join(); initializer.join();
        std::printf("EARLY FOREIGN: first=%d expected0 error=%d expected-7 concurrent_bad=%d preflight=%d SDK=%d USB=%d\n",
                    first,error,bad.load(),prepared,sdk_calls(),usb_calls());
        auto controls=reinterpret_cast<int (*)()>(::dlsym(backend,"FakeUsbControlCalls"));
        return first==0 && error==-7 && bad.load()==0 && prepared==1 && sdk_calls()==0 &&
               usb_calls()==(first_race?10000:10002) && controls && controls()==0 ? 0 : 1;
    }
    const int result=preflight();
    auto resets=reinterpret_cast<int (*)(unsigned)>(::dlsym(backend,"FakeUsbPhysicalResets"));
    std::printf("LOADER sdk_deep=%d preflight=%d SDK=%d USB=%d resets=%d\n",sdk_deep,result,sdk_calls(),usb_calls(),resets?resets(0)+resets(1):-1);
    if (result != (backend_deep ? 1 : 0) || sdk_calls() || usb_calls() || (resets && (resets(0)||resets(1)))) return 1;
    std::puts("PUBLIC USB dynamic-loader preflight rejected before SDK/USB open; 0/0 calls");
    return 0;
}
