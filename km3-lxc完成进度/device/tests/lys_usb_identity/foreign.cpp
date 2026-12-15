#include "fake_usb.hpp"
extern "C" int FakeForeignResult(unsigned i) {
    libusb_device_handle* handle = nullptr;
    const int result = libusb_open(FakeUsbDevice(i), &handle);
    if (result == 0)
        libusb_close(handle);
    return result;
}
extern "C" void FakeForeignOpen(unsigned i) { (void)FakeForeignResult(i); }
