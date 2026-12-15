#pragma once
#include <cstdint>
extern "C" {
void FakeUsbDeviceCount(unsigned count);
unsigned FakeUsbDeviceCountValue();
void FakeUsbNoSerial(unsigned index, int missing);
struct libusb_device;
struct libusb_device_handle;
struct libusb_device_descriptor {
    std::uint8_t bLength, bDescriptorType;
    std::uint16_t bcdUSB;
    std::uint8_t bDeviceClass, bDeviceSubClass, bDeviceProtocol, bMaxPacketSize0;
    std::uint16_t idVendor, idProduct, bcdDevice;
    std::uint8_t iManufacturer, iProduct, iSerialNumber, bNumConfigurations;
};
int libusb_open(libusb_device*, libusb_device_handle**);
void libusb_close(libusb_device_handle*);
libusb_device* FakeUsbDevice(unsigned);
void FakeUsbReset();
void FakeUsbSerial(unsigned, const char*);
void FakeUsbFault(int);
int FakeUsbOpenCalls();
int FakeUsbControlCalls();
int FakeUsbPhysicalOpens(unsigned);
int FakeUsbPhysicalCloses(unsigned);
int FakeUsbPhysicalResets(unsigned);
void FakeUsbSdkReset(libusb_device_handle*);
void FakeForeignOpen(unsigned);
int FakeForeignResult(unsigned);
void FakeLysReset();
void FakeLysMode(int);
int FakeLysCalls();
int FakeLysInits();
int FakeLysTx();
int FakeLysCloses();
int FakeLysBoardInfos();
void FakeLysSwap(int);
void FakeLysCloseResult(unsigned);
int TestIdentityPreflight();
}
