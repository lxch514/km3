#include "fake_usb.hpp"
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <lyscan.h>
#include <thread>
namespace {
std::atomic<int> calls{0}, inits{0}, tx{0}, closes{0}, board_infos{0};
std::array<unsigned, 2> open_counts{};
std::array<bool, 2> opened{};
std::array<libusb_device_handle*, 2> handles{};
int mode = 0;
bool swap = false;
UINT close_result = 1;
int Open(unsigned i, libusb_device_handle** handle) {
    return libusb_open(FakeUsbDevice(i ^ (swap ? 1u : 0u)), handle);
}
}  // namespace
extern "C" void FakeLysReset() {
    calls = 0;
    inits = 0;
    tx = 0;
    closes = 0;
    mode = 0;
    open_counts = {};
    opened = {};
    handles = {};
    swap = false;
    close_result = 1;
    board_infos = 0;
    FakeUsbReset();
}
__attribute__((constructor)) static void InitializeFakeState() {
    FakeLysReset();
    if (std::getenv("KM3_TEST_FIXED_FD2_FIXTURE")) {
        FakeUsbDeviceCount(1);
        FakeUsbFault(5);  // Any serial descriptor query fails in the child helper.
        mode = 8;        // Any BoardInfo query fails in the child helper.
    }
}
extern "C" void FakeLysMode(int value) {
    mode = value;
}
extern "C" void FakeLysSwap(int value) {
    swap = value != 0;
}
extern "C" void FakeLysCloseResult(unsigned value) {
    close_result = value;
}
extern "C" int FakeLysCalls() {
    return calls.load();
}
extern "C" int FakeLysInits() {
    return inits.load();
}
extern "C" int FakeLysTx() {
    return tx.load();
}
extern "C" int FakeLysCloses() {
    return closes.load();
}
extern "C" int FakeLysBoardInfos() {
    return board_infos.load();
}
extern "C" UINT LCAN_OpenDevice(UINT type, UINT index) {
    ++calls;
    if ((type != 43 && type != 41) || index >= FakeUsbDeviceCountValue())
        return 0;
    ++open_counts[index];
    if (mode == 6 && index == 0 && open_counts[index] == 2)
        FakeUsbSerial(0, "USB-CHANGED");
    opened[index] = true;
    if (mode == 10)
        FakeUsbFault(16);  // Topology changes after metadata selection, before actual Open.
    if (mode == 1)
        return 1;
    if (mode == 3)
        FakeForeignOpen(index);
    libusb_device_handle* handle = nullptr;
    if (mode == 4 || mode == 5) {
        std::thread other([&] { Open(index, &handle); });
        other.join();
        if (mode == 4) {
            handles[index] = handle;
            return 1;
        }
    }
    if (Open(index, &handle) != 0) {
        opened[index] = false;
        return 0;
    }
    handles[index] = handle;
    FakeUsbSdkReset(handle);  // model the provided binary's reset after open success
    if (mode == 2) {
        libusb_device_handle* extra = nullptr;
        Open(index, &extra);
    }
    return 1;
}
extern "C" UINT LCAN_CloseDevice(UINT, UINT index) {
    ++closes;
    if (close_result == 1 && index < 2) {
        if (handles[index])
            libusb_close(handles[index]);
        opened[index] = false;
        handles[index] = nullptr;
    }
    return close_result;
}
extern "C" UINT LCAN_BoardInfoGet(UINT, UINT index, LCAN_BOARD_INFO* out) {
    ++board_infos;
    if (index >= 2 || !opened[index])
        return 0;
    *out = {};
    out->can_Num = mode == 9 ? 1 : 2;
    if (mode == 7)
        std::strcpy(out->serialNumber, "SDK-CONFLICT");
    if (mode == 8)
        return 0;
    return 1;
}
extern "C" UINT LCAN_InitCANFD(UINT, UINT, UINT channel, LCAN_INITFD_CONFIG*) {
    ++inits;
    if ((mode == 11 && channel == 1) || (mode == 12 && channel == 0))
        return 0;
    return 1;
}
extern "C" UINT LCAN_Start(UINT, UINT, UINT channel) {
    if ((mode == 13 && channel == 1) || (mode == 14 && channel == 0))
        return 0;
    return 1;
}
extern "C" UINT LCAN_Stop(UINT, UINT, UINT) {
    return 1;
}
extern "C" UINT LCAN_Transmit(UINT, UINT, UINT, LCAN_CAN_OBJ*, UINT count) {
    ++tx;
    return count;
}
extern "C" UINT LCAN_TransmitFD(UINT, UINT, UINT, LCAN_CANFD_OBJ*, UINT count) {
    ++tx;
    return count;
}
extern "C" UINT LCAN_Receive(UINT, UINT, UINT, LCAN_CAN_OBJ*, UINT, INT) {
    return 0;
}
extern "C" UINT LCAN_ReceiveFD(UINT, UINT, UINT, LCAN_CANFD_OBJ*, UINT, INT) {
    return 0;
}
