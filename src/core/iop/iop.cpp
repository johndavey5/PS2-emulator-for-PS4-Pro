#include "iop.h"
#include "core/sif.h"
#include "core/system.h"
#include "common/log.h"

Iop::Iop(u8* ram, const u8* bios, Sif& sif, PadState* pads) : cpu_(*this), ram_(ram), bios_(bios), sif_(sif) {
    sio2_.attach_pads(pads);
    reset();
}

void Iop::reset() {
    cpu_.reset();
    cdvd_.reset();
    sio2_.reset();
    i_stat_ = i_mask_ = i_ctrl_ = 0;
    for (auto& d : dma_) d = DmaChan();
    dpcr_ = 0x07777777; dpcr2_ = 0x07777777;
    dicr_ = dicr2_ = 0;
    for (auto& t : t_) t = Timer();
    std::memset(scratch_, 0, sizeof(scratch_));
    std::memset(spu2_regs_, 0, sizeof(spu2_regs_));
}

static FORCE_INLINE u32 iop_phys(u32 a) { return a & 0x1FFFFFFF; }

// ---------------- Memory ----------------
#define IOP_MEM_ACCESS(T, NAME)                                                           \
    T Iop::NAME(u32 addr) {                                                                \
        u32 p = iop_phys(addr);                                                            \
        T v;                                                                               \
        if (p < 0x00800000) { std::memcpy(&v, ram_ + (p & 0x1FFFFF), sizeof(T)); return v; } \
        if (p >= 0x1FC00000 && p < 0x20000000) { std::memcpy(&v, bios_ + (p & 0x3FFFFF), sizeof(T)); return v; } \
        if (p >= 0x1F800000 && p < 0x1F800400) { std::memcpy(&v, scratch_ + (p & 0x3FF), sizeof(T)); return v; } \
        if (addr == 0xFFFE0130) return (T)cache_ctrl_;                                     \
        return (T)io_read(p, sizeof(T));                                                   \
    }
IOP_MEM_ACCESS(u32, read32)
IOP_MEM_ACCESS(u16, read16)
IOP_MEM_ACCESS(u8, read8)

#define IOP_MEM_WRITE(T, NAME)                                                            \
    void Iop::NAME(u32 addr, T v) {                                                        \
        u32 p = iop_phys(addr);                                                            \
        if (p < 0x00800000) {                                                              \
            if (UNLIKELY(code_page_[(p & 0x1FFFFF) >> 12])) ram_written(p, sizeof(T));     \
            std::memcpy(ram_ + (p & 0x1FFFFF), &v, sizeof(T));                             \
            return;                                                                        \
        }                                                                                  \
        if (p >= 0x1F800000 && p < 0x1F800400) { std::memcpy(scratch_ + (p & 0x3FF), &v, sizeof(T)); return; } \
        if (addr == 0xFFFE0130) { cache_ctrl_ = v; return; }                               \
        if (p >= 0x1FC00000 && p < 0x20000000) return;                                     \
        io_write(p, v, sizeof(T));                                                         \
    }
IOP_MEM_WRITE(u32, write32)
IOP_MEM_WRITE(u16, write16)
IOP_MEM_WRITE(u8, write8)

u32 Iop::io_read(u32 p, int size) {
    if (p >= 0x1D000000 && p < 0x1D000100) return sif_.iop_read(p);
    if (p >= 0x1F402000 && p < 0x1F402100) return cdvd_.read(p);
    if (p >= 0x1F808200 && p < 0x1F808300) return sio2_.read(p);
    if (p >= 0x1F900000 && p < 0x1F901000) {
        u32 r = (p & 0xFFF) >> 1;
        u16 v = spu2_regs_[r & 0x7FF];
        // STATX (core0 0x344, core1 0x744): never report "busy".
        if ((p & 0x3FF) == 0x344) v &= ~0x480u;
        return v;
    }
    switch (p) {
        case 0x1F801070: return i_stat_;
        case 0x1F801074: return i_mask_;
        case 0x1F801078: { u32 v = i_ctrl_; i_ctrl_ = 0; update_irq(); return v; }
    }
    if ((p >= 0x1F801080 && p < 0x1F801100) || (p >= 0x1F801500 && p < 0x1F801580)) return dma_read(p);
    if (p >= 0x1F801100 && p < 0x1F801130) {
        Timer& t = t_[(p >> 4) & 3];
        switch (p & 0xC) { case 0: return t.count & 0xFFFF; case 4: { u32 m = t.mode; t.mode &= ~0x1800u; return m; } case 8: return t.target; }
    }
    if (p >= 0x1F801480 && p < 0x1F8014B0) {
        Timer& t = t_[3 + ((p >> 4) & 3) - 0];
        switch (p & 0xC) { case 0: return t.count; case 4: { u32 m = t.mode; t.mode &= ~0x1800u; return m; } case 8: return t.target; }
    }
    if (p >= 0x1F801000 && p < 0x1F801100) return misc_[(p >> 2) & 63];
    if (p >= 0x1F801400 && p < 0x1F801480) return misc_[(p >> 2) & 63];
    if (p >= 0x1F801450 && p < 0x1F801460) return 0;
    if (p >= 0x10000000 && p < 0x10010000) return 0;  // DEV9/SPEED: not present
    return 0;
}

void Iop::io_write(u32 p, u32 v, int size) {
    if (p >= 0x1D000000 && p < 0x1D000100) { sif_.iop_write(p, v); return; }
    if (p >= 0x1F402000 && p < 0x1F402100) { cdvd_.write(p, (u8)v); return; }
    if (p >= 0x1F808200 && p < 0x1F808300) { sio2_.write(p, v); return; }
    if (p >= 0x1F900000 && p < 0x1F901000) { spu2_regs_[((p & 0xFFF) >> 1) & 0x7FF] = (u16)v; return; }
    switch (p) {
        case 0x1F801070: i_stat_ &= v; update_irq(); return;
        case 0x1F801074: i_mask_ = v; update_irq(); return;
        case 0x1F801078: i_ctrl_ = v & 1; update_irq(); return;
        case 0x1F802070: return;  // POST
    }
    if ((p >= 0x1F801080 && p < 0x1F801100) || (p >= 0x1F801500 && p < 0x1F801580)) { dma_write(p, v); return; }
    if (p >= 0x1F801100 && p < 0x1F801130) {
        Timer& t = t_[(p >> 4) & 3];
        switch (p & 0xC) {
            case 0: t.count = v & 0xFFFF; break;
            case 4: t.mode = (v & 0x3FF) | 0x400; t.count = 0; break;
            case 8: t.target = v & 0xFFFF; break;
        }
        return;
    }
    if (p >= 0x1F801480 && p < 0x1F8014B0) {
        Timer& t = t_[3 + ((p >> 4) & 3)];
        switch (p & 0xC) {
            case 0: t.count = v; break;
            case 4: t.mode = (v & 0x3FF) | 0x400 | (v & 0x6000); t.count = 0; break;
            case 8: t.target = v; break;
        }
        return;
    }
    if (p >= 0x1F801000 && p < 0x1F801480) { misc_[(p >> 2) & 63] = v; return; }
}

// ---------------- Interrupts ----------------
void Iop::update_irq() { cpu_.set_irq((i_ctrl_ & 1) && (i_stat_ & i_mask_)); }

// ---------------- DMA ----------------
static int dma_channel(u32 p) {
    if (p >= 0x1F801080 && p < 0x1F8010F0) return (p - 0x1F801080) >> 4;
    if (p >= 0x1F801500 && p < 0x1F801570) return 7 + ((p - 0x1F801500) >> 4);
    return -1;
}

u32 Iop::dma_read(u32 p) {
    switch (p) {
        case 0x1F8010F0: return dpcr_;
        case 0x1F8010F4: return dicr_;
        case 0x1F801570: return dpcr2_;
        case 0x1F801574: return dicr2_;
        case 0x1F801578: return dmacen_;
        case 0x1F80157C: return dmacinten_;
    }
    int c = dma_channel(p);
    if (c < 0 || c > 12) return 0;
    switch (p & 0xC) {
        case 0: return dma_[c].madr;
        case 4: return dma_[c].bcr;
        case 8: return dma_[c].chcr;
        default: return dma_[c].tadr;
    }
}

void Iop::dma_write(u32 p, u32 v) {
    auto write_dicr = [](u32& r, u32 v) {
        u32 flags = r & 0x7F000000;
        flags &= ~(v & 0x7F000000);
        r = (v & 0x00FFFFFF) | flags;
    };
    switch (p) {
        case 0x1F8010F0: dpcr_ = v; return;
        case 0x1F8010F4: write_dicr(dicr_, v); return;
        case 0x1F801570: dpcr2_ = v; return;
        case 0x1F801574: write_dicr(dicr2_, v); return;
        case 0x1F801578: dmacen_ = v; return;
        case 0x1F80157C: dmacinten_ = v; return;
    }
    int c = dma_channel(p);
    if (c < 0 || c > 12) return;
    DmaChan& d = dma_[c];
    switch (p & 0xC) {
        case 0: d.madr = v & 0xFFFFFF; break;
        case 4: d.bcr = v; break;
        case 8: d.chcr = v; if (v & 0x01000000) dma_start(c); break;
        default: d.tadr = v & 0xFFFFFF; break;
    }
}

void Iop::dma_complete(int c) {
    DmaChan& d = dma_[c];
    d.chcr &= ~0x01000000u;
    d.waiting = false;
    u32& dicr = c < 7 ? dicr_ : dicr2_;
    int bit = c < 7 ? c : c - 7;
    if (dicr & (1u << (16 + bit))) {
        dicr |= 1u << (24 + bit);
        if (dicr & 0x800000) raise(DMA);
    }
}

void Iop::dma_start(int c) {
    DmaChan& d = dma_[c];
    u32 words = (d.bcr & 0xFFFF) * ((d.bcr >> 16) ? (d.bcr >> 16) : 1);
    switch (c) {
        case 3: {  // CDVD
            ram_written(d.madr, words * 4);
            u32 n = cdvd_.dma_read(ram_ + (d.madr & 0x1FFFFF), words * 4);
            d.madr += n;
            dma_complete(c);
            break;
        }
        case 4: case 7: dma_complete(c); raise(SPU2); break;   // SPU2 cores
        case 9: case 10: d.waiting = true; run_sif(c); break;  // SIF0 / SIF1
        case 11: {  // SIO2 in: command bytes to the FIFO
            for (u32 i = 0; i < words * 4; i++) sio2_.write_fifo(ram_[(d.madr + i) & 0x1FFFFF]);
            dma_complete(c);
            break;
        }
        case 12: {  // SIO2 out
            ram_written(d.madr, words * 4);
            for (u32 i = 0; i < words * 4; i++) ram_[(d.madr + i) & 0x1FFFFF] = sio2_.read_fifo();
            dma_complete(c);
            break;
        }
        default: dma_complete(c); break;
    }
}

void Iop::run_sif(int c) {
    DmaChan& d = dma_[c];
    if (!d.waiting) return;
    if (c == 9) {  // SIF0: IOP -> EE, chained IOP tags in memory
        for (int guard = 0; guard < 4096; guard++) {
            u32 tag0, tag1;
            std::memcpy(&tag0, ram_ + (d.tadr & 0x1FFFFF), 4);
            std::memcpy(&tag1, ram_ + ((d.tadr + 4) & 0x1FFFFF), 4);
            u32 addr = tag0 & 0xFFFFFF, words = (tag1 + 3) & ~3u;
            if (d.chcr & 0x100) {  // EE tag follows the IOP tag
                u32 e0, e1;
                std::memcpy(&e0, ram_ + ((d.tadr + 8) & 0x1FFFFF), 4);
                std::memcpy(&e1, ram_ + ((d.tadr + 12) & 0x1FFFFF), 4);
                sif_.sif0.push_back(e0); sif_.sif0.push_back(e1);
                sif_.sif0.push_back(0); sif_.sif0.push_back(0);
                d.tadr += 16;
            } else {
                d.tadr += 8;
            }
            for (u32 i = 0; i < words; i++) {
                u32 w;
                std::memcpy(&w, ram_ + ((addr + i * 4) & 0x1FFFFF), 4);
                sif_.sif0.push_back(w);
            }
            if (tag0 & 0xC0000000) break;  // end / IRQ
        }
        dma_complete(c);
        return;
    }
    // SIF1: EE -> IOP, 4-word headers in the FIFO
    while (sif_.sif1.size() >= 4) {
        u32 h0 = sif_.sif1[0], h1 = sif_.sif1[1];
        u32 words = (h1 + 3) & ~3u;
        if (sif_.sif1.size() < 4 + words) return;  // wait for the rest
        for (int i = 0; i < 4; i++) sif_.sif1.pop_front();
        u32 addr = h0 & 0xFFFFFF;
        if (words) ram_written(addr, words * 4);
        for (u32 i = 0; i < words; i++) {
            u32 w = sif_.sif1.front();
            sif_.sif1.pop_front();
            std::memcpy(ram_ + ((addr + i * 4) & 0x1FFFFF), &w, 4);
        }
        if (h0 & 0xC0000000) { dma_complete(c); return; }
    }
}

// ---------------- Timers ----------------
void Iop::timer_irq(int i) {
    Timer& t = t_[i];
    if (!(t.mode & 0x400) && !(t.mode & 0x40)) return;  // one-shot already fired
    if (t.mode & 0x80) t.mode ^= 0x400;  // toggle mode
    else t.mode &= ~0x400u;
    static const Irq irqs[6] = {TIMER0, TIMER1, TIMER2, TIMER3, TIMER4, TIMER5};
    raise(irqs[i]);
}

void Iop::timers_advance(u32 cycles) {
    for (int i = 0; i < 6; i++) {
        Timer& t = t_[i];
        bool hblank_clock = (t.mode & 0x100) && (i == 1 || i == 3);
        if (hblank_clock) continue;
        u32 div = 1;
        if (i == 2 && (t.mode & 0x200)) div = 8;
        if (i >= 4) { static const u32 d[4] = {1, 8, 16, 256}; div = d[(t.mode >> 13) & 3]; }
        t.frac += cycles;
        u32 n = t.frac / div;
        t.frac %= div;
        if (!n) continue;
        u64 max = i < 3 ? 0xFFFF : 0xFFFFFFFFull;
        u64 old = t.count, nc = old + n;
        if (old < t.target && nc >= t.target) {
            t.mode |= 0x800;
            if (t.mode & 0x10) timer_irq(i);
            if (t.mode & 0x08) nc -= t.target;
        }
        if (nc > max) {
            t.mode |= 0x1000;
            if (t.mode & 0x20) timer_irq(i);
            nc &= max;
        }
        t.count = (u32)nc;
    }
}

void Iop::hblank() {
    for (int i : {1, 3}) {
        Timer& t = t_[i];
        if (!(t.mode & 0x100)) continue;
        t.count++;
        if (t.count == t.target) {
            t.mode |= 0x800;
            if (t.mode & 0x10) timer_irq(i);
            if (t.mode & 0x08) t.count = 0;
        }
    }
}

void Iop::run(int cycles) {
    update_irq();
    cpu_.run(cycles);
    timers_advance(cycles);
    if (cdvd_.tick(cycles)) raise(CDVD);
    if (sio2_.irq_pending) { sio2_.irq_pending = false; raise(SIO2); }
    if (dma_[10].waiting) run_sif(10);
    update_irq();
}
