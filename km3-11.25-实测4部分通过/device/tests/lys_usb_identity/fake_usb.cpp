#include "fake_usb.hpp"
#include <array>
#include <atomic>
#include <cstring>
struct libusb_device {
    unsigned index;
};
struct libusb_device_handle {
    libusb_device* device;
};
struct libusb_context {};
namespace {
libusb_device devices[] = {{0}, {1}};
libusb_device_handle handles[] = {{&devices[0]}, {&devices[1]}};
std::array<std::array<char, 128>, 2> serials;
std::atomic<int> opens{0}, controls{0};
std::array<std::atomic<int>, 2> physical_opens{}, physical_closes{}, physical_resets{};
int fault = 0;
unsigned device_count = 2;
std::array<bool, 2> no_serial{};
libusb_context context;
libusb_device* device_list[] = {&devices[0], &devices[1], nullptr};
}  // namespace
extern "C" void FakeUsbDeviceCount(unsigned count) {
    device_count = count;
}
extern "C" void FakeUsbNoSerial(unsigned index, int missing) {
    if (index < no_serial.size())
        no_serial[index] = missing != 0;
}
extern "C" unsigned FakeUsbDeviceCountValue() {
    return device_count;
}
extern "C" int libusb_init(libusb_context** out) {
    *out = &context;
    return 0;
}
extern "C" void libusb_exit(libusb_context*) {}
extern "C" long libusb_get_device_list(libusb_context*, libusb_device*** out) {
    device_list[0] = device_count > 0 ? &devices[0] : nullptr;
    device_list[1] = device_count > 1 ? &devices[1] : nullptr;
    *out = device_list;
    return device_count;
}
extern "C" void libusb_free_device_list(libusb_device**, int) {}
extern "C" void FakeUsbSerial(unsigned i, const char* serial) {
    serials[i].fill(0);
    std::strncpy(serials[i].data(), serial, serials[i].size() - 1);
}
extern "C" void FakeUsbReset() {
    fault = 0;
    opens = 0;
    controls = 0;
    device_count = 2;
    no_serial = {};
    for (unsigned i = 0; i < 2; ++i) {
        physical_opens[i] = 0;
        physical_closes[i] = 0;
        physical_resets[i] = 0;
    }
    FakeUsbSerial(0, "USB-PHYSICAL-A");
    FakeUsbSerial(1, "USB-PHYSICAL-B");
}
extern "C" void FakeUsbFault(int value) {
    fault = value;
}
extern "C" int FakeUsbOpenCalls() {
    return opens.load();
}
extern "C" int FakeUsbControlCalls() {
    return controls.load();
}
extern "C" int FakeUsbPhysicalOpens(unsigned i) {
    return physical_opens[i].load();
}
extern "C" int FakeUsbPhysicalCloses(unsigned i) {
    return physical_closes[i].load();
}
extern "C" int FakeUsbPhysicalResets(unsigned i) {
    return physical_resets[i].load();
}
extern "C" void FakeUsbSdkReset(libusb_device_handle* handle) {
    if (handle)
        ++physical_resets[handle->device->index];
}
extern "C" libusb_device* FakeUsbDevice(unsigned i) {
    return &devices[i % 2];
}
extern "C" int libusb_open(libusb_device* device, libusb_device_handle** handle) {
    ++opens;
    ++physical_opens[device->index];
    if (fault == 15) {
        *handle = nullptr;
        return -7;
    }
    *handle = fault == 12 ? nullptr : &handles[fault == 11 ? 1 - device->index : device->index];
    return 0;
}
extern "C" void libusb_close(libusb_device_handle* handle) {
    if (handle)
        ++physical_closes[handle->device->index];
}
extern "C" std::uint8_t libusb_get_bus_number(libusb_device*) {
    return fault == 13 ? 0 : 1;
}
extern "C" int libusb_get_port_numbers(libusb_device* device, std::uint8_t* ports, int capacity) {
    if (fault == 14 || capacity < 1)
        return -1;
    ports[0] = static_cast<std::uint8_t>(device->index + (fault == 16 ? 2 : 1));
    return 1;
}
extern "C" libusb_device* libusb_get_device(libusb_device_handle* handle) {
    return handle->device;
}
extern "C" int libusb_get_device_descriptor(libusb_device* device, libusb_device_descriptor* out) {
    if (fault == 4)
        return -1;
    *out = {18, 1, 0x200, 0, 0, 0, 64, 0x3068, 0x0009, 0x100, 1, 2, 3, 1};
    if (fault == 1 || no_serial[device->index])
        out->iSerialNumber = 0;
    if (fault == 3)
        out->idVendor = 0x1234;
    return 0;
}
#ifndef KM3_FAKE_USB_MISSING_CONTROL
extern "C" int libusb_control_transfer(libusb_device_handle* handle, std::uint8_t request_type,
                                       std::uint8_t request, std::uint16_t value,
                                       std::uint16_t language, unsigned char* data,
                                       std::uint16_t capacity, unsigned timeout) {
    ++controls;
    if (fault == 5)
        return -7;
    if (request_type != 0x80 || request != 6 || (value >> 8) != 3 || timeout != 1000)
        return -2;
    if ((value & 0xff) == 0) {
        if (language != 0 || capacity < 4)
            return -2;
        data[0] = 4;
        data[1] = fault == 7 ? 2 : 3;
        data[2] = 9;
        data[3] = 4;
        return 4;
    }
    if ((value & 0xff) != 3 || language != 0x0409)
        return -2;
    const auto count = fault == 2 ? 0u : std::strlen(serials[handle->device->index].data());
    const auto length = 2 + count * 2;
    if (capacity < length)
        return -2;
    data[0] = static_cast<unsigned char>(length);
    data[1] = 3;
    for (std::size_t i = 0; i < count; ++i) {
        data[2 + i * 2] = static_cast<unsigned char>(serials[handle->device->index][i]);
        data[3 + i * 2] = (fault == 6 && i == 0) ? 1 : 0;
    }
    if (fault == 8)
        ++data[0];
    if (fault == 9)
        return static_cast<int>(length - 1);
    if (fault == 10 && count)
        data[2] = '?';
    return static_cast<int>(length);
}
#endif
