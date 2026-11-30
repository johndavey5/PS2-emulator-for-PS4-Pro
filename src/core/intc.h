#pragma once
#include "common/types.h"

// EE interrupt controller (I_STAT / I_MASK) feeding INT0 of the EE core.
struct Intc {
    enum Source {
        GS = 0, SBUS = 1, VBLANK_START = 2, VBLANK_END = 3, VIF0 = 4, VIF1 = 5, VU0 = 6, VU1 = 7,
        IPU = 8, TIMER0 = 9, TIMER1 = 10, TIMER2 = 11, TIMER3 = 12, SFIFO = 13, VU0WD = 14,
    };
    u32 stat = 0, mask = 0;
    void raise(Source s) { stat |= 1u << s; }
    bool pending() const { return (stat & mask) != 0; }
};
