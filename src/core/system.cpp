#include "system.h"
#include "library/disc_image.h"
#include "library/game_library.h"
#include "common/log.h"

// Clock rates
static constexpr u64 kEEClock = 294912000;
static constexpr int kSliceCycles = 1024;  // EE cycles per scheduler slice (~3.5 us)

System::System()
    : timers_(intc_),
      gs_(intc_),
      gif_(gs_),
      vu0_(0),
      vu1_(1),
      vif0_(0, vu0_, nullptr, intc_),
      vif1_(1, vu1_, &gif_, intc_),
      dmac_(bus_, vif0_, vif1_, gif_, sif_, intc_),
      ee_(bus_) {
    bus_.attach(this);
    // VU memory is mapped straight into the EE address space.
    bus_.map_phys(0x11000000, vu0_.code_size(), vu0_.code());
    bus_.map_phys(0x11004000, vu0_.data_size(), vu0_.data());
    bus_.map_phys(0x11008000, vu1_.code_size(), vu1_.code(), false);  // writes via ee_write (JIT invalidation)
    bus_.map_phys(0x1100C000, vu1_.data_size(), vu1_.data());
    ee_.attach_vu0(&vu0_);
    ee_.cpcond0 = [this] { return dmac_.cpcond0(); };
    vu0_.vu1_for_vu0 = &vu1_;
    vu0_.on_start_vu1 = [this](u32 addr) { vu1_.start(addr); run_vu(vu1_); };
    vu1_.on_xgkick = [this](u32 addr) {
        // Send GIF packets from VU1 data memory until an EOP tag finishes.
        for (u32 i = 0; i < 1024; i++) {
            u128 qw;
            std::memcpy(&qw, vu1_.data() + (((addr + i) & 0x3FF) * 16), 16);
            if (gif_.write_qw(1, qw)) break;
        }
    };
    vif0_.run_vu = [this](VU& vu) { run_vu(vu); };
    vif1_.run_vu = [this](VU& vu) { run_vu(vu); };
    iop_ = std::make_unique<Iop>(bus_.iop_ram(), bus_.bios(), sif_, pads);
    iop_->tty = &console_output;
}

System::~System() = default;

bool System::load_bios(const std::vector<u8>& rom) {
    if (rom.size() < EEBus::kBiosSize) return false;
    bus_.load_bios(rom);
    return true;
}

bool System::insert_disc(const std::string& path) {
    disc_ = DiscImage::open(path);
    if (!disc_) return false;
    iop_->set_disc(disc_.get());
    std::string serial;
    bool ps1 = false;
    boot_elf_.clear();
    detect_disc_serial(path, serial, ps1, boot_elf_);
    // PAL detection from the serial's region letter (SLES/SCES are PAL).
    pal_ = serial.size() > 3 && serial[2] == 'E';
    return true;
}

void System::run_vu(VU& vu) {
    // Synchronous execution: run the microprogram until its E-bit.
    for (int guard = 0; vu.running() && guard < 64; guard++) vu.run(1 << 16);
    if (vu.running()) { LOGW("vu", "VU%d program did not terminate", vu.index); vu.force_break(); }
    if (&vu == &vu1_) intc_.raise(Intc::VU1);
}

void System::reset(bool fast_boot) {
    bus_.reset();
    intc_ = Intc();
    timers_.reset();
    sif_.reset();
    gs_.reset();
    gif_.reset();
    vu0_.reset();
    vu1_.reset();
    vif0_.reset();
    vif1_.reset();
    dmac_.reset();
    ee_.reset();
    iop_->reset();
    if (disc_) iop_->set_disc(disc_.get());
    line_ = 0;
    line_cycles_ = 0;
    frame_count = 0;
    console_output.clear();
    ee_.on_pc_hook = nullptr;
    ee_.hook_pc = 0xFFFFFFFF;
    if (fast_boot && disc_ && !boot_elf_.empty()) install_fast_boot();
}

// When the BIOS reaches EELOAD (0x82000) it is about to launch "rom0:OSDSYS".
// Redirect that to the disc's boot ELF so the game starts without the BIOS menu.
void System::install_fast_boot() {
    ee_.hook_pc = 0x00082000;
    ee_.on_pc_hook = [this](EECpu& cpu) {
        u8* ram = bus_.ram();
        const char* needle = "rom0:OSDSYS";
        for (u32 a = 0x80000; a < 0x100000; a++) {
            if (std::memcmp(ram + a, needle, 11) == 0) {
                std::string path = boot_elf_;
                // Normalize "cdrom0:\X;1" spacing
                std::memcpy(ram + a, path.c_str(), path.size() + 1);
                LOGI("boot", "fast boot: launching %s", path.c_str());
                break;
            }
        }
        cpu.hook_pc = 0xFFFFFFFF;  // one shot
    };
}

bool System::load_elf(const std::vector<u8>& elf, u32* entry_out) {
    if (elf.size() < 52 || std::memcmp(elf.data(), "\x7F" "ELF", 4) != 0) return false;
    auto r32 = [&](size_t o) { u32 v; std::memcpy(&v, &elf[o], 4); return v; };
    auto r16 = [&](size_t o) { u16 v; std::memcpy(&v, &elf[o], 2); return v; };
    u32 entry = r32(24), phoff = r32(28);
    u16 phentsize = r16(42), phnum = r16(44);
    for (u16 i = 0; i < phnum; i++) {
        size_t ph = phoff + (size_t)i * phentsize;
        if (ph + 32 > elf.size()) return false;
        if (r32(ph) != 1) continue;  // PT_LOAD
        u32 off = r32(ph + 4), vaddr = r32(ph + 8), filesz = r32(ph + 16), memsz = r32(ph + 20);
        for (u32 b = 0; b < memsz; b++) {
            u8 v = b < filesz && off + b < elf.size() ? elf[off + b] : 0;
            bus_.write<u8>(vaddr + b, v);
        }
    }
    ee_.set_pc(entry);
    ee_.cop0[EECpu::C0_STATUS] = 0x70030C13 & ~0x6u;  // kernel-like status, ERL/EXL clear
    if (entry_out) *entry_out = entry;
    return true;
}

// ---------------- EE I/O space ----------------
u32 System::ee_read32(u32 p) {
    if (p >= 0x10000000 && p < 0x10002000) return timers_.read(p);
    if (p >= 0x10002000 && p < 0x10003000) return 0;  // IPU
    if (p >= 0x10003000 && p < 0x10003800) return gif_.read(p);
    if (p >= 0x10003800 && p < 0x10003C00) return vif0_.read(p);
    if (p >= 0x10003C00 && p < 0x10004000) return vif1_.read(p);
    if (p >= 0x10008000 && p < 0x1000F000) return dmac_.read(p);
    switch (p) {
        case 0x1000F000: return intc_.stat;
        case 0x1000F010: return intc_.mask;
        case 0x1000F130: return 0;
        case 0x1000F430: return mch_ricm_;
        case 0x1000F440: {  // MCH_DRD: RDRAM initialization handshake
            if (!((mch_ricm_ >> 6) & 0xF)) {
                switch ((mch_ricm_ >> 16) & 0xFFF) {
                    case 0x21: if (rdram_sdevid_ < 2) { rdram_sdevid_++; return 0x1F; } return 0;
                    case 0x23: return 0x0D0D;
                    case 0x24: return 0x0090;
                    case 0x40: return mch_ricm_ & 0x1F;
                }
            }
            return 0;
        }
        case 0x1000F520: return dmac_.read(p);
    }
    if (p >= 0x1000F200 && p < 0x1000F300) return sif_.ee_read(p);
    if (p >= 0x12000000 && p < 0x12002000) return (u32)(gs_.read_priv(p & ~7u) >> ((p & 4) * 8));
    return 0;
}

u64 System::ee_read64(u32 p) {
    if (p >= 0x12000000 && p < 0x12002000) return gs_.read_priv(p);
    return ee_read32(p) | ((u64)ee_read32(p + 4) << 32);
}

u128 System::ee_read128(u32 p) {
    u128 v;
    if (p >= 0x10007000 && p < 0x10008000) return v;  // IPU out FIFO
    for (int i = 0; i < 4; i++) v.w[i] = ee_read32(p + i * 4);
    return v;
}

void System::vu1_code_write(u32 p, const void* data, int size) {
    u32 off = (p - 0x11008000) & (vu1_.code_size() - 1);
    if (std::memcmp(vu1_.code() + off, data, size) == 0) return;
    std::memcpy(vu1_.code() + off, data, size);
    vu1_.code_written(off, size);
}

void System::ee_write(u32 p, u32 v, int size) {
    if (p >= 0x11008000 && p < 0x1100C000) { vu1_code_write(p, &v, size); return; }
    if (p >= 0x10000000 && p < 0x10002000) { timers_.write(p, v); return; }
    if (p >= 0x10003000 && p < 0x10003800) { gif_.write(p, v); return; }
    if (p >= 0x10003800 && p < 0x10003C00) { vif0_.write_reg(p, v); return; }
    if (p >= 0x10003C00 && p < 0x10004000) { vif1_.write_reg(p, v); return; }
    if (p >= 0x10008000 && p < 0x1000F000) { dmac_.write(p, v); update_interrupts(); return; }
    switch (p) {
        case 0x1000F000: intc_.stat &= ~v; update_interrupts(); return;
        case 0x1000F010: intc_.mask ^= v & 0x7FFF; update_interrupts(); return;
        case 0x1000F180: console_output.push_back((char)v); return;  // KPUTCHAR
        case 0x1000F430:
            if ((((v >> 16) & 0xFFF) == 0x21) && (((v >> 6) & 0xF) == 1) && (((mch_drd_ >> 7) & 1) == 0))
                rdram_sdevid_ = 0;
            mch_ricm_ = v & ~0x80000000u;
            return;
        case 0x1000F440: mch_drd_ = v; return;
        case 0x1000F590: dmac_.write(p, v); return;
    }
    if (p >= 0x1000F200 && p < 0x1000F300) { sif_.ee_write(p, v); return; }
    if (p >= 0x12000000 && p < 0x12002000) { gs_.write_priv32(p, v); update_interrupts(); return; }
}

void System::ee_write64(u32 p, u64 v) {
    if (p >= 0x11008000 && p < 0x1100C000) { vu1_code_write(p, &v, 8); return; }
    if (p >= 0x12000000 && p < 0x12002000) { gs_.write_priv(p, v); update_interrupts(); return; }
    ee_write(p, (u32)v, 4);
    ee_write(p + 4, (u32)(v >> 32), 4);
}

void System::ee_write128(u32 p, const u128& v) {
    if (p >= 0x11008000 && p < 0x1100C000) { vu1_code_write(p, &v, 16); return; }
    switch (p & 0xFFFFF000) {
        case 0x10004000: vif0_.write_fifo(v); return;
        case 0x10005000: vif1_.write_fifo(v); return;
        case 0x10006000: gif_.write_qw(3, v); return;
        case 0x10007000: return;  // IPU in FIFO
    }
    ee_write64(p, v.d[0]);
    ee_write64(p + 8, v.d[1]);
}

// ---------------- Scheduler ----------------
void System::update_interrupts() {
    ee_.set_int0(intc_.pending());
    ee_.set_int1(dmac_.int1_pending());
}

void System::scanline_events(int line) {
    const int vblank_line = pal_ ? 288 : 240;
    timers_.hblank();
    iop_->hblank();
    if (line == vblank_line) {
        intc_.raise(Intc::VBLANK_START);
        gs_.vblank_start();
        timers_.vblank_start();
        iop_->raise(Iop::VBLANK);
    }
    if (line == 0) {
        intc_.raise(Intc::VBLANK_END);
        gs_.vblank_end();
        timers_.vblank_end();
        iop_->raise(Iop::EVBLANK);
    }
}

void System::run_cycles(u64 ee_cycles) {
    const int lines = pal_ ? 313 : 263;
    const double fps = pal_ ? 50.0 : 59.94;
    const u64 cycles_per_line = (u64)(kEEClock / fps / lines);
    u64 done = 0;
    while (done < ee_cycles) {
        update_interrupts();
        int n = ee_.run(kSliceCycles);
        iop_->run(n / 8);
        timers_.advance(n / 2);
        dmac_.run();
        done += n;
        line_cycles_ += n;
        while (line_cycles_ >= cycles_per_line) {
            line_cycles_ -= cycles_per_line;
            line_ = (line_ + 1) % lines;
            scanline_events(line_);
        }
    }
}

void System::run_frame() {
    const double fps = pal_ ? 50.0 : 59.94;
    gs_.prims_this_frame = 0;
    gs_.pixels_this_frame = 0;
    run_cycles((u64)(kEEClock / fps));
    gs_.sync();  // let the GS thread finish this frame's drawing
    frame_count++;
}
