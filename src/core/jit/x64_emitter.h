#pragma once
// Minimal x86-64 machine code emitter for the recompilers.
#include "common/types.h"

namespace x64 {

enum Reg : u8 { RAX = 0, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15 };
enum Alu : u8 { ADD = 0, OR = 1, AND = 4, SUB = 5, XOR = 6, CMP = 7 };
enum Shift : u8 { SHL = 4, SHR = 5, SAR = 7 };
enum Cond : u8 { O = 0, NO, B, AE, E, NE, BE, A, S, NS, P, NP, L, GE, LE, G };

class Emitter {
public:
    Emitter(u8* buf, size_t cap) : buf_(buf), cap_(cap) {}
    size_t size() const { return pos_; }
    bool overflow() const { return pos_ + 64 > cap_; }
    u8* cur() const { return buf_ + pos_; }

    void b(u8 v) { if (pos_ < cap_) buf_[pos_] = v; pos_++; }
    void d(u32 v) { for (int i = 0; i < 4; i++) b((u8)(v >> (i * 8))); }
    void q(u64 v) { for (int i = 0; i < 8; i++) b((u8)(v >> (i * 8))); }

    void rex(bool w, int reg, int index, int base, bool force = false) {
        u8 r = 0x40 | (w ? 8 : 0) | ((reg & 8) ? 4 : 0) | ((index & 8) ? 2 : 0) | ((base & 8) ? 1 : 0);
        if (r != 0x40 || force) b(r);
    }
    // [base + disp32] memory operand
    void mem(int reg, int base, s32 disp) {
        b((u8)(0x80 | ((reg & 7) << 3) | (base & 7)));
        if ((base & 7) == RSP) b(0x24);
        d((u32)disp);
    }
    // [base + index] memory operand (no displacement; base must not be RBP/R13)
    void mem_bi(int reg, int base, int index) {
        b((u8)(0x04 | ((reg & 7) << 3)));
        b((u8)(((index & 7) << 3) | (base & 7)));
    }

    // Register/memory moves
    void mov64_load(Reg dst, Reg base, s32 disp) { rex(true, dst, 0, base); b(0x8B); mem(dst, base, disp); }
    void mov32_load(Reg dst, Reg base, s32 disp) { rex(false, dst, 0, base); b(0x8B); mem(dst, base, disp); }
    void mov64_store(Reg base, s32 disp, Reg src) { rex(true, src, 0, base); b(0x89); mem(src, base, disp); }
    void mov32_store(Reg base, s32 disp, Reg src) { rex(false, src, 0, base); b(0x89); mem(src, base, disp); }
    void mov32_store_imm(Reg base, s32 disp, u32 imm) { rex(false, 0, 0, base); b(0xC7); mem(0, base, disp); d(imm); }
    void mov8_store_imm(Reg base, s32 disp, u8 imm) { rex(false, 0, 0, base); b(0xC6); mem(0, base, disp); b(imm); }
    void mov64_imm(Reg dst, u64 imm) {
        if (imm <= 0xFFFFFFFFull) { mov32_imm(dst, (u32)imm); return; }
        rex(true, 0, 0, dst); b((u8)(0xB8 | (dst & 7))); q(imm);
    }
    void mov32_imm(Reg dst, u32 imm) { rex(false, 0, 0, dst); b((u8)(0xB8 | (dst & 7))); d(imm); }
    void mov64_rr(Reg dst, Reg src) { rex(true, src, 0, dst); b(0x89); b((u8)(0xC0 | ((src & 7) << 3) | (dst & 7))); }
    void mov32_rr(Reg dst, Reg src) { rex(false, src, 0, dst); b(0x89); b((u8)(0xC0 | ((src & 7) << 3) | (dst & 7))); }
    void movsxd(Reg dst, Reg src) { rex(true, dst, 0, src); b(0x63); b((u8)(0xC0 | ((dst & 7) << 3) | (src & 7))); }

    // Loads from [base + index] with zero/sign extension into a 64-bit register
    void load_bi(Reg dst, Reg base, Reg index, int bytes, bool sign) {
        switch (bytes) {
            case 1: rex(false, dst, index, base); b(0x0F); b(sign ? 0xBE : 0xB6); break;
            case 2: rex(false, dst, index, base); b(0x0F); b(sign ? 0xBF : 0xB7); break;
            case 4:
                if (sign) { rex(true, dst, index, base); b(0x63); }
                else { rex(false, dst, index, base); b(0x8B); }
                break;
            default: rex(true, dst, index, base); b(0x8B); break;
        }
        mem_bi(dst, base, index);
        if (sign && bytes < 4) movsxd(dst, dst);
    }
    void store_bi(Reg base, Reg index, Reg src, int bytes) {
        switch (bytes) {
            case 1: rex(false, src, index, base, src >= RSP); b(0x88); break;
            case 2: b(0x66); rex(false, src, index, base); b(0x89); break;
            case 4: rex(false, src, index, base); b(0x89); break;
            default: rex(true, src, index, base); b(0x89); break;
        }
        mem_bi(src, base, index);
    }

    // ALU
    void alu64_rr(Alu op, Reg dst, Reg src) { rex(true, src, 0, dst); b((u8)(op * 8 + 1)); b((u8)(0xC0 | ((src & 7) << 3) | (dst & 7))); }
    void alu32_rr(Alu op, Reg dst, Reg src) { rex(false, src, 0, dst); b((u8)(op * 8 + 1)); b((u8)(0xC0 | ((src & 7) << 3) | (dst & 7))); }
    void alu64_imm(Alu op, Reg dst, s32 imm) { rex(true, 0, 0, dst); b(0x81); b((u8)(0xC0 | (op << 3) | (dst & 7))); d((u32)imm); }
    void alu32_imm(Alu op, Reg dst, u32 imm) { rex(false, 0, 0, dst); b(0x81); b((u8)(0xC0 | (op << 3) | (dst & 7))); d(imm); }
    void alu64_mem(Alu op, Reg dst, Reg base, s32 disp) { rex(true, dst, 0, base); b((u8)(op * 8 + 3)); mem(dst, base, disp); }
    void cmp64_mem_imm8(Reg base, s32 disp, s8 imm) { rex(true, 0, 0, base); b(0x83); mem(7, base, disp); b((u8)imm); }
    void shift64_imm(Shift op, Reg r, u8 n) { rex(true, 0, 0, r); b(0xC1); b((u8)(0xC0 | (op << 3) | (r & 7))); b(n); }
    void shift32_imm(Shift op, Reg r, u8 n) { rex(false, 0, 0, r); b(0xC1); b((u8)(0xC0 | (op << 3) | (r & 7))); b(n); }
    void shift64_cl(Shift op, Reg r) { rex(true, 0, 0, r); b(0xD3); b((u8)(0xC0 | (op << 3) | (r & 7))); }
    void shift32_cl(Shift op, Reg r) { rex(false, 0, 0, r); b(0xD3); b((u8)(0xC0 | (op << 3) | (r & 7))); }
    void test32_mem_imm(Reg base, s32 disp, u32 imm) { rex(false, 0, 0, base); b(0xF7); mem(0, base, disp); d(imm); }
    void movzx8_load(Reg dst, Reg base, s32 disp) { rex(false, dst, 0, base); b(0x0F); b(0xB6); mem(dst, base, disp); }
    void not64(Reg r) { rex(true, 0, 0, r); b(0xF7); b((u8)(0xD0 | (r & 7))); }
    void test64(Reg a, Reg c) { rex(true, c, 0, a); b(0x85); b((u8)(0xC0 | ((c & 7) << 3) | (a & 7))); }
    void test32(Reg a, Reg c) { rex(false, c, 0, a); b(0x85); b((u8)(0xC0 | ((c & 7) << 3) | (a & 7))); }
    void setcc(Cond c, Reg r) { rex(false, 0, 0, r, r >= RSP); b(0x0F); b((u8)(0x90 | c)); b((u8)(0xC0 | (r & 7))); }
    void movzx8(Reg dst, Reg src) { rex(false, dst, 0, src, src >= RSP); b(0x0F); b(0xB6); b((u8)(0xC0 | ((dst & 7) << 3) | (src & 7))); }
    void cmov64(Cond c, Reg dst, Reg src) { rex(true, dst, 0, src); b(0x0F); b((u8)(0x40 | c)); b((u8)(0xC0 | ((dst & 7) << 3) | (src & 7))); }

    // 16-bit memory ops
    void movzx16_load(Reg dst, Reg base, s32 disp) { rex(false, dst, 0, base); b(0x0F); b(0xB7); mem(dst, base, disp); }
    void mov16_store(Reg base, s32 disp, Reg src) { b(0x66); rex(false, src, 0, base); b(0x89); mem(src, base, disp); }
    void load_bi16(Reg dst, Reg base, Reg index) { rex(false, dst, index, base); b(0x0F); b(0xB7); mem_bi(dst, base, index); }

    // SSE (xmm0-xmm7 only)
    void sse_rm(u8 prefix, u8 op, int x, Reg base, s32 disp) { if (prefix) b(prefix); rex(false, 0, 0, base); b(0x0F); b(op); mem(x, base, disp); }
    void sse_rr(u8 prefix, u8 op, int dst, int src) { if (prefix) b(prefix); b(0x0F); b(op); b((u8)(0xC0 | (dst << 3) | src)); }
    void movups_load(int x, Reg base, s32 disp) { sse_rm(0, 0x10, x, base, disp); }
    void movups_store(Reg base, s32 disp, int x) { sse_rm(0, 0x11, x, base, disp); }
    void movups_load_bi(int x, Reg base, Reg index) { rex(false, 0, index, base); b(0x0F); b(0x10); mem_bi(x, base, index); }
    void movups_store_bi(Reg base, Reg index, int x) { rex(false, 0, index, base); b(0x0F); b(0x11); mem_bi(x, base, index); }
    void movss_load(int x, Reg base, s32 disp) { sse_rm(0xF3, 0x10, x, base, disp); }
    void movaps(int dst, int src) { sse_rr(0, 0x28, dst, src); }
    void addps(int d, int s) { sse_rr(0, 0x58, d, s); }
    void mulps(int d, int s) { sse_rr(0, 0x59, d, s); }
    void subps(int d, int s) { sse_rr(0, 0x5C, d, s); }
    void minps(int d, int s) { sse_rr(0, 0x5D, d, s); }
    void maxps(int d, int s) { sse_rr(0, 0x5F, d, s); }
    void andps(int d, int s) { sse_rr(0, 0x54, d, s); }
    void xorps(int d, int s) { sse_rr(0, 0x57, d, s); }
    void orps(int d, int s) { sse_rr(0, 0x56, d, s); }
    void pcmpgtd(int d, int s) { sse_rr(0x66, 0x66, d, s); }
    void pcmpeqd(int d, int s) { sse_rr(0x66, 0x76, d, s); }
    void pand(int d, int s) { sse_rr(0x66, 0xDB, d, s); }
    void pandn(int d, int s) { sse_rr(0x66, 0xDF, d, s); }
    void movmskps(Reg dst, int x) { rex(false, dst, 0, 0); b(0x0F); b(0x50); b((u8)(0xC0 | ((dst & 7) << 3) | x)); }
    void pminud(int d, int s) { b(0x66); b(0x0F); b(0x38); b(0x3B); b((u8)(0xC0 | (d << 3) | s)); }
    void cvtdq2ps(int d, int s) { sse_rr(0, 0x5B, d, s); }
    void cvttps2dq(int d, int s) { sse_rr(0xF3, 0x5B, d, s); }
    void pxor(int d, int s) { sse_rr(0x66, 0xEF, d, s); }
    void cmpps(int d, int s, u8 pred) { sse_rr(0, 0xC2, d, s); b(pred); }
    void shufps(int d, int s, u8 imm) { sse_rr(0, 0xC6, d, s); b(imm); }
    void pshufd(int d, int s, u8 imm) { sse_rr(0x66, 0x70, d, s); b(imm); }
    void blendps(int d, int s, u8 imm) { b(0x66); b(0x0F); b(0x3A); b(0x0C); b((u8)(0xC0 | (d << 3) | s)); b(imm); }
    void ldmxcsr(Reg base, s32 disp) { rex(false, 0, 0, base); b(0x0F); b(0xAE); mem(2, base, disp); }
    void stmxcsr(Reg base, s32 disp) { rex(false, 0, 0, base); b(0x0F); b(0xAE); mem(3, base, disp); }

    // Control flow. Jumps return the offset of their rel32 field for patching.
    size_t jcc(Cond c) { b(0x0F); b((u8)(0x80 | c)); size_t at = pos_; d(0); return at; }
    size_t jmp() { b(0xE9); size_t at = pos_; d(0); return at; }
    void patch(size_t at) { patch_to(at, pos_); }
    void patch_to(size_t at, size_t target) {
        s32 rel = (s32)((s64)target - (s64)(at + 4));
        for (int i = 0; i < 4; i++) if (at + i < cap_) buf_[at + i] = (u8)(rel >> (i * 8));
    }
    void call(const void* fn) { mov64_imm(RAX, (u64)(uintptr_t)fn); b(0xFF); b(0xD0); }
    void push(Reg r) { if (r & 8) b(0x41); b((u8)(0x50 | (r & 7))); }
    void pop(Reg r) { if (r & 8) b(0x41); b((u8)(0x58 | (r & 7))); }
    void ret() { b(0xC3); }

private:
    u8* buf_;
    size_t cap_;
    size_t pos_ = 0;
};

}  // namespace x64
