#include "vu.h"
#include "common/log.h"
#include "vu_jit.h"
#include <cmath>
#include <cfloat>
#include <cfenv>

static FORCE_INLINE float vin(u32 b) {
    u32 e = b & 0x7F800000;
    if (e == 0) b &= 0x80000000;
    else if (e == 0x7F800000) b = (b & 0x80000000) | 0x7F7FFFFF;
    float f;
    std::memcpy(&f, &b, 4);
    return f;
}
static FORCE_INLINE u32 bits(float f) { u32 u; std::memcpy(&u, &f, 4); return u; }
static FORCE_INLINE float fl(u32 u) { float f; std::memcpy(&f, &u, 4); return f; }

// Which VF register an upper instruction writes (0 = none / ACC only).
static int upper_dest_reg(u32 op) {
    u32 funct = op & 63;
    if (funct < 0x3C) return (op >> 6) & 31;
    u32 sp = (op & 3) | ((op >> 4) & 0x7C);
    if ((sp >= 0x10 && sp <= 0x17) || sp == 0x1D) return (op >> 16) & 31;
    return 0;
}

VU::VU(int idx) : index(idx) {
    code_size_ = idx == 0 ? 4096 : 16384;
    data_size_ = idx == 0 ? 4096 : 16384;
    code_.reset(new u8[code_size_]());
    data_.reset(new u8[data_size_]());
    reset();
}

void VU::reset() {
    for (auto& r : vf) r = u128();
    vf[0] = vf0_value();
    std::memset(vi, 0, sizeof(vi));
    acc = u128();
    Q = P = 0;
    I = 0;
    R = 0x3F800000;
    status = mac = clip = 0;
    tpc = cmsar = 0;
    running_ = false;
    ebit_delay_ = 0;
    branch_pending_ = false;
}

// Writes masked results and updates MAC + status flags (Z, S, U, O).
void VU::store_result(int dest, int fd, const float* r, bool to_acc) {
    u32 m = 0;
    u128& out = to_acc ? acc : vf[fd];
    for (int i = 0; i < 4; i++) {
        if (!(dest & (8 >> i))) continue;
        u32 b = bits(r[i]);
        u32 e = b & 0x7F800000;
        int bit = 3 - i;
        if (e == 0x7F800000) { b = (b & 0x80000000) | 0x7F7FFFFF; m |= 1u << (12 + bit); }
        else if (e == 0 && (b & 0x7FFFFF)) { b &= 0x80000000; m |= 1u << (8 + bit); }
        if ((b & 0x7FFFFFFF) == 0) m |= 1u << bit;
        if (b & 0x80000000) m |= 1u << (4 + bit);
        if (to_acc || fd != 0) out.w[i] = b;
    }
    mac = m;
    u32 low = 0;
    if (m & 0x000F) low |= 1;
    if (m & 0x00F0) low |= 2;
    if (m & 0x0F00) low |= 4;
    if (m & 0xF000) low |= 8;
    status = (status & ~0xFu) | low | (low << 6);  // Z S U O + sticky; D/I untouched
}

bool VU::upper_sets_flags(u32 op) {
    u32 funct = op & 63;
    if (funct < 0x3C) {
        if (funct >= 0x10 && funct <= 0x17) return false;  // MAXbc / MINIbc
        return !(funct == 0x1D || funct == 0x1F || funct == 0x2B || funct == 0x2F);
    }
    u32 sp = (op & 3) | ((op >> 4) & 0x7C);
    if (sp < 0x10 || (sp >= 0x18 && sp <= 0x1C) || sp == 0x1E) return true;
    return sp >= 0x20 && sp <= 0x2E && sp != 0x2B;
}

bool VU::upper_is_clip(u32 op) { return (op & 63) >= 0x3C && ((op & 3) | ((op >> 4) & 0x7C)) == 0x1F; }

// Executes a non-branch instruction pair with the hardware's parallel semantics:
// each half reads registers as they were before the pair; the upper result wins a
// register conflict; flags written by the upper op (MAC, Z/S/U/O, clip) apply after the lower op.
void VU::exec_pair(u32 upper, u32 lower) {
    int udst = upper_dest_reg(upper);
    u128 old = vf[udst];
    u32 om = mac, os = status, oc = clip;
    exec_upper(upper);
    u128 res = vf[udst];
    u32 nm = mac, ns = status, nc = clip;
    vf[udst] = old;
    mac = om; status = os; clip = oc;
    exec_lower(lower);
    if (udst) {  // the upper result wins in the lanes it writes
        int mask = (upper >> 21) & 15;
        for (int i = 0; i < 4; i++) if (mask & (8 >> i)) vf[udst].w[i] = res.w[i];
    }
    if (upper_sets_flags(upper)) {
        mac = nm;
        status = (status & ~0xFu) | (ns & 0xF) | ((ns & 0xF) << 6);
    }
    if (upper_is_clip(upper)) clip = nc;
}

// Upper (FMAC) instruction, shared by micro mode and COP2 macro mode.
void VU::exec_upper(u32 op) {
    int dest = (op >> 21) & 15, ft = (op >> 16) & 31, fs = (op >> 11) & 31, fd = (op >> 6) & 31;
    float s[4], t[4], r[4], a[4];
    for (int i = 0; i < 4; i++) { s[i] = vin(vf[fs].w[i]); t[i] = vin(vf[ft].w[i]); a[i] = vin(acc.w[i]); }
    u32 funct = op & 63;
    auto bc = [&](int c) { for (int i = 0; i < 4; i++) t[i] = vin(vf[ft].w[c]); };
    auto scal = [&](float v) { for (int i = 0; i < 4; i++) t[i] = v; };

    if (funct < 0x3C) {
        // Resolve the broadcast/scalar operand into t[], then do the arithmetic.
        int kind;  // 0 add 1 sub 2 madd 3 msub 4 max 5 mini 6 mul
        if (funct < 0x1C) { bc(funct & 3); static const int k[7] = {0, 1, 2, 3, 4, 5, 6}; kind = k[funct >> 2]; }
        else {
            switch (funct) {
                case 0x1C: scal(Q); kind = 6; break;
                case 0x1D: scal(vin(I)); kind = 4; break;
                case 0x1E: scal(vin(I)); kind = 6; break;
                case 0x1F: scal(vin(I)); kind = 5; break;
                case 0x20: scal(Q); kind = 0; break;
                case 0x21: scal(Q); kind = 2; break;
                case 0x22: scal(vin(I)); kind = 0; break;
                case 0x23: scal(vin(I)); kind = 2; break;
                case 0x24: scal(Q); kind = 1; break;
                case 0x25: scal(Q); kind = 3; break;
                case 0x26: scal(vin(I)); kind = 1; break;
                case 0x27: scal(vin(I)); kind = 3; break;
                case 0x28: kind = 0; break;
                case 0x29: kind = 2; break;
                case 0x2A: kind = 6; break;
                case 0x2B: kind = 4; break;
                case 0x2C: kind = 1; break;
                case 0x2D: kind = 3; break;
                case 0x2E: {  // OPMSUB: fd = acc - fs x ft (cross product second half)
                    r[0] = a[0] - s[1] * t[2];
                    r[1] = a[1] - s[2] * t[0];
                    r[2] = a[2] - s[0] * t[1];
                    r[3] = 0;
                    store_result(dest & 0xE, fd, r, false);
                    return;
                }
                case 0x2F: kind = 5; break;
                default: LOGW("vu", "VU%d bad upper %08x", index, op); return;
            }
        }
        for (int i = 0; i < 4; i++) {
            switch (kind) {
                case 0: r[i] = s[i] + t[i]; break;
                case 1: r[i] = s[i] - t[i]; break;
                case 2: r[i] = a[i] + s[i] * t[i]; break;
                case 3: r[i] = a[i] - s[i] * t[i]; break;
                case 4: r[i] = s[i] > t[i] ? s[i] : t[i]; break;
                case 5: r[i] = s[i] < t[i] ? s[i] : t[i]; break;
                case 6: r[i] = s[i] * t[i]; break;
            }
        }
        if (kind == 4 || kind == 5) {  // MAX/MINI don't touch flags
            for (int i = 0; i < 4; i++) if ((dest & (8 >> i)) && fd) vf[fd].w[i] = bits(r[i]);
            return;
        }
        store_result(dest, fd, r, false);
        return;
    }

    u32 sp = (op & 3) | ((op >> 4) & 0x7C);
    if (sp < 0x10 || (sp >= 0x18 && sp <= 0x1C) || sp == 0x1E || (sp >= 0x20 && sp <= 0x2D && sp != 0x2B)) {
        int kind;
        if (sp < 0x10) { bc(sp & 3); kind = sp >> 2; }  // ADDA SUBA MADDA MSUBA bc
        else if (sp < 0x1C) { bc(sp & 3); kind = 6; }   // MULAbc
        else {
            switch (sp) {
                case 0x1C: scal(Q); kind = 6; break;
                case 0x1E: scal(vin(I)); kind = 6; break;
                case 0x20: scal(Q); kind = 0; break;
                case 0x21: scal(Q); kind = 2; break;
                case 0x22: scal(vin(I)); kind = 0; break;
                case 0x23: scal(vin(I)); kind = 2; break;
                case 0x24: scal(Q); kind = 1; break;
                case 0x25: scal(Q); kind = 3; break;
                case 0x26: scal(vin(I)); kind = 1; break;
                case 0x27: scal(vin(I)); kind = 3; break;
                case 0x28: kind = 0; break;
                case 0x29: kind = 2; break;
                case 0x2A: kind = 6; break;
                case 0x2C: kind = 1; break;
                case 0x2D: kind = 3; break;
                default: return;
            }
        }
        for (int i = 0; i < 4; i++) {
            switch (kind) {
                case 0: r[i] = s[i] + t[i]; break;
                case 1: r[i] = s[i] - t[i]; break;
                case 2: r[i] = a[i] + s[i] * t[i]; break;
                case 3: r[i] = a[i] - s[i] * t[i]; break;
                default: r[i] = s[i] * t[i]; break;
            }
        }
        store_result(dest, 0, r, true);
        return;
    }
    switch (sp) {
        case 0x10: case 0x11: case 0x12: case 0x13: {  // ITOF0/4/12/15
            static const float sc[4] = {1.0f, 1.0f / 16, 1.0f / 4096, 1.0f / 32768};
            if (!ft) return;
            for (int i = 0; i < 4; i++)
                if (dest & (8 >> i)) vf[ft].w[i] = bits((float)vf[fs].sw[i] * sc[sp & 3]);
            return;
        }
        case 0x14: case 0x15: case 0x16: case 0x17: {  // FTOI0/4/12/15
            static const float sc[4] = {1.0f, 16.0f, 4096.0f, 32768.0f};
            if (!ft) return;
            for (int i = 0; i < 4; i++) {
                if (!(dest & (8 >> i))) continue;
                double v = (double)s[i] * sc[sp & 3];
                s32 o = v >= 2147483647.0 ? INT32_MAX : (v <= -2147483648.0 ? INT32_MIN : (s32)v);
                vf[ft].sw[i] = o;
            }
            return;
        }
        case 0x1D:  // ABS
            if (!ft) return;
            for (int i = 0; i < 4; i++) if (dest & (8 >> i)) vf[ft].w[i] = vf[fs].w[i] & 0x7FFFFFFF;
            return;
        case 0x1F: {  // CLIP
            float w = std::fabs(vin(vf[ft].w[3]));
            u32 c = 0;
            if (s[0] > w) c |= 1;
            if (s[0] < -w) c |= 2;
            if (s[1] > w) c |= 4;
            if (s[1] < -w) c |= 8;
            if (s[2] > w) c |= 16;
            if (s[2] < -w) c |= 32;
            clip = ((clip << 6) | c) & 0xFFFFFF;
            return;
        }
        case 0x2E:  // OPMULA
            r[0] = s[1] * t[2];
            r[1] = s[2] * t[0];
            r[2] = s[0] * t[1];
            r[3] = 0;
            store_result(0xE, 0, r, true);
            return;
        case 0x2F: return;  // NOP
        default: LOGW("vu", "VU%d bad upper special %08x", index, op); return;
    }
}

u128 VU::load_qw(u32 addr) {
    u128 v;
    if (index == 0 && (addr & 0x400) && vu1_for_vu0) {
        // VU0 reading 0x4000+: VU1 registers (VF at 0x4000, VI at 0x4200).
        u32 r = addr & 0xFF;
        if (r < 0x20) return vu1_for_vu0->vf[r];
        if (r < 0x30) { v.w[0] = vu1_for_vu0->vi[r - 0x20]; return v; }
        return v;
    }
    u32 a = (addr * 16) & (data_size_ - 1);
    std::memcpy(&v, data_.get() + a, 16);
    return v;
}

void VU::store_qw(u32 addr, int dest, const u128& v) {
    u32 a = (addr * 16) & (data_size_ - 1);
    for (int i = 0; i < 4; i++)
        if (dest & (8 >> i)) std::memcpy(data_.get() + a + i * 4, &v.w[i], 4);
}

u16 VU::load_vi(u32 addr) {
    u32 a = (addr * 16) & (data_size_ - 1);
    u16 v;
    std::memcpy(&v, data_.get() + a, 2);
    return v;
}

void VU::store_vi(u32 addr, int dest, u16 v) {
    u32 a = (addr * 16) & (data_size_ - 1);
    for (int i = 0; i < 4; i++) {
        if (dest & (8 >> i)) {
            u32 w = v;
            std::memcpy(data_.get() + a + i * 4, &w, 4);
        }
    }
}

// Lower "special" ops that exist in both micro mode and COP2 macro mode.
bool VU::exec_lower_special(u32 op, bool macro) {
    int dest = (op >> 21) & 15, ft = (op >> 16) & 31, fs = (op >> 11) & 31;
    int it = ft & 15, is = fs & 15, id = (op >> 6) & 15;
    int fsf = (op >> 21) & 3, ftf = (op >> 23) & 3;
    u32 funct = op & 63;
    if (funct < 0x3C) {
        switch (funct) {
            case 0x30: if (id) vi[id] = vi[is] + vi[it]; return true;
            case 0x31: if (id) vi[id] = vi[is] - vi[it]; return true;
            case 0x32: { s16 imm = (s16)(((op >> 6) & 31) << 11) >> 11; if (it) vi[it] = vi[is] + imm; return true; }
            case 0x34: if (id) vi[id] = vi[is] & vi[it]; return true;
            case 0x35: if (id) vi[id] = vi[is] | vi[it]; return true;
            case 0x38:  // VCALLMS
                if (macro) start((op >> 6) & 0x7FFF);
                return true;
            case 0x39:
                if (macro) start(cmsar);
                return true;
        }
        return false;
    }
    u32 sp = (op & 3) | ((op >> 4) & 0x7C);
    switch (sp) {
        case 0x30:  // MOVE
            if (ft) for (int i = 0; i < 4; i++) if (dest & (8 >> i)) vf[ft].w[i] = vf[fs].w[i];
            return true;
        case 0x31: {  // MR32
            u128 s = vf[fs];
            if (ft) for (int i = 0; i < 4; i++) if (dest & (8 >> i)) vf[ft].w[i] = s.w[(i + 1) & 3];
            return true;
        }
        case 0x34: {  // LQI
            u128 v = load_qw(vi[is]);
            if (ft) for (int i = 0; i < 4; i++) if (dest & (8 >> i)) vf[ft].w[i] = v.w[i];
            if (is) vi[is]++;
            return true;
        }
        case 0x35: store_qw(vi[it], dest, vf[fs]); if (it) vi[it]++; return true;  // SQI
        case 0x36: {  // LQD
            if (is) vi[is]--;
            u128 v = load_qw(vi[is]);
            if (ft) for (int i = 0; i < 4; i++) if (dest & (8 >> i)) vf[ft].w[i] = v.w[i];
            return true;
        }
        case 0x37: if (it) vi[it]--; store_qw(vi[it], dest, vf[fs]); return true;  // SQD
        case 0x38: {  // DIV
            float n = vin(vf[fs].w[fsf]), d = vin(vf[ft].w[ftf]);
            status &= ~0x30u;
            if (d == 0.0f) {
                status |= (n == 0.0f) ? 0x410 : 0x820;
                Q = fl(((bits(n) ^ bits(d)) & 0x80000000) | 0x7F7FFFFF);
            } else {
                Q = n / d;
                if (!std::isfinite(Q)) Q = fl((bits(Q) & 0x80000000) | 0x7F7FFFFF);
            }
            return true;
        }
        case 0x39: {  // SQRT
            float d = vin(vf[ft].w[ftf]);
            status &= ~0x30u;
            if (d < 0) status |= 0x410;
            Q = std::sqrt(std::fabs(d));
            return true;
        }
        case 0x3A: {  // RSQRT
            float n = vin(vf[fs].w[fsf]), d = vin(vf[ft].w[ftf]);
            status &= ~0x30u;
            if (d == 0.0f) {
                status |= 0x820;
                Q = fl(((bits(n) ^ bits(d)) & 0x80000000) | 0x7F7FFFFF);
            } else {
                if (d < 0) status |= 0x410;
                Q = n / std::sqrt(std::fabs(d));
            }
            return true;
        }
        case 0x3B: return true;  // WAITQ
        case 0x3C: if (it) vi[it] = (u16)vf[fs].w[fsf]; return true;  // MTIR
        case 0x3D:  // MFIR
            if (ft) for (int i = 0; i < 4; i++) if (dest & (8 >> i)) vf[ft].sw[i] = (s16)vi[is];
            return true;
        case 0x3E: {  // ILWR
            u32 a = (vi[is] * 16) & (data_size_ - 1);
            int c = (dest & 8) ? 0 : (dest & 4) ? 1 : (dest & 2) ? 2 : 3;
            u16 v;
            std::memcpy(&v, data_.get() + a + c * 4, 2);
            if (it) vi[it] = v;
            return true;
        }
        case 0x3F: store_vi(vi[is], dest, vi[it]); return true;  // ISWR
        case 0x40: {  // RNEXT
            u32 x = R & 0x7FFFFF;
            for (int i = 0; i < 1; i++) {
                u32 b = ((x >> 4) ^ (x >> 22)) & 1;
                x = ((x << 1) | b) & 0x7FFFFF;
            }
            R = 0x3F800000 | x;
        }
            [[fallthrough]];
        case 0x41:  // RGET
            if (ft) for (int i = 0; i < 4; i++) if (dest & (8 >> i)) vf[ft].w[i] = R;
            return true;
        case 0x42: R = 0x3F800000 | (vf[fs].w[fsf] & 0x7FFFFF); return true;
        case 0x43: R = 0x3F800000 | ((R ^ vf[fs].w[fsf]) & 0x7FFFFF); return true;
    }
    return false;
}

void VU::exec_lower(u32 op) {
    u32 opc = op >> 25;
    int dest = (op >> 21) & 15, ft = (op >> 16) & 31, fs = (op >> 11) & 31;
    int it = ft & 15, is = fs & 15;
    s32 imm11 = (s32)(op << 21) >> 21;
    u32 imm15 = (op & 0x7FF) | ((op >> 10) & 0x7800);
    auto jump = [&](u32 target) {
        branch_pending_ = true;
        branch_target_ = target & ((code_size_ / 8) - 1);
        delay_ = 2;
    };
    switch (opc) {
        case 0x00: {  // LQ
            u128 v = load_qw((u16)(vi[is] + imm11));
            if (ft) for (int i = 0; i < 4; i++) if (dest & (8 >> i)) vf[ft].w[i] = v.w[i];
            return;
        }
        case 0x01: store_qw((u16)(vi[it] + imm11), dest, vf[fs]); return;
        case 0x04: {
            u32 a = (((u16)(vi[is] + imm11)) * 16) & (data_size_ - 1);
            int c = (dest & 8) ? 0 : (dest & 4) ? 1 : (dest & 2) ? 2 : 3;
            u16 v;
            std::memcpy(&v, data_.get() + a + c * 4, 2);
            if (it) vi[it] = v;
            return;
        }
        case 0x05: store_vi((u16)(vi[is] + imm11), dest, vi[it]); return;
        case 0x08: if (it) vi[it] = vi[is] + imm15; return;
        case 0x09: if (it) vi[it] = vi[is] - imm15; return;
        case 0x10: vi[1] = (clip & 0xFFFFFF) == (op & 0xFFFFFF); return;  // FCEQ
        case 0x11: clip = op & 0xFFFFFF; return;                              // FCSET
        case 0x12: vi[1] = (clip & op & 0xFFFFFF) != 0; return;               // FCAND
        case 0x13: vi[1] = ((clip | op) & 0xFFFFFF) == 0xFFFFFF; return;      // FCOR
        case 0x14: { u32 m = ((op >> 10) & 0x800) | (op & 0x7FF); if (it) vi[it] = (status & 0xFFF) == m; return; }
        case 0x15: { u32 m = ((op >> 10) & 0x800) | (op & 0x7FF); status = (status & 0x3F) | (m & 0xFC0); return; }
        case 0x16: { u32 m = ((op >> 10) & 0x800) | (op & 0x7FF); if (it) vi[it] = (status & m) != 0; return; }
        case 0x17: { u32 m = ((op >> 10) & 0x800) | (op & 0x7FF); if (it) vi[it] = (status | m) & 0xFFF; return; }
        case 0x18: if (it) vi[it] = (mac & 0xFFFF) == vi[is]; return;  // FMEQ
        case 0x1A: if (it) vi[it] = mac & vi[is]; return;              // FMAND
        case 0x1B: if (it) vi[it] = (mac | vi[is]) & 0xFFFF; return;   // FMOR
        case 0x1C: if (it) vi[it] = clip & 0xFFF; return;              // FCGET
        case 0x20: jump(tpc + imm11); return;                          // B (tpc already = pc+1)
        case 0x21: if (it) vi[it] = (u16)((tpc + 1) * 8 / 8); jump(tpc + imm11); return;
        case 0x24: jump(vi[is]); return;                               // JR (address in 8-byte units)
        case 0x25: { u32 t = vi[is]; if (it) vi[it] = (u16)(tpc + 1); jump(t); return; }
        case 0x28: if (vi[is] == vi[it]) jump(tpc + imm11); return;
        case 0x29: if (vi[is] != vi[it]) jump(tpc + imm11); return;
        case 0x2C: if ((s16)vi[is] < 0) jump(tpc + imm11); return;
        case 0x2D: if ((s16)vi[is] > 0) jump(tpc + imm11); return;
        case 0x2E: if ((s16)vi[is] <= 0) jump(tpc + imm11); return;
        case 0x2F: if ((s16)vi[is] >= 0) jump(tpc + imm11); return;
        case 0x40: break;
        default: LOGW("vu", "VU%d bad lower %08x", index, op); return;
    }
    if (exec_lower_special(op, false)) return;
    u32 sp = (op & 3) | ((op >> 4) & 0x7C);
    int fsf = (op >> 21) & 3;
    float x = vin(vf[fs].w[0]), y = vin(vf[fs].w[1]), z = vin(vf[fs].w[2]), w = vin(vf[fs].w[3]);
    float f = vin(vf[fs].w[fsf]);
    switch (sp) {
        case 0x64: if (ft) for (int i = 0; i < 4; i++) if (dest & (8 >> i)) vf[ft].w[i] = bits(P); return;  // MFP
        case 0x68: if (it) vi[it] = top; return;
        case 0x69: if (it) vi[it] = itop; return;
        case 0x6C: if (on_xgkick) on_xgkick(vi[is]); return;
        case 0x70: P = x * x + y * y + z * z; return;
        case 0x71: { float s = x * x + y * y + z * z; P = s ? 1.0f / s : FLT_MAX; return; }
        case 0x72: P = std::sqrt(x * x + y * y + z * z); return;
        case 0x73: { float s = std::sqrt(x * x + y * y + z * z); P = s ? 1.0f / s : FLT_MAX; return; }
        case 0x74: P = std::atan2(y, x); return;
        case 0x75: P = std::atan2(z, x); return;
        case 0x76: P = x + y + z + w; return;
        case 0x78: P = std::sqrt(std::fabs(f)); return;
        case 0x79: { float s = std::sqrt(std::fabs(f)); P = s ? 1.0f / s : FLT_MAX; return; }
        case 0x7A: P = f ? 1.0f / f : FLT_MAX; return;
        case 0x7B: return;  // WAITP
        case 0x7C: P = std::sin(f); return;
        case 0x7D: P = std::atan(f); return;
        case 0x7E: P = std::exp(-f); return;
        default: LOGW("vu", "VU%d bad lower special %08x", index, op); return;
    }
}

void VU::start(u32 addr) {
    tpc = addr & ((code_size_ / 8) - 1);
    running_ = true;
    ebit_delay_ = 0;
    branch_pending_ = false;
    delay_ = 0;
}

int VU::run(int cycles) {
    int saved_round = std::fegetround();
    std::fesetround(FE_TOWARDZERO);  // the VUs truncate
    int n = run_impl(cycles);
    std::fesetround(saved_round);
    return n;
}

int VU::run_impl(int cycles) { return jit_ ? jit_run(cycles) : interp_run(cycles); }

int VU::jit_run(int cycles) { return jit_->run(cycles); }

VU::~VU() { delete jit_; }

bool VU::enable_jit(bool on) {
    if (!on) { delete jit_; jit_ = nullptr; return true; }
    if (jit_) return true;
    jit_ = new VuJit(*this);
    if (!jit_->ok()) { delete jit_; jit_ = nullptr; return false; }
    return true;
}

void VU::code_written(u32 byte_addr, u32 bytes) {
    if (jit_) jit_->mark_dirty(byte_addr & (code_size_ - 1), bytes);
}

int VU::interp_run(int cycles) {
    int n = 0;
    while (running_ && n < cycles) {
        u32 lower, upper;
        std::memcpy(&lower, code_.get() + tpc * 8, 4);
        std::memcpy(&upper, code_.get() + tpc * 8 + 4, 4);
        tpc = (tpc + 1) & ((code_size_ / 8) - 1);

        if (upper & 0x80000000) {  // I bit: lower word is an immediate for I
            exec_upper(upper);
            I = lower;
        } else {
            exec_pair(upper, lower);
        }
        vf[0] = vf0_value();
        vi[0] = 0;

        if (delay_ > 0 && --delay_ == 0 && branch_pending_) {
            branch_pending_ = false;
            tpc = branch_target_;
        }
        if (ebit_delay_ > 0) {
            if (--ebit_delay_ == 0) { running_ = false; break; }
        } else if (upper & 0x40000000) {
            ebit_delay_ = 1;  // one more instruction (delay slot) executes
        }
        n++;
    }
    return n;
}

void VU::execute_macro(u32 op) {
    int saved_round = std::fegetround();
    std::fesetround(FE_TOWARDZERO);
    execute_macro_impl(op);
    std::fesetround(saved_round);
}

void VU::execute_macro_impl(u32 op) {
    // COP2 with CO bit: same encoding as an upper instruction, or a lower special.
    u32 funct = op & 63;
    if ((funct >= 0x30 && funct < 0x3C) || (funct >= 0x3C && ((op & 3) | ((op >> 4) & 0x7C)) >= 0x30)) {
        if (!exec_lower_special(op, true)) LOGW("vu", "unhandled COP2 macro %08x", op);
    } else {
        exec_upper(op);
    }
    vf[0] = vf0_value();
    vi[0] = 0;
}

u32 VU::read_ctrl(int reg) {
    if (reg < 16) return vi[reg];
    switch (reg) {
        case 16: return status;
        case 17: return mac;
        case 18: return clip;
        case 20: return R;
        case 21: return I;
        case 22: return bits(Q);
        case 26: return tpc;
        case 27: return cmsar;
        case 29: return (running_ ? 1 : 0) | ((vu1_for_vu0 && vu1_for_vu0->running()) ? 0x100 : 0);
        default: return 0;
    }
}

void VU::write_ctrl(int reg, u32 v) {
    if (reg < 16) { if (reg) vi[reg] = (u16)v; return; }
    switch (reg) {
        case 16: status = (status & 0x3F) | (v & 0xFC0); break;
        case 18: clip = v & 0xFFFFFF; break;
        case 20: R = 0x3F800000 | (v & 0x7FFFFF); break;
        case 21: I = v; break;
        case 22: Q = fl(v); break;
        case 27: cmsar = v & 0xFFFF; break;
        case 28:  // FBRST: reset bits
            if (v & 0x002) reset();
            if (v & 0x200 && vu1_for_vu0) vu1_for_vu0->reset();
            break;
        case 31: if (on_start_vu1) on_start_vu1(v & 0xFFFF); break;
        default: break;
    }
}
