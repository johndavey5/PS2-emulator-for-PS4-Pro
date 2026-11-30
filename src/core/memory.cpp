#include "memory.h"
#include "hardware.h"
#include "common/log.h"
#include <algorithm>

EEBus::EEBus()
    : ram_(new u8[kRamSize]()),
      bios_(new u8[kBiosSize]()),
      scratch_(new u8[kScratchSize]()),
      iop_ram_(new u8[kIopRamSize]()),
      rpages_(new u8*[1 << 20]()),
      wpages_(new u8*[1 << 20]()) {
    build_page_tables();
}

void EEBus::reset() {
    std::memset(ram_.get(), 0, kRamSize);
    std::memset(scratch_.get(), 0, kScratchSize);
    std::memset(iop_ram_.get(), 0, kIopRamSize);
}

void EEBus::load_bios(const std::vector<u8>& rom) {
    std::memcpy(bios_.get(), rom.data(), std::min<size_t>(rom.size(), kBiosSize));
}

void EEBus::map(u32 vstart, u32 size, u8* host, bool writable) {
    for (u32 off = 0; off < size; off += 0x1000) {
        rpages_[(vstart + off) >> 12] = host + off;
        wpages_[(vstart + off) >> 12] = writable ? host + off : nullptr;
    }
}

// The BIOS programs the TLB with a fixed layout that every game relies on; we
// hard-wire that layout instead of emulating the TLB:
//   0x00000000 RAM (cached)  0x20000000 RAM (uncached)  0x30100000 RAM (uncached accel.)
//   0x70000000 scratchpad    0x80000000/0xA0000000 kseg0/kseg1 -> physical
void EEBus::build_page_tables() {
    for (u32 base : {0x00000000u, 0x20000000u, 0x30000000u, 0x80000000u, 0xA0000000u})
        map(base, kRamSize, ram_.get(), true);
    for (u32 base : {0x1FC00000u, 0x9FC00000u, 0xBFC00000u})
        map(base, kBiosSize, bios_.get(), false);
    map(0x70000000, kScratchSize, scratch_.get(), true);
    for (u32 base : {0x1C000000u, 0xBC000000u})  // IOP RAM as seen from the EE
        map(base, kIopRamSize, iop_ram_.get(), true);
}

void EEBus::map_phys(u32 paddr, u32 size, u8* host, bool writable) {
    for (u32 base : {0x00000000u, 0x80000000u, 0xA0000000u}) map(base + paddr, size, host, writable);
}

u32 EEBus::virt_to_phys(u32 vaddr) {
    if (vaddr >= 0x80000000 && vaddr < 0xC0000000) return vaddr & 0x1FFFFFFF;
    if (vaddr >= 0x20000000 && vaddr < 0x40000000 && (vaddr & 0x0FFFFFFF) < kRamSize) return vaddr & 0x01FFFFFF;
    return vaddr & 0x1FFFFFFF;
}

u8* EEBus::phys_ptr(u32 paddr) {
    paddr &= 0x7FFFFFFF;
    if (paddr < kRamSize) return ram_.get() + paddr;
    if (paddr >= 0x1C000000 && paddr < 0x1C000000 + kIopRamSize) return iop_ram_.get() + (paddr - 0x1C000000);
    return nullptr;
}

template <typename T>
T EEBus::read_slow(u32 vaddr) {
    u32 p = virt_to_phys(vaddr);
    if (hw_) {
        if constexpr (sizeof(T) == 8) {
            return hw_->ee_read64(p);
        } else {
            u32 v = hw_->ee_read32(p & ~3u);
            return (T)(v >> ((p & 3) * 8));
        }
    }
    LOGW("ee-bus", "unmapped read%zu @%08x", sizeof(T) * 8, vaddr);
    return 0;
}

static const u32 kRamAliases[5] = {0x00000000u, 0x20000000u, 0x30000000u, 0x80000000u, 0xA0000000u};

void EEBus::protect_code_page(u32 page) {
    if (page >= kRamSize / 4096 || code_page_[page]) return;
    code_page_[page] = 1;
    for (u32 base : kRamAliases) wpages_[(base >> 12) + page] = nullptr;
}

void EEBus::unprotect_code_page(u32 page) {
    if (page >= kRamSize / 4096 || !code_page_[page]) return;
    code_page_[page] = 0;
    for (u32 base : kRamAliases) wpages_[(base >> 12) + page] = ram_.get() + page * 4096;
}

void EEBus::dma_write_notify(u32 paddr, u32 bytes) {
    if (paddr & 0x80000000) return;  // scratchpad (SPR bit)
    paddr &= 0x1FFFFFFF;
    if (paddr >= kRamSize || bytes == 0) return;
    u32 last = std::min<u32>(paddr + bytes - 1, kRamSize - 1);
    for (u32 pg = paddr >> 12; pg <= (last >> 12); pg++) {
        if (code_page_[pg]) {
            if (on_code_write) on_code_write(pg);
            unprotect_code_page(pg);
        }
    }
}

// Returns true if the address was a protected code page (now unprotected).
bool EEBus::handle_code_write(u32 vaddr) {
    if (rpages_[vaddr >> 12] == nullptr) return false;
    u32 p = virt_to_phys(vaddr);
    if (p >= kRamSize || !code_page_[p >> 12]) return false;
    if (on_code_write) on_code_write(p >> 12);
    unprotect_code_page(p >> 12);
    return true;
}

template <typename T>
void EEBus::write_slow(u32 vaddr, T value) {
    if (handle_code_write(vaddr)) {
        write<T>(vaddr, value);
        return;
    }
    u32 p = virt_to_phys(vaddr);
    if (hw_) {
        if constexpr (sizeof(T) == 8) hw_->ee_write64(p, value);
        else hw_->ee_write(p, (u32)value, sizeof(T));
        return;
    }
    LOGW("ee-bus", "unmapped write%zu @%08x", sizeof(T) * 8, vaddr);
}

template u8 EEBus::read_slow<u8>(u32);
template u16 EEBus::read_slow<u16>(u32);
template u32 EEBus::read_slow<u32>(u32);
template u64 EEBus::read_slow<u64>(u32);
template void EEBus::write_slow<u8>(u32, u8);
template void EEBus::write_slow<u16>(u32, u16);
template void EEBus::write_slow<u32>(u32, u32);
template void EEBus::write_slow<u64>(u32, u64);

u128 EEBus::read128(u32 vaddr) {
    vaddr &= ~15u;
    u8* page = rpages_[vaddr >> 12];
    u128 v;
    if (LIKELY(page)) {
        std::memcpy(&v, page + (vaddr & 0xFFF), 16);
        return v;
    }
    if (hw_) return hw_->ee_read128(virt_to_phys(vaddr));
    return v;
}

void EEBus::write128(u32 vaddr, const u128& v) {
    vaddr &= ~15u;
    u8* page = wpages_[vaddr >> 12];
    if (LIKELY(page)) {
        std::memcpy(page + (vaddr & 0xFFF), &v, 16);
        return;
    }
    if (handle_code_write(vaddr)) {
        write128(vaddr, v);
        return;
    }
    if (hw_) hw_->ee_write128(virt_to_phys(vaddr), v);
}
