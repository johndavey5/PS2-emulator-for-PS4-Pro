#include "timers.h"
#include "intc.h"

void EETimers::reset() {
    for (auto& t : t_) t = Timer();
}

void EETimers::check(int i, u32 old, u32 n) {
    Timer& t = t_[i];
    u32 cmp = t.comp & 0xFFFF;
    bool irq = false;
    // Compare match somewhere in (old, old+n]
    if (cmp > old && cmp <= old + n) {
        if (t.mode & 0x100) { if (!(t.mode & 0x400)) irq = true; t.mode |= 0x400; }
        if (t.mode & 0x40) t.count = (old + n - cmp) % (cmp ? cmp : 0x10000);
    }
    if (t.count > 0xFFFF) {
        if (t.mode & 0x200) { if (!(t.mode & 0x800)) irq = true; t.mode |= 0x800; }
        t.count &= 0xFFFF;
    }
    if (irq) intc_.raise((Intc::Source)(Intc::TIMER0 + i));
}

void EETimers::tick(int i, u32 n) {
    Timer& t = t_[i];
    if (!(t.mode & 0x80) || n == 0) return;  // CUE
    u32 old = t.count;
    t.count += n;
    check(i, old, n);
}

void EETimers::advance(u32 bus_cycles) {
    for (int i = 0; i < 4; i++) {
        Timer& t = t_[i];
        u32 clk = t.mode & 3;
        if (clk == 3) continue;  // HBLANK clocked
        static const u32 div[3] = {1, 16, 256};
        t.frac += bus_cycles;
        u32 n = t.frac / div[clk];
        t.frac %= div[clk];
        tick(i, n);
    }
}

void EETimers::hblank() {
    for (int i = 0; i < 4; i++)
        if ((t_[i].mode & 3) == 3) tick(i, 1);
}

void EETimers::vblank_start() {
    // Gate on VBLANK (GATS=1) with GATM modes: 2 = reset on rising edge.
    for (int i = 0; i < 4; i++) {
        Timer& t = t_[i];
        if (!(t.mode & 4) || !(t.mode & 8)) continue;
        u32 gatm = (t.mode >> 4) & 3;
        if (gatm == 1 || gatm == 3) t.count = 0;
    }
}

void EETimers::vblank_end() {
    for (int i = 0; i < 4; i++) {
        Timer& t = t_[i];
        if (!(t.mode & 4) || !(t.mode & 8)) continue;
        u32 gatm = (t.mode >> 4) & 3;
        if (gatm == 2 || gatm == 3) t.count = 0;
    }
}

u32 EETimers::read(u32 addr) {
    int i = (addr >> 11) & 3;
    switch (addr & 0x30) {
        case 0x00: return t_[i].count & 0xFFFF;
        case 0x10: return t_[i].mode;
        case 0x20: return t_[i].comp;
        case 0x30: return t_[i].hold;
    }
    return 0;
}

void EETimers::write(u32 addr, u32 v) {
    int i = (addr >> 11) & 3;
    Timer& t = t_[i];
    switch (addr & 0x30) {
        case 0x00: t.count = v & 0xFFFF; break;
        case 0x10:
            // EQUF/OVFF are write-1-to-clear.
            t.mode = (v & 0x3FF) | (t.mode & 0xC00 & ~(v & 0xC00));
            if (v & 0x80) t.frac = 0;
            break;
        case 0x20: t.comp = v & 0xFFFF; break;
        case 0x30: t.hold = v & 0xFFFF; break;
    }
}
