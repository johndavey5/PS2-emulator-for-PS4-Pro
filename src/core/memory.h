#pragma once
#include "common/types.h"
#include <functional>
#include <memory>
#include <vector>

class Hardware;  // EE-side I/O register handlers (see hardware.h)

// Physical memory of the Emotion Engine plus a 4 KiB page table for fast
// virtual->host translation. Unmapped pages fall back to the I/O slow path.
class EEBus {
public:
    static constexpr u32 kRamSize = 32 * 1024 * 1024;
    static constexpr u32 kBiosSize = 4 * 1024 * 1024;
    static constexpr u32 kScratchSize = 16 * 1024;
    static constexpr u32 kIopRamSize = 2 * 1024 * 1024;

    EEBus();
    void reset();
    void attach(Hardware* hw) { hw_ = hw; }
    void load_bios(const std::vector<u8>& rom);

    u8* ram() { return ram_.get(); }
    u8* bios() { return bios_.get(); }
    u8* scratchpad() { return scratch_.get(); }
    u8* iop_ram() { return iop_ram_.get(); }

    template <typename T>
    FORCE_INLINE T read(u32 vaddr) {
        u8* page = rpages_[vaddr >> 12];
        if (LIKELY(page)) {
            T v;
            std::memcpy(&v, page + (vaddr & 0xFFF), sizeof(T));
            return v;
        }
        return read_slow<T>(vaddr);
    }

    template <typename T>
    FORCE_INLINE void write(u32 vaddr, T value) {
        u8* page = wpages_[vaddr >> 12];
        if (LIKELY(page)) {
            std::memcpy(page + (vaddr & 0xFFF), &value, sizeof(T));
            return;
        }
        write_slow<T>(vaddr, value);
    }

    u128 read128(u32 vaddr);
    void write128(u32 vaddr, const u128& v);

    // ---- Recompiler support ----
    u8** read_pages() { return rpages_.get(); }
    u8** write_pages() { return wpages_.get(); }
    static u64 jit_read8(EEBus* b, u32 a) { return b->read<u8>(a); }
    static u64 jit_read16(EEBus* b, u32 a) { return b->read<u16>(a); }
    static u64 jit_read32(EEBus* b, u32 a) { return b->read<u32>(a); }
    static u64 jit_read64(EEBus* b, u32 a) { return b->read<u64>(a); }
    static void jit_write8(EEBus* b, u32 a, u64 v) { b->write<u8>(a, (u8)v); }
    static void jit_write16(EEBus* b, u32 a, u64 v) { b->write<u16>(a, (u16)v); }
    static void jit_write32(EEBus* b, u32 a, u64 v) { b->write<u32>(a, (u32)v); }
    static void jit_write64(EEBus* b, u32 a, u64 v) { b->write<u64>(a, v); }
    // Marks a 4 KiB physical RAM page as containing compiled code: CPU writes to it then
    // go through the slow path, which calls on_code_write (to drop stale blocks) first.
    void protect_code_page(u32 phys_page);
    void unprotect_code_page(u32 phys_page);
    bool is_code_page(u32 phys_page) const { return phys_page < kRamSize / 4096 && code_page_[phys_page]; }
    std::function<void(u32 phys_page)> on_code_write;
    // Must be called by DMA engines before they write EE RAM directly.
    void dma_write_notify(u32 paddr, u32 bytes);

    // Host pointer for a physical RAM address (used by DMA), or nullptr.
    u8* phys_ptr(u32 paddr);
    static u32 virt_to_phys(u32 vaddr);
    // Maps host memory at a physical address in all segments (kuseg/kseg0/kseg1).
    void map_phys(u32 paddr, u32 size, u8* host, bool writable = true);
    void map(u32 vstart, u32 size, u8* host, bool writable);

private:
    template <typename T> T read_slow(u32 vaddr);
    template <typename T> void write_slow(u32 vaddr, T value);
    void build_page_tables();

    std::unique_ptr<u8[]> ram_, bios_, scratch_, iop_ram_;
    std::unique_ptr<u8*[]> rpages_, wpages_;
    Hardware* hw_ = nullptr;
    std::vector<u8> code_page_ = std::vector<u8>(kRamSize / 4096, 0);
    bool handle_code_write(u32 vaddr);
};
