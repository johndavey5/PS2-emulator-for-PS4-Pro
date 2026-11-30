#include "gif.h"
#include "gs/gs.h"

void Gif::reset() {
    for (auto& p : p_) p = PathState();
    ctrl_ = mode_ = 0;
    path3_masked = false;
}

bool Gif::write_qw(int path, const u128& qw) {
    PathState& p = p_[path - 1];
    if (!p.active) {
        // New GIF tag
        u64 lo = qw.d[0];
        p.nloop = lo & 0x7FFF;
        p.eop = (lo >> 15) & 1;
        p.flg = (lo >> 58) & 3;
        p.nreg = (lo >> 60) & 15;
        if (p.nreg == 0) p.nreg = 16;
        p.regs = qw.d[1];
        p.reg_index = 0;
        if ((lo >> 46) & 1) gs_.write_reg(0x00, (lo >> 47) & 0x7FF);  // PRE: PRIM
        if (p.nloop == 0) return p.eop;
        p.active = true;
        return false;
    }
    switch (p.flg) {
        case 0: {  // PACKED
            u32 reg = (p.regs >> (p.reg_index * 4)) & 15;
            gs_.write_packed(reg, qw);
            if (++p.reg_index >= p.nreg) { p.reg_index = 0; p.nloop--; }
            break;
        }
        case 1: {  // REGLIST: two 64-bit register values per qword
            for (int half = 0; half < 2 && p.nloop; half++) {
                u32 reg = (p.regs >> (p.reg_index * 4)) & 15;
                if (reg != 0x0E) gs_.write_reg(reg, qw.d[half]);
                if (++p.reg_index >= p.nreg) { p.reg_index = 0; p.nloop--; }
            }
            break;
        }
        default:  // IMAGE
            gs_.write_hwreg(qw.d[0]);
            gs_.write_hwreg(qw.d[1]);
            p.nloop--;
            break;
    }
    if (p.nloop == 0) {
        p.active = false;
        return p.eop;
    }
    return false;
}

u32 Gif::read(u32 addr) {
    switch (addr & 0xF0) {
        case 0x00: return ctrl_;
        case 0x10: return mode_;
        case 0x20: {  // GIF_STAT
            u32 s = 0;
            if (path3_masked) s |= 2;
            if (p_[0].active || p_[1].active || p_[2].active) s |= 0x200;  // OPH
            return s;
        }
        default: return 0;
    }
}

void Gif::write(u32 addr, u32 value) {
    switch (addr & 0xF0) {
        case 0x00:
            ctrl_ = value & 8;
            if (value & 1) reset();
            break;
        case 0x10: mode_ = value; break;
    }
}
