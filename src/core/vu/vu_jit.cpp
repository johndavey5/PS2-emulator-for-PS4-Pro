#include "vu_jit.h"
#include "vu.h"
#include "core/jit/x64_emitter.h"
#include "common/log.h"
#include <xmmintrin.h>

using namespace x64;

static constexpr size_t kCodeCacheSize = 16 * 1024 * 1024;
static constexpr int kMaxPairs = 256;

alignas(16) static const float kItofScale[4][4] = {
    {1.0f, 1.0f, 1.0f, 1.0f}, {1 / 16.0f, 1 / 16.0f, 1 / 16.0f, 1 / 16.0f},
    {1 / 4096.0f, 1 / 4096.0f, 1 / 4096.0f, 1 / 4096.0f}, {1 / 32768.0f, 1 / 32768.0f, 1 / 32768.0f, 1 / 32768.0f}};
alignas(16) static const float kFtoiScale[4][4] = {
    {1.0f, 1.0f, 1.0f, 1.0f}, {16.0f, 16.0f, 16.0f, 16.0f}, {4096.0f, 4096.0f, 4096.0f, 4096.0f},
    {32768.0f, 32768.0f, 32768.0f, 32768.0f}};
alignas(16) static const float kTwo31[4] = {2147483648.0f, 2147483648.0f, 2147483648.0f, 2147483648.0f};
alignas(16) static const u32 kAbsMask[4] = {0x7FFFFFFF, 0x7FFFFFFF, 0x7FFFFFFF, 0x7FFFFFFF};
alignas(16) static const u32 kDenormLimit[4] = {0x00800000, 0x00800000, 0x00800000, 0x00800000};
// movmskps gives x in bit 0; MAC flags want x in bit 3.
static const u8 kRev4[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
alignas(16) static const u32 kMaxBits[4] = {0x7F7FFFFF, 0x7F7FFFFF, 0x7F7FFFFF, 0x7F7FFFFF};

struct VuJitAccess {
    static void pair(VU* v, u32 upper, u32 lower) {
        v->exec_pair(upper, lower);
        v->vf[0] = VU::vf0_value();
        v->vi[0] = 0;
    }
    static void upper(VU* v, u32 op) {
        v->exec_upper(op);
        v->vf[0] = VU::vf0_value();
    }
    static void lower(VU* v, u32 op) {
        v->exec_lower(op);
        v->vf[0] = VU::vf0_value();
        v->vi[0] = 0;
    }
    // Commits an upper result held in jit_tmp. mode 0: VF with flags, 1: ACC with flags,
    // 2: VF raw (no flags). paired: apply flags with pair semantics (after the lower op).
    static void commit(VU* v, u32 dest, u32 reg, u32 mode) {
        if (mode == 2) {
            if (reg)
                for (int i = 0; i < 4; i++) if (dest & (8 >> i)) v->vf[reg].w[i] = v->jit_tmp.w[i];
            return;
        }
        float r[4];
        std::memcpy(r, &v->jit_tmp, 16);
        v->store_result((int)dest, (int)reg, r, mode == 1);
    }
    static int interp(VU* v, int pairs) { return v->interp_run(pairs); }
    static bool in_sequence(VU* v) { return v->in_interp_sequence(); }
    static bool& running(VU* v) { return v->running_; }
};

VuJit::VuJit(VU& vu) : vu_(vu), entries_(vu.code_size() / 8), dirty_(vu.code_size() / 8, 0) {
    if (!mem_.allocate(kCodeCacheSize)) LOGW("vu-jit", "no executable memory; VU stays interpreted");
}

VuJit::~VuJit() { mem_.release(); }

void VuJit::mark_dirty(u32 byte_addr, u32 bytes) {
    u32 n = (u32)entries_.size();
    for (u32 a = byte_addr / 8; a <= (byte_addr + bytes - 1) / 8; a++) dirty_[a % n] = 1;
    any_dirty_ = true;
}

void VuJit::apply_dirty() {
    u32 n = (u32)entries_.size();
    for (u32 i = 0; i < n; i++) {
        Entry& e = entries_[i];
        if (!e.fn) continue;
        for (u32 k = 0; k < e.len; k++)
            if (dirty_[(i + k) % n]) { e = Entry(); break; }
    }
    std::fill(dirty_.begin(), dirty_.end(), 0);
    any_dirty_ = false;
}

int VuJit::run(int cycles) {
    if (any_dirty_) apply_dirty();
    unsigned csr = _mm_getcsr();
    _mm_setcsr(csr | 0x40);  // DAZ: denormal inputs read as zero, like the VU
    int n = 0;
    while (VuJitAccess::running(&vu_) && n < cycles) {
        if (VuJitAccess::in_sequence(&vu_)) { n += VuJitAccess::interp(&vu_, 1); continue; }
        Entry& e = entries_[vu_.tpc % entries_.size()];
        if (!e.fn && !e.interp) {
            if (used_ + 128 * 1024 > mem_.size) {
                for (auto& x : entries_) x = Entry();
                used_ = 0;
            }
            compile(vu_.tpc % entries_.size(), e);
        }
        if (e.fn) n += (int)e.fn(&vu_);
        else n += VuJitAccess::interp(&vu_, e.interp);
    }
    _mm_setcsr(csr);
    return n;
}

namespace {

struct Ctx {
    Emitter& e;
    VU& vu;
    s32 vf_off, vi_off, acc_off, q_off, i_off, tpc_off, tmp_off, running_off, mac_off, status_off;
    s32 vf(int r) const { return vf_off + r * 16; }
    s32 vi(int r) const { return vi_off + r * 2; }
};

u8 blend_imm(int dest) { return (u8)(((dest >> 3) & 1) | ((dest >> 1) & 2) | ((dest << 1) & 4) | ((dest << 3) & 8)); }

bool is_branch_lower(u32 lower) {
    u32 opc = lower >> 25;
    return opc == 0x20 || opc == 0x21 || opc == 0x24 || opc == 0x25 || (opc >= 0x28 && opc <= 0x2F && opc != 0x2A && opc != 0x2B);
}

void call2(Ctx& c, const void* fn, u32 a, u32 b) {
    c.e.mov64_rr(RDI, RBX);
    c.e.mov32_imm(RSI, a);
    c.e.mov32_imm(RDX, b);
    c.e.call(fn);
}
[[maybe_unused]] void call3(Ctx& c, const void* fn, u32 a, u32 b, u32 d) {
    c.e.mov64_rr(RDI, RBX);
    c.e.mov32_imm(RSI, a);
    c.e.mov32_imm(RDX, b);
    c.e.mov32_imm(RCX, d);
    c.e.call(fn);
}

void load_const(Ctx& c, int x, const void* p) {
    c.e.mov64_imm(RAX, (u64)(uintptr_t)p);
    c.e.movups_load(x, RAX, 0);
}

// PS2 floats have no Inf/NaN: exponent-255 values act as +/-max. Clamp xmm 'x' in place
// (sign preserved; denormals are handled by DAZ). Uses xmm6/xmm7.
void clamp_input(Ctx& c, int x) {
    load_const(c, 7, kAbsMask);
    c.e.movaps(6, x);
    c.e.andps(6, 7);
    c.e.xorps(x, 6);  // x = sign bits only
    load_const(c, 7, kMaxBits);
    c.e.pminud(6, 7);
    c.e.orps(x, 6);
}

// Emits an upper op's arithmetic into jit_tmp. Returns commit info, or false if not native.
bool emit_upper_native(Ctx& c, u32 op, u32& dest, u32& reg, u32& mode) {
    Emitter& e = c.e;
    int ft = (op >> 16) & 31, fs = (op >> 11) & 31, fd = (op >> 6) & 31;
    dest = (op >> 21) & 15;
    u32 funct = op & 63;
    auto load_t = [&](int kind) {  // 0-3 bc, 4 Q, 5 I, 6 full
        if (kind < 4) { e.movups_load(1, RBX, c.vf(ft)); e.shufps(1, 1, (u8)(kind * 0x55)); }
        else if (kind == 4) { e.movss_load(1, RBX, c.q_off); e.shufps(1, 1, 0); }
        else if (kind == 5) { e.movss_load(1, RBX, c.i_off); e.shufps(1, 1, 0); }
        else e.movups_load(1, RBX, c.vf(ft));
    };
    // op kind: 0 add 1 sub 2 madd 3 msub 4 max 5 mini 6 mul
    auto arith = [&](int kind, int tsrc, bool to_acc) {
        e.movups_load(0, RBX, c.vf(fs));
        clamp_input(c, 0);
        load_t(tsrc);
        clamp_input(c, 1);
        int res = 0;
        switch (kind) {
            case 0: e.addps(0, 1); break;
            case 1: e.subps(0, 1); break;
            case 2: e.movups_load(2, RBX, c.acc_off); clamp_input(c, 2); e.mulps(0, 1); e.addps(2, 0); res = 2; break;
            case 3: e.movups_load(2, RBX, c.acc_off); clamp_input(c, 2); e.mulps(0, 1); e.subps(2, 0); res = 2; break;
            case 4: e.maxps(0, 1); break;
            case 5: e.minps(0, 1); break;
            case 6: e.mulps(0, 1); break;
        }
        e.movups_store(RBX, c.tmp_off, res);
        reg = to_acc ? 0 : fd;
        mode = (kind == 4 || kind == 5) ? 2 : (to_acc ? 1 : 0);
    };
    if (funct < 0x3C) {
        if (funct < 0x1C) { arith((int)(funct >> 2), (int)(funct & 3), false); return true; }
        switch (funct) {
            case 0x1C: arith(6, 4, false); return true;
            case 0x1D: arith(4, 5, false); return true;
            case 0x1E: arith(6, 5, false); return true;
            case 0x1F: arith(5, 5, false); return true;
            case 0x20: arith(0, 4, false); return true;
            case 0x21: arith(2, 4, false); return true;
            case 0x22: arith(0, 5, false); return true;
            case 0x23: arith(2, 5, false); return true;
            case 0x24: arith(1, 4, false); return true;
            case 0x25: arith(3, 4, false); return true;
            case 0x26: arith(1, 5, false); return true;
            case 0x27: arith(3, 5, false); return true;
            case 0x28: arith(0, 6, false); return true;
            case 0x29: arith(2, 6, false); return true;
            case 0x2A: arith(6, 6, false); return true;
            case 0x2B: arith(4, 6, false); return true;
            case 0x2C: arith(1, 6, false); return true;
            case 0x2D: arith(3, 6, false); return true;
            case 0x2F: arith(5, 6, false); return true;
            default: return false;  // OPMSUB
        }
    }
    u32 sp = (op & 3) | ((op >> 4) & 0x7C);
    if (sp < 0x10) { arith((int)(sp >> 2), (int)(sp & 3), true); return true; }
    if (sp >= 0x18 && sp <= 0x1B) { arith(6, (int)(sp & 3), true); return true; }
    switch (sp) {
        case 0x1C: arith(6, 4, true); return true;
        case 0x1E: arith(6, 5, true); return true;
        case 0x20: arith(0, 4, true); return true;
        case 0x21: arith(2, 4, true); return true;
        case 0x22: arith(0, 5, true); return true;
        case 0x23: arith(2, 5, true); return true;
        case 0x24: arith(1, 4, true); return true;
        case 0x25: arith(3, 4, true); return true;
        case 0x26: arith(1, 5, true); return true;
        case 0x27: arith(3, 5, true); return true;
        case 0x28: arith(0, 6, true); return true;
        case 0x29: arith(2, 6, true); return true;
        case 0x2A: arith(6, 6, true); return true;
        case 0x2C: arith(1, 6, true); return true;
        case 0x2D: arith(3, 6, true); return true;
        case 0x10: case 0x11: case 0x12: case 0x13:  // ITOF
            e.movups_load(0, RBX, c.vf(fs));
            e.cvtdq2ps(0, 0);
            if (sp & 3) { load_const(c, 1, kItofScale[sp & 3]); e.mulps(0, 1); }
            e.movups_store(RBX, c.tmp_off, 0);
            reg = ft; mode = 2;
            return true;
        case 0x14: case 0x15: case 0x16: case 0x17:  // FTOI: saturate positive overflow
            e.movups_load(0, RBX, c.vf(fs));
            clamp_input(c, 0);
            if (sp & 3) { load_const(c, 1, kFtoiScale[sp & 3]); e.mulps(0, 1); }
            e.movaps(2, 0);
            e.cvttps2dq(0, 0);
            load_const(c, 1, kTwo31);
            e.cmpps(2, 1, 5);  // NLT: x >= 2^31
            e.pxor(0, 2);
            e.movups_store(RBX, c.tmp_off, 0);
            reg = ft; mode = 2;
            return true;
        case 0x1D:  // ABS
            e.movups_load(0, RBX, c.vf(fs));
            load_const(c, 1, kAbsMask);
            e.andps(0, 1);
            e.movups_store(RBX, c.tmp_off, 0);
            reg = ft; mode = 2;
            return true;
        case 0x2F: dest = 0; reg = 0; mode = 2; return true;  // NOP
    }
    return false;  // CLIP, OPMULA
}

void store_vf_masked(Ctx& c, int reg, int dest);

// movmskps of xmm 'x' -> MAC nibble (x at bit 3), masked by dest, into 'out'.
void mask_nibble(Ctx& c, Reg out, int x, u32 dest) {
    c.e.movmskps(RAX, x);
    c.e.mov64_imm(RDX, (u64)(uintptr_t)kRev4);
    c.e.load_bi(RAX, RDX, RAX, 1, false);
    c.e.alu32_imm(AND, RAX, dest);
    c.e.mov32_rr(out, RAX);
}

// Native commit of jit_tmp: identical to VU::store_result (clamp overflow, flush denormals,
// MAC + status flags) followed by a dest-masked store.
void emit_commit(Ctx& c, u32 dest, u32 reg, u32 mode) {
    Emitter& e = c.e;
    if (mode == 2) {
        if (dest == 0 || reg == 0) return;
        e.movups_load(0, RBX, c.tmp_off);
        store_vf_masked(c, (int)reg, (int)dest);
        return;
    }
    e.movups_load(0, RBX, c.tmp_off);
    load_const(c, 7, kAbsMask);
    e.movaps(1, 0);
    e.andps(1, 7);                       // xmm1 = |r|
    e.xorps(0, 1);                       // xmm0 = sign bits
    load_const(c, 7, kMaxBits);
    e.movaps(3, 1);
    e.pcmpgtd(3, 7);                     // xmm3 = overflow (exp 255)
    e.pminud(1, 7);                      // clamp to max
    load_const(c, 4, kDenormLimit);
    e.pcmpgtd(4, 1);                     // 0x00800000 > |r|
    e.pxor(7, 7);
    e.movaps(5, 1);
    e.pcmpgtd(5, 7);                     // |r| > 0
    e.pand(4, 5);                        // xmm4 = underflow (denormal)
    e.movaps(5, 4);
    e.pandn(5, 1);                       // |r| with denormals flushed
    e.movaps(1, 5);
    e.movaps(6, 1);
    e.pcmpeqd(6, 7);                     // xmm6 = zero
    e.orps(0, 1);                        // xmm0 = final result
    mask_nibble(c, R8, 6, dest);         // Z
    mask_nibble(c, RSI, 0, dest);        // S
    e.shift32_imm(SHL, RSI, 4); e.alu32_rr(OR, R8, RSI);
    mask_nibble(c, RSI, 4, dest);        // U
    e.shift32_imm(SHL, RSI, 8); e.alu32_rr(OR, R8, RSI);
    mask_nibble(c, RSI, 3, dest);        // O
    e.shift32_imm(SHL, RSI, 12); e.alu32_rr(OR, R8, RSI);
    e.mov32_store(RBX, c.mac_off, R8);
    // status low bits: Z S U O = any of each nibble
    e.mov32_imm(RCX, 0);
    for (int k = 0; k < 4; k++) {
        e.mov32_rr(RAX, R8);
        e.alu32_imm(AND, RAX, 0xFu << (k * 4));
        e.alu32_imm(CMP, RAX, 0);
        e.setcc(NE, RAX);
        e.movzx8(RAX, RAX);
        if (k) e.shift32_imm(SHL, RAX, (u8)k);
        e.alu32_rr(OR, RCX, RAX);
    }
    e.mov32_load(RAX, RBX, c.status_off);
    e.alu32_imm(AND, RAX, ~0xFu);
    e.alu32_rr(OR, RAX, RCX);
    e.shift32_imm(SHL, RCX, 6);
    e.alu32_rr(OR, RAX, RCX);
    e.mov32_store(RBX, c.status_off, RAX);
    if (mode == 1) {
        if (dest == 0xF) e.movups_store(RBX, c.acc_off, 0);
        else if (dest) { e.movups_load(1, RBX, c.acc_off); e.blendps(1, 0, blend_imm((int)dest)); e.movups_store(RBX, c.acc_off, 1); }
    } else {
        store_vf_masked(c, (int)reg, (int)dest);
    }
}

// Masked store of xmm0 into VF[reg]
void store_vf_masked(Ctx& c, int reg, int dest) {
    if (!reg || !dest) return;
    if (dest == 0xF) { c.e.movups_store(RBX, c.vf(reg), 0); return; }
    c.e.movups_load(1, RBX, c.vf(reg));
    c.e.blendps(1, 0, blend_imm(dest));
    c.e.movups_store(RBX, c.vf(reg), 1);
}

// Data address of VI[r] + imm (qword units) -> RAX = byte offset, RDX = data base
void data_addr(Ctx& c, int r, s32 imm) {
    c.e.movzx16_load(RAX, RBX, c.vi(r));
    if (imm) c.e.alu32_imm(ADD, RAX, (u32)imm);
    c.e.alu32_imm(AND, RAX, 0xFFFF);
    c.e.shift32_imm(SHL, RAX, 4);
    c.e.alu32_imm(AND, RAX, c.vu.data_size() - 1);
    c.e.mov64_imm(RDX, (u64)(uintptr_t)c.vu.data());
}

void bump_vi(Ctx& c, int r, int delta) {
    if (!r) return;
    c.e.movzx16_load(RAX, RBX, c.vi(r));
    c.e.alu32_imm(ADD, RAX, (u32)delta);
    c.e.mov16_store(RBX, c.vi(r), RAX);
}

bool emit_lower_native(Ctx& c, u32 op) {
    Emitter& e = c.e;
    u32 opc = op >> 25;
    int dest = (op >> 21) & 15, ft = (op >> 16) & 31, fs = (op >> 11) & 31;
    int it = ft & 15, is = fs & 15, id = (op >> 6) & 15;
    s32 imm11 = (s32)(op << 21) >> 21;
    u32 imm15 = (op & 0x7FF) | ((op >> 10) & 0x7800);
    switch (opc) {
        case 0x00:  // LQ
            data_addr(c, is, imm11);
            e.movups_load_bi(0, RDX, RAX);
            store_vf_masked(c, ft, dest);
            return true;
        case 0x01:  // SQ
            if (!dest) return true;
            data_addr(c, it, imm11);
            e.movups_load(0, RBX, c.vf(fs));
            if (dest != 0xF) { e.movups_load_bi(1, RDX, RAX); e.blendps(1, 0, blend_imm(dest)); e.movups_store_bi(RDX, RAX, 1); }
            else e.movups_store_bi(RDX, RAX, 0);
            return true;
        case 0x08: case 0x09:  // IADDIU / ISUBIU
            if (!it) return true;
            e.movzx16_load(RAX, RBX, c.vi(is));
            e.alu32_imm(opc == 0x08 ? ADD : SUB, RAX, imm15);
            e.mov16_store(RBX, c.vi(it), RAX);
            return true;
        case 0x40: break;
        default: return false;
    }
    u32 funct = op & 63;
    if (funct < 0x3C) {
        switch (funct) {
            case 0x30: case 0x31: case 0x34: case 0x35:
                if (!id) return true;
                e.movzx16_load(RAX, RBX, c.vi(is));
                e.movzx16_load(RCX, RBX, c.vi(it));
                e.alu32_rr(funct == 0x30 ? ADD : funct == 0x31 ? SUB : funct == 0x34 ? AND : OR, RAX, RCX);
                e.mov16_store(RBX, c.vi(id), RAX);
                return true;
            case 0x32: {
                if (!it) return true;
                s32 imm5 = (s32)((op >> 6) & 31) << 27 >> 27;
                e.movzx16_load(RAX, RBX, c.vi(is));
                if (imm5) e.alu32_imm(ADD, RAX, (u32)imm5);
                e.mov16_store(RBX, c.vi(it), RAX);
                return true;
            }
        }
        return false;
    }
    u32 sp = (op & 3) | ((op >> 4) & 0x7C);
    switch (sp) {
        case 0x30:  // MOVE
            e.movups_load(0, RBX, c.vf(fs));
            store_vf_masked(c, ft, dest);
            return true;
        case 0x31:  // MR32: rotate (x,y,z,w) <- (y,z,w,x)
            e.movups_load(0, RBX, c.vf(fs));
            e.pshufd(0, 0, 0x39);
            store_vf_masked(c, ft, dest);
            return true;
        case 0x34:  // LQI
            data_addr(c, is, 0);
            e.movups_load_bi(0, RDX, RAX);
            store_vf_masked(c, ft, dest);
            bump_vi(c, is, 1);
            return true;
        case 0x35:  // SQI
            data_addr(c, it, 0);
            if (dest) {
                e.movups_load(0, RBX, c.vf(fs));
                if (dest != 0xF) { e.movups_load_bi(1, RDX, RAX); e.blendps(1, 0, blend_imm(dest)); e.movups_store_bi(RDX, RAX, 1); }
                else e.movups_store_bi(RDX, RAX, 0);
            }
            bump_vi(c, it, 1);
            return true;
        case 0x3B: return true;  // WAITQ
        case 0x7B: return true;  // WAITP
    }
    return false;
}

void emit_exit(Ctx& c, u32 count, u32 tpc, bool stop) {
    Emitter& e = c.e;
    e.mov32_store_imm(RBX, c.tpc_off, tpc);
    if (stop) e.mov8_store_imm(RBX, c.running_off, 0);
    e.mov32_imm(RAX, count);
    e.pop(R13); e.pop(R12); e.pop(RBX);
    e.ret();
}

void emit_exit_dynamic(Ctx& c, u32 count) {  // target in R13
    Emitter& e = c.e;
    e.mov32_store(RBX, c.tpc_off, R13);
    e.mov32_imm(RAX, count);
    e.pop(R13); e.pop(R12); e.pop(RBX);
    e.ret();
}

// Emits one non-branch pair (or the upper half of a branch pair when branch=true).
void emit_pair(Ctx& c, u32 upper, u32 lower, bool branch_pair) {
    if (upper & 0x80000000) {  // I bit
        u32 dest, reg, mode;
        if (emit_upper_native(c, upper, dest, reg, mode)) emit_commit(c, dest, reg, mode);
        else call2(c, (const void*)&VuJitAccess::upper, upper, 0);
        c.e.mov32_store_imm(RBX, c.i_off, lower);
        return;
    }
    if (branch_pair) {  // branch lowers don't touch VF/flags: upper can commit right away
        u32 dest, reg, mode;
        if (emit_upper_native(c, upper, dest, reg, mode)) emit_commit(c, dest, reg, mode);
        else call2(c, (const void*)&VuJitAccess::upper, upper, 0);
        return;
    }
    u32 dest, reg, mode;
    size_t mark = c.e.size();
    (void)mark;
    // Upper arithmetic first (reads pre-pair state), then lower, then commit the upper result.
    bool native_upper = emit_upper_native(c, upper, dest, reg, mode);
    if (!native_upper) {
        call2(c, (const void*)&VuJitAccess::pair, upper, lower);
        return;
    }
    if (!emit_lower_native(c, lower)) call2(c, (const void*)&VuJitAccess::lower, lower, 0);
    emit_commit(c, dest, reg, mode);
}

}  // namespace

void VuJit::compile(u32 pc, Entry& out) {
    const u32 npairs = (u32)entries_.size(), mask = npairs - 1;
    auto lower_at = [&](u32 i) { u32 v; std::memcpy(&v, vu_.code() + (i & mask) * 8, 4); return v; };
    auto upper_at = [&](u32 i) { u32 v; std::memcpy(&v, vu_.code() + (i & mask) * 8 + 4, 4); return v; };
    auto ebit = [&](u32 i) { return (upper_at(i) & 0x40000000) != 0; };
    auto branch = [&](u32 i) { return !(upper_at(i) & 0x80000000) && is_branch_lower(lower_at(i)); };

    Emitter e(mem_.rw + used_, mem_.size - used_);
    Ctx c{e, vu_, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    c.mac_off = (s32)((u8*)&vu_.mac - (u8*)&vu_);
    c.status_off = (s32)((u8*)&vu_.status - (u8*)&vu_);
    c.vf_off = (s32)((u8*)&vu_.vf[0] - (u8*)&vu_);
    c.vi_off = (s32)((u8*)&vu_.vi[0] - (u8*)&vu_);
    c.acc_off = (s32)((u8*)&vu_.acc - (u8*)&vu_);
    c.q_off = (s32)((u8*)&vu_.Q - (u8*)&vu_);
    c.i_off = (s32)((u8*)&vu_.I - (u8*)&vu_);
    c.tpc_off = (s32)((u8*)&vu_.tpc - (u8*)&vu_);
    c.tmp_off = (s32)((u8*)&vu_.jit_tmp - (u8*)&vu_);
    c.running_off = (s32)((u8*)&VuJitAccess::running(&vu_) - (u8*)&vu_);

    e.push(RBX); e.push(R12); e.push(R13);
    e.mov64_rr(RBX, RDI);

    u32 i = pc, n = 0;
    for (;;) {
        bool hazard = (branch(i) && (ebit(i) || branch(i + 1) || ebit(i + 1))) || (ebit(i) && branch(i + 1));
        if (hazard) {  // unusual combinations: leave them to the interpreter
            if (n == 0) { out.interp = 2; return; }
            emit_exit(c, n, i & mask, false);
            break;
        }
        u32 up = upper_at(i), lo = lower_at(i);
        if (branch(i)) {
            u32 opc = lo >> 25;
            int it = (lo >> 16) & 15, is = (lo >> 11) & 15;
            s32 imm11 = (s32)(lo << 21) >> 21;
            u32 target = (i + 1 + (u32)imm11) & mask;
            emit_pair(c, up, lo, true);
            bool dynamic = opc == 0x24 || opc == 0x25, always = opc <= 0x25;
            if (dynamic) {
                e.movzx16_load(R13, RBX, c.vi(is));
                e.alu32_imm(AND, R13, mask);
            }
            if (opc == 0x21 || opc == 0x25) {  // BAL / JALR link
                if (it) { e.mov32_imm(RAX, (i + 2) & 0xFFFF); e.mov16_store(RBX, c.vi(it), RAX); }
            }
            if (!always) {
                e.movzx16_load(RAX, RBX, c.vi(is));
                e.shift32_imm(SHL, RAX, 16); e.shift32_imm(SAR, RAX, 16);  // sign-extend
                Cond cc;
                if (opc == 0x28 || opc == 0x29) {
                    e.movzx16_load(RCX, RBX, c.vi(it));
                    e.shift32_imm(SHL, RCX, 16); e.shift32_imm(SAR, RCX, 16);
                    e.alu32_rr(CMP, RAX, RCX);
                    cc = opc == 0x28 ? E : NE;
                } else {
                    e.alu32_imm(CMP, RAX, 0);
                    cc = opc == 0x2C ? L : opc == 0x2D ? G : opc == 0x2E ? LE : GE;
                }
                e.setcc(cc, RAX);
                e.movzx8(R12, RAX);
            }
            // Delay slot pair
            emit_pair(c, upper_at(i + 1), lower_at(i + 1), false);
            if (dynamic) emit_exit_dynamic(c, n + 2);
            else if (always) emit_exit(c, n + 2, target, false);
            else {
                e.test32(R12, R12);
                size_t nt = e.jcc(E);
                emit_exit(c, n + 2, target, false);
                e.patch(nt);
                emit_exit(c, n + 2, (i + 2) & mask, false);
            }
            n += 2;
            break;
        }
        emit_pair(c, up, lo, false);
        n++;
        if (ebit(i)) {  // one more pair, then stop
            emit_pair(c, upper_at(i + 1), lower_at(i + 1), false);
            emit_exit(c, n + 1, (i + 2) & mask, true);
            n++;
            break;
        }
        i++;
        if ((int)n >= kMaxPairs) { emit_exit(c, n, i & mask, false); break; }
        if (e.overflow()) break;
    }
    if (e.overflow()) { out = Entry(); out.interp = 1; return; }
    out.fn = (BlockFn)(void*)(mem_.rx + used_);
    out.len = (u16)n;
    used_ += (e.size() + 15) & ~(size_t)15;
}
