#pragma once
#include "common/types.h"
#include "hardware.h"
#include "memory.h"
#include "intc.h"
#include "timers.h"
#include "sif.h"
#include "gif.h"
#include "vif.h"
#include "dmac.h"
#include "ee/ee_cpu.h"
#include "vu/vu.h"
#include "gs/gs.h"
#include "iop/iop.h"
#include <memory>
#include <string>
#include <vector>

class DiscImage;

struct PadState {
    u16 buttons = 0xFFFF;  // active-low, PS2 bit order
    u8 lx = 0x80, ly = 0x80, rx = 0x80, ry = 0x80;
};

// The whole console: owns every component and runs the frame scheduler.
class System : public Hardware {
public:
    System();
    ~System() override;

    bool load_bios(const std::vector<u8>& rom);
    bool insert_disc(const std::string& path);
    // Boots BIOS; if fast_boot and a disc is inserted, skips the BIOS menu and launches the game.
    void reset(bool fast_boot = true);
    // Directly loads a PS2 ELF into EE RAM and jumps to it (homebrew / tests).
    bool load_elf(const std::vector<u8>& elf, u32* entry_out = nullptr);

    // Enables the EE + IOP recompilers. Returns false if JIT memory isn't available.
    bool enable_jit(bool on) { bool a = ee_.enable_jit(on); bool b = iop_->cpu().enable_jit(iop_.get(), on); bool c = vu1_.enable_jit(on); return a && b && c; }
    VU& vu1() { return vu1_; }
    // Draw on a separate thread / CPU core.
    void set_gs_threaded(bool on) { gs_.set_threaded(on); }
    void set_raster_threads(int n) { gs_.set_raster_threads(n); }
    void run_frame();          // emulates one video frame
    void run_cycles(u64 ee_cycles);

    bool pal() const { return pal_; }
    GS& gs() { return gs_; }
    EECpu& ee() { return ee_; }
    EEBus& bus() { return bus_; }
    Iop& iop() { return *iop_; }
    PadState pads[2];

    std::string console_output;  // EE/IOP printf output (debug)
    u64 frame_count = 0;

    // Hardware interface
    u32 ee_read32(u32 paddr) override;
    u64 ee_read64(u32 paddr) override;
    u128 ee_read128(u32 paddr) override;
    void ee_write(u32 paddr, u32 value, int size) override;
    void ee_write64(u32 paddr, u64 value) override;
    void ee_write128(u32 paddr, const u128& value) override;

private:
    void update_interrupts();
    void scanline_events(int line);
    void run_vu(VU& vu);
    void install_fast_boot();
    void vu1_code_write(u32 paddr, const void* data, int size);

    EEBus bus_;
    Intc intc_;
    EETimers timers_;
    Sif sif_;
    GS gs_;
    Gif gif_;
    VU vu0_, vu1_;
    Vif vif0_, vif1_;
    Dmac dmac_;
    EECpu ee_;
    std::unique_ptr<Iop> iop_;
    std::unique_ptr<DiscImage> disc_;

    bool pal_ = false;
    u32 mch_ricm_ = 0, mch_drd_ = 0, rdram_sdevid_ = 0;
    u64 ee_cycle_debt_ = 0;
    int line_ = 0;
    u64 line_cycles_ = 0;
    std::string boot_elf_;
};
