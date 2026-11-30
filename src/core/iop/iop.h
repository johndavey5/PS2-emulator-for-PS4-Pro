#pragma once
#include "common/types.h"
#include "iop_cpu.h"
#include "cdvd.h"
#include "sio2.h"
#include <memory>
#include <string>

struct Sif;
struct PadState;

// The I/O processor subsystem: R3000A + 2 MiB RAM + its peripherals.
class Iop : public IopBus {
public:
    enum Irq {
        VBLANK = 0, SBUS = 1, CDVD = 2, DMA = 3, TIMER0 = 4, TIMER1 = 5, TIMER2 = 6, SIO0 = 7,
        SPU2 = 9, EVBLANK = 11, DEV9 = 13, TIMER3 = 14, TIMER4 = 15, TIMER5 = 16, SIO2 = 17,
    };
    Iop(u8* ram, const u8* bios, Sif& sif, PadState* pads);
    void reset();
    void run(int cycles);
    void raise(Irq i) { i_stat_ |= 1u << i; }
    void hblank();
    void set_disc(DiscImage* d) { cdvd_.set_disc(d); }

    IopCpu& cpu() { return cpu_; }
    u8* ram() { return ram_; }
    std::string* tty = nullptr;  // receives IOP printf output when set

    // IopBus
    u32 read32(u32 addr) override;
    u16 read16(u32 addr) override;
    u8 read8(u32 addr) override;
    void write32(u32 addr, u32 v) override;
    void write16(u32 addr, u16 v) override;
    void write8(u32 addr, u8 v) override;

private:
    u32 io_read(u32 addr, int size);
    void io_write(u32 addr, u32 v, int size);
    void dma_write(u32 addr, u32 v);
    u32 dma_read(u32 addr);
    void dma_start(int ch);
    void dma_complete(int ch);
    void run_sif(int ch);
    void timers_advance(u32 cycles);
    void timer_irq(int i);
    void update_irq();

    IopCpu cpu_;
    u8* ram_;
    const u8* bios_;
    Sif& sif_;
    u8 scratch_[1024] = {};
    Cdvd cdvd_;
    Sio2 sio2_;

    u32 i_stat_ = 0, i_mask_ = 0, i_ctrl_ = 0;
    struct DmaChan { u32 madr = 0, bcr = 0, chcr = 0, tadr = 0; bool waiting = false; };
    DmaChan dma_[13];
    u32 dpcr_ = 0, dicr_ = 0, dpcr2_ = 0, dicr2_ = 0, dmacen_ = 0, dmacinten_ = 0;

    struct Timer { u32 count = 0, mode = 0, target = 0; u32 frac = 0; };
    Timer t_[6];
    u16 spu2_regs_[0x800] = {};
    u32 misc_[64] = {};  // assorted config registers (SSBUS etc.)
    u32 cache_ctrl_ = 0;
};
