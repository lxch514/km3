/**
 * @file    bus_issuer_registry.cpp
 * @brief   单总线发射点的托管实现：固定槽位 + placement new，不在周期路径上分配
 *
 * @note
 *   - 槽位数量与总线共享状态一致（kBusSlotCount），两边不会一边说满了另一边还有空位。
 *   - 名字按字节比较，超长名字直接拒绝：截断后两条不同的总线会共用一个下发点。
 *   - 只有取发射点与归还这两处会进临界区，正常运行时一秒钟也就几次。
 */
#include "bus_issuer_registry.hpp"

#include <cstddef>
#include <cstring>
#include <mutex>
#include <new>

#include "x6_plus_config.hpp"

namespace km3::drivers::x6_plus::runtime {

namespace {

/** 总线逻辑名最大长度，与 BusFrameState::name 一致 */
constexpr std::size_t kIssuerNameMax = 32;

struct Slot {
    bool used = false;
    char name[kIssuerNameMax] = {};
    int refs = 0;
    BusIssuer* issuer = nullptr;
    /** 发射点的存储：创建时 placement new 到这里，归还时显式析构 */
    alignas(BusIssuer) unsigned char storage[sizeof(BusIssuer)] = {};
};

Slot* Slots() {
    static Slot slots[kBusSlotCount];
    return slots;
}

std::mutex& Guard() {
    static std::mutex mutex;
    return mutex;
}

}  // namespace

BusIssuer* AcquireIssuer(const char* bus_name, ICanDevice* can, const BusIssuer::Config& config) {
    if (bus_name == nullptr || can == nullptr || std::strlen(bus_name) >= kIssuerNameMax) {
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(Guard());
    Slot* slots = Slots();
    for (std::size_t i = 0; i < kBusSlotCount; ++i) {
        if (slots[i].used && std::strcmp(slots[i].name, bus_name) == 0) {
            ++slots[i].refs;
            return slots[i].issuer;
        }
    }
    if (BusIsPeriodic(bus_name)) {
        // 这条总线已经被别人（台架/测试的发射点）接管了：绝不能在这里再建一个，
        // 临时对象的析构会把"周期模式"关掉，等于把别人的发射点废掉一半。
        return nullptr;
    }
    for (std::size_t i = 0; i < kBusSlotCount; ++i) {
        if (slots[i].used) {
            continue;
        }
        Slot* slot = &slots[i];
        slot->issuer = new (slot->storage) BusIssuer(bus_name, can, config);
        if (!slot->issuer->Attached()) {
            slot->issuer->~BusIssuer();
            slot->issuer = nullptr;
            return nullptr;
        }
        slot->used = true;
        std::strncpy(slot->name, bus_name, kIssuerNameMax - 1);
        slot->name[kIssuerNameMax - 1] = '\0';
        slot->refs = 1;
        return slot->issuer;
    }
    return nullptr;
}

void ReleaseIssuer(BusIssuer* issuer) {
    if (issuer == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(Guard());
    Slot* slots = Slots();
    for (std::size_t i = 0; i < kBusSlotCount; ++i) {
        if (!slots[i].used || slots[i].issuer != issuer) {
            continue;
        }
        if (slots[i].refs > 1) {
            --slots[i].refs;
            return;
        }
        issuer->~BusIssuer();
        slots[i].issuer = nullptr;
        slots[i].used = false;
        slots[i].refs = 0;
        slots[i].name[0] = '\0';
        return;
    }
}

std::size_t IssuerCount() noexcept {
    std::lock_guard<std::mutex> lock(Guard());
    const Slot* slots = Slots();
    std::size_t count = 0;
    for (std::size_t i = 0; i < kBusSlotCount; ++i) {
        if (slots[i].used) {
            ++count;
        }
    }
    return count;
}

}  // namespace km3::drivers::x6_plus::runtime
