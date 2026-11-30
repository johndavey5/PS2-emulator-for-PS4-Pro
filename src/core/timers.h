#pragma once
#include "common/types.h"
struct Intc;

// The four EE timers (bus clock = EE clock / 2).
class EETimers {
public:
    explicit EETimers(Intc& intc) : intc_(intc) {}
    void reset();
    void advance(u32 bus_cycles);
    void hblank();
    void vblank_start();
    void vblank_end();
    u32 read(u32 addr);
    void write(u32 addr, u32 value);

private:
    struct Timer {
        u32 count = 0, mode = 0, comp = 0, hold = 0;
        u32 frac = 0;  // fractional cycles for prescaled clocks
        bool gated_off = false;
    };
    void tick(int i, u32 n);
    void check(int i, u32 old, u32 n);
    Timer t_[4];
    Intc& intc_;
};
