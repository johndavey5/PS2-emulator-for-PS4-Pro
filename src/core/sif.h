#pragma once
#include "common/types.h"
#include <deque>

// Subsystem Interface between EE and IOP: mailbox registers + two DMA FIFOs.
struct Sif {
    u32 mscom = 0, smcom = 0, msflg = 0, smflg = 0, ctrl = 0, bd6 = 0;
    std::deque<u32> sif0;  // IOP -> EE
    std::deque<u32> sif1;  // EE -> IOP

    void reset() {
        mscom = smcom = msflg = smflg = ctrl = bd6 = 0;
        sif0.clear();
        sif1.clear();
    }
    // EE side (0x1000F200)
    u32 ee_read(u32 addr) {
        switch (addr & 0xF0) {
            case 0x00: return mscom;
            case 0x10: return smcom;
            case 0x20: return msflg;
            case 0x30: return smflg;
            case 0x40: return ctrl;
            case 0x60: return bd6;
        }
        return 0;
    }
    void ee_write(u32 addr, u32 v) {
        switch (addr & 0xF0) {
            case 0x00: mscom = v; break;
            case 0x20: msflg |= v; break;
            case 0x30: smflg &= ~v; break;
            case 0x40: if (v & 0x100) ctrl &= ~0x100u; else ctrl |= 0x100; break;
            case 0x60: bd6 = v; break;
        }
    }
    // IOP side (0x1D000000)
    u32 iop_read(u32 addr) {
        switch (addr & 0xF0) {
            case 0x00: return mscom;
            case 0x10: return smcom;
            case 0x20: return msflg;
            case 0x30: return smflg;
            case 0x40: return ctrl | 0xF0000002;
            case 0x60: return bd6;
        }
        return 0;
    }
    void iop_write(u32 addr, u32 v) {
        switch (addr & 0xF0) {
            case 0x10: smcom = v; break;
            case 0x20: msflg &= ~v; break;
            case 0x30: smflg |= v; break;
            case 0x40: ctrl = (ctrl & ~0xF0u) | (v & 0xF0); if (!(v & 0x100)) ctrl &= ~0x100u; break;
            case 0x60: bd6 = v; break;
        }
    }
};
