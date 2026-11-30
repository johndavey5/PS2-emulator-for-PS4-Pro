#include "ee_cpu.h"
#include "core/vu/vu.h"
#include "ee_jit.h"
#include "common/log.h"
#include <cfloat>
#include <cmath>

#define RS ((op >> 21) & 31)
#define RT ((op >> 16) & 31)
#define RD ((op >> 11) & 31)
#define SA ((op >> 6) & 31)
#define IMM ((s32)(s16)(op & 0xFFFF))
#define UIMM (op & 0xFFFF)

static FORCE_INLINE u64 sext32(u32 v) { return (u64)(s64)(s32)v; }

EECpu::EECpu(EEBus& bus) : bus_(bus) { reset(); }

EECpu::~EECpu() { delete jit_; }

bool EECpu::enable_jit(bool on) {
    if (!on) { delete jit_; jit_ = nullptr; return true; }
    if (jit_) return true;
    jit_ = new EEJit(*this, bus_);
    if (!jit_->ok()) { delete jit_; jit_ = nullptr; return false; }
    return true;
}

void EECpu::reset() {
    for (auto& r : gpr) r = u128();
    hi = lo = u128();
    sa = 0;
    std::memset(cop0, 0, sizeof(cop0));
    std::memset(fpr, 0, sizeof(fpr));
    acc.u = 0;
    fcr31 = 0;
    cop0[C0_PRID] = 0x00002E20;             // R5900 rev 2.0
    cop0[C0_STATUS] = 0x00400004;           // BEV=1, ERL=1
    cop0[C0_CONFIG] = 0x00000440;
    set_pc(0xBFC00000);
    cycles = 0;
}

void EECpu::raise_exception(u32 code) {
    u32& status = cop0[C0_STATUS];
    u32& cause = cop0[C0_CAUSE];
    cause = (cause & ~0x7Cu) | (code << 2);
    if (!(status & 2)) {  // not already in EXL: record EPC
        cop0[C0_EPC] = in_delay_ ? cur_pc_ - 4 : cur_pc_;
        if (in_delay_) cause |= 0x80000000u;
        else cause &= ~0x80000000u;
    }
    status |= 2;  // EXL
    u32 base = (status & (1 << 22)) ? 0xBFC00200 : 0x80000000;
    u32 vec = (code == EXC_INT) ? 0x200 : 0x180;
    set_pc(base + vec);
}

void EECpu::check_interrupts() {
    u32& cause = cop0[C0_CAUSE];
    cause = (cause & ~0x0C00u) | (int0_ ? 0x400 : 0) | (int1_ ? 0x800 : 0);
    u32 status = cop0[C0_STATUS];
    if ((status & 0x10007) != 0x10001) return;  // need IE & EIE, and neither EXL nor ERL
    if (cause & status & 0x8C00) {
        in_delay_ = false;
        cur_pc_ = pc;
        // If we are between a branch and its delay slot, re-run the branch afterwards.
        if (branch_pending_) {
            in_delay_ = true;
            cur_pc_ = pc;  // pc already points at the delay slot
        }
        raise_exception(EXC_INT);
    }
}

int EECpu::run(int budget) {
    int executed = 0;
    check_interrupts();
    if (jit_) {
        executed = jit_->run(budget);
    } else {
        while (executed < budget) {
            step();
            executed++;
        }
    }
    // COUNT ticks at the CPU clock; COMPARE match raises IP7.
    u32 before = cop0[C0_COUNT];
    cop0[C0_COUNT] += executed;
    u32 cmp = cop0[C0_COMPARE];
    if ((u32)(cmp - before - 1) < (u32)executed) cop0[C0_CAUSE] |= 0x8000;
    cycles += executed;
    return executed;
}

void EECpu::step() {
    if (UNLIKELY(pc == hook_pc) && on_pc_hook) on_pc_hook(*this);
    cur_pc_ = pc;
    in_delay_ = branch_pending_;
    branch_pending_ = false;
    u32 op = bus_.read<u32>(pc);
    pc = next_pc;
    next_pc += 4;
    execute(op);
}

void EECpu::unknown(u32 op) {
    static int reported = 0;
    if (reported < 32) { reported++; LOGW("ee", "unimplemented opcode %08x at %08x", op, cur_pc_); }
    raise_exception(EXC_RI);
}

void EECpu::execute(u32 op) {
    switch (op >> 26) {
        case 0x00: op_special(op); break;
        case 0x01: op_regimm(op); break;
        case 0x02: branch(true, (pc & 0xF0000000) | ((op & 0x3FFFFFF) << 2)); break;
        case 0x03:
            gpr[31].d[0] = cur_pc_ + 8;
            branch(true, (pc & 0xF0000000) | ((op & 0x3FFFFFF) << 2));
            break;
        case 0x04: branch(gpr[RS].d[0] == gpr[RT].d[0], pc + (IMM << 2)); break;
        case 0x05: branch(gpr[RS].d[0] != gpr[RT].d[0], pc + (IMM << 2)); break;
        case 0x06: branch(gpr[RS].sd[0] <= 0, pc + (IMM << 2)); break;
        case 0x07: branch(gpr[RS].sd[0] > 0, pc + (IMM << 2)); break;
        case 0x08: {  // ADDI
            s32 a = (s32)gpr[RS].w[0], r;
            if (__builtin_add_overflow(a, IMM, &r)) { raise_exception(EXC_OVF); break; }
            set_gpr32s(RT, (u32)r);
            break;
        }
        case 0x09: set_gpr32s(RT, gpr[RS].w[0] + IMM); break;
        case 0x0A: set_gpr64(RT, gpr[RS].sd[0] < (s64)IMM); break;
        case 0x0B: set_gpr64(RT, gpr[RS].d[0] < (u64)(s64)IMM); break;
        case 0x0C: set_gpr64(RT, gpr[RS].d[0] & UIMM); break;
        case 0x0D: set_gpr64(RT, gpr[RS].d[0] | UIMM); break;
        case 0x0E: set_gpr64(RT, gpr[RS].d[0] ^ UIMM); break;
        case 0x0F: set_gpr32s(RT, UIMM << 16); break;
        case 0x10: op_cop0(op); break;
        case 0x11: op_cop1(op); break;
        case 0x12: op_cop2(op); break;
        case 0x14: branch_likely(gpr[RS].d[0] == gpr[RT].d[0], pc + (IMM << 2)); break;
        case 0x15: branch_likely(gpr[RS].d[0] != gpr[RT].d[0], pc + (IMM << 2)); break;
        case 0x16: branch_likely(gpr[RS].sd[0] <= 0, pc + (IMM << 2)); break;
        case 0x17: branch_likely(gpr[RS].sd[0] > 0, pc + (IMM << 2)); break;
        case 0x18: {  // DADDI
            s64 r;
            if (__builtin_add_overflow(gpr[RS].sd[0], (s64)IMM, &r)) { raise_exception(EXC_OVF); break; }
            set_gpr64(RT, (u64)r);
            break;
        }
        case 0x19: set_gpr64(RT, gpr[RS].d[0] + (s64)IMM); break;
        case 0x1A: {  // LDL
            u32 addr = gpr[RS].w[0] + IMM;
            u32 shift = (addr & 7) * 8;
            u64 d = bus_.read<u64>(addr & ~7u);
            if (RT) gpr[RT].d[0] = (gpr[RT].d[0] & (0x00FFFFFFFFFFFFFFull >> shift)) | (d << (56 - shift));
            break;
        }
        case 0x1B: {  // LDR
            u32 addr = gpr[RS].w[0] + IMM;
            u32 shift = (addr & 7) * 8;
            u64 d = bus_.read<u64>(addr & ~7u);
            u64 keep = shift ? (0xFFFFFFFFFFFFFF00ull << (56 - shift)) : 0;
            if (RT) gpr[RT].d[0] = (gpr[RT].d[0] & keep) | (d >> shift);
            break;
        }
        case 0x1C: op_mmi(op); break;
        case 0x1E: {  // LQ
            u128 v = bus_.read128(gpr[RS].w[0] + IMM);
            if (RT) gpr[RT] = v;
            break;
        }
        case 0x1F: bus_.write128(gpr[RS].w[0] + IMM, gpr[RT]); break;
        case 0x20: { s8 v = (s8)bus_.read<u8>(gpr[RS].w[0] + IMM); set_gpr64(RT, (u64)(s64)v); break; }
        case 0x21: {
            u32 a = gpr[RS].w[0] + IMM;
            if (UNLIKELY(a & 1)) { cop0[C0_BADVADDR] = a; raise_exception(EXC_ADEL); break; }
            s16 v = (s16)bus_.read<u16>(a);
            set_gpr64(RT, (u64)(s64)v);
            break;
        }
        case 0x22: {  // LWL
            u32 addr = gpr[RS].w[0] + IMM;
            u32 shift = (addr & 3) * 8;
            u32 w = bus_.read<u32>(addr & ~3u);
            u32 r = (gpr[RT].w[0] & (0x00FFFFFFu >> shift)) | (w << (24 - shift));
            set_gpr32s(RT, r);
            break;
        }
        case 0x23: {
            u32 a = gpr[RS].w[0] + IMM;
            if (UNLIKELY(a & 3)) { cop0[C0_BADVADDR] = a; raise_exception(EXC_ADEL); break; }
            set_gpr32s(RT, bus_.read<u32>(a));
            break;
        }
        case 0x24: set_gpr64(RT, bus_.read<u8>(gpr[RS].w[0] + IMM)); break;
        case 0x25: {
            u32 a = gpr[RS].w[0] + IMM;
            if (UNLIKELY(a & 1)) { cop0[C0_BADVADDR] = a; raise_exception(EXC_ADEL); break; }
            set_gpr64(RT, bus_.read<u16>(a));
            break;
        }
        case 0x26: {  // LWR
            u32 addr = gpr[RS].w[0] + IMM;
            u32 shift = (addr & 3) * 8;
            u32 w = bus_.read<u32>(addr & ~3u);
            if (!RT) break;
            if (shift == 0) {
                gpr[RT].d[0] = sext32(w);
            } else {
                gpr[RT].w[0] = (gpr[RT].w[0] & (0xFFFFFF00u << (24 - shift))) | (w >> shift);
            }
            break;
        }
        case 0x27: {
            u32 a = gpr[RS].w[0] + IMM;
            if (UNLIKELY(a & 3)) { cop0[C0_BADVADDR] = a; raise_exception(EXC_ADEL); break; }
            set_gpr64(RT, bus_.read<u32>(a));
            break;
        }
        case 0x28: bus_.write<u8>(gpr[RS].w[0] + IMM, (u8)gpr[RT].w[0]); break;
        case 0x29: {
            u32 a = gpr[RS].w[0] + IMM;
            if (UNLIKELY(a & 1)) { cop0[C0_BADVADDR] = a; raise_exception(EXC_ADES); break; }
            bus_.write<u16>(a, (u16)gpr[RT].w[0]);
            break;
        }
        case 0x2A: {  // SWL
            u32 addr = gpr[RS].w[0] + IMM;
            u32 shift = (addr & 3) * 8;
            u32 w = bus_.read<u32>(addr & ~3u);
            u32 keep = shift == 24 ? 0 : (0xFFFFFF00u << shift);
            bus_.write<u32>(addr & ~3u, (w & keep) | (gpr[RT].w[0] >> (24 - shift)));
            break;
        }
        case 0x2B: {
            u32 a = gpr[RS].w[0] + IMM;
            if (UNLIKELY(a & 3)) { cop0[C0_BADVADDR] = a; raise_exception(EXC_ADES); break; }
            bus_.write<u32>(a, gpr[RT].w[0]);
            break;
        }
        case 0x2C: {  // SDL
            u32 addr = gpr[RS].w[0] + IMM;
            u32 shift = (addr & 7) * 8;
            u64 d = bus_.read<u64>(addr & ~7u);
            u64 keep = shift == 56 ? 0 : (0xFFFFFFFFFFFFFF00ull << shift);
            bus_.write<u64>(addr & ~7u, (d & keep) | (gpr[RT].d[0] >> (56 - shift)));
            break;
        }
        case 0x2D: {  // SDR
            u32 addr = gpr[RS].w[0] + IMM;
            u32 shift = (addr & 7) * 8;
            u64 d = bus_.read<u64>(addr & ~7u);
            u64 keep = shift ? (0x00FFFFFFFFFFFFFFull >> (56 - shift)) : 0;
            bus_.write<u64>(addr & ~7u, (d & keep) | (gpr[RT].d[0] << shift));
            break;
        }
        case 0x2E: {  // SWR
            u32 addr = gpr[RS].w[0] + IMM;
            u32 shift = (addr & 3) * 8;
            u32 w = bus_.read<u32>(addr & ~3u);
            u32 keep = shift ? (0x00FFFFFFu >> (24 - shift)) : 0;
            bus_.write<u32>(addr & ~3u, (w & keep) | (gpr[RT].w[0] << shift));
            break;
        }
        case 0x2F: break;  // CACHE
        case 0x31: fpr[RT].u = bus_.read<u32>(gpr[RS].w[0] + IMM); break;  // LWC1
        case 0x33: break;  // PREF
        case 0x36:         // LQC2
            if (vu0_) vu0_->vf[RT] = bus_.read128(gpr[RS].w[0] + IMM), vu0_->vf[0] = VU::vf0_value();
            break;
        case 0x37: {
            u32 a = gpr[RS].w[0] + IMM;
            if (UNLIKELY(a & 7)) { cop0[C0_BADVADDR] = a; raise_exception(EXC_ADEL); break; }
            set_gpr64(RT, bus_.read<u64>(a));
            break;
        }
        case 0x39: bus_.write<u32>(gpr[RS].w[0] + IMM, fpr[RT].u); break;  // SWC1
        case 0x3E:                                                          // SQC2
            if (vu0_) bus_.write128(gpr[RS].w[0] + IMM, vu0_->vf[RT]);
            break;
        case 0x3F: {
            u32 a = gpr[RS].w[0] + IMM;
            if (UNLIKELY(a & 7)) { cop0[C0_BADVADDR] = a; raise_exception(EXC_ADES); break; }
            bus_.write<u64>(a, gpr[RT].d[0]);
            break;
        }
        default: unknown(op); break;
    }
}

void EECpu::op_special(u32 op) {
    switch (op & 63) {
        case 0x00: set_gpr32s(RD, gpr[RT].w[0] << SA); break;
        case 0x02: set_gpr32s(RD, gpr[RT].w[0] >> SA); break;
        case 0x03: set_gpr32s(RD, (u32)((s32)gpr[RT].w[0] >> SA)); break;
        case 0x04: set_gpr32s(RD, gpr[RT].w[0] << (gpr[RS].w[0] & 31)); break;
        case 0x06: set_gpr32s(RD, gpr[RT].w[0] >> (gpr[RS].w[0] & 31)); break;
        case 0x07: set_gpr32s(RD, (u32)((s32)gpr[RT].w[0] >> (gpr[RS].w[0] & 31))); break;
        case 0x08: branch(true, gpr[RS].w[0]); break;
        case 0x09: {
            u32 target = gpr[RS].w[0];
            set_gpr64(RD, cur_pc_ + 8);
            branch(true, target);
            break;
        }
        case 0x0A: if (gpr[RT].d[0] == 0) set_gpr64(RD, gpr[RS].d[0]); break;
        case 0x0B: if (gpr[RT].d[0] != 0) set_gpr64(RD, gpr[RS].d[0]); break;
        case 0x0C: raise_exception(EXC_SYSCALL); break;
        case 0x0D: raise_exception(EXC_BREAK); break;
        case 0x0F: break;  // SYNC
        case 0x10: set_gpr64(RD, hi.d[0]); break;
        case 0x11: hi.d[0] = gpr[RS].d[0]; break;
        case 0x12: set_gpr64(RD, lo.d[0]); break;
        case 0x13: lo.d[0] = gpr[RS].d[0]; break;
        case 0x14: set_gpr64(RD, gpr[RT].d[0] << (gpr[RS].w[0] & 63)); break;
        case 0x16: set_gpr64(RD, gpr[RT].d[0] >> (gpr[RS].w[0] & 63)); break;
        case 0x17: set_gpr64(RD, (u64)(gpr[RT].sd[0] >> (gpr[RS].w[0] & 63))); break;
        case 0x18: {  // MULT (EE: also writes rd)
            s64 p = (s64)(s32)gpr[RS].w[0] * (s32)gpr[RT].w[0];
            lo.d[0] = sext32((u32)p);
            hi.d[0] = sext32((u32)(p >> 32));
            set_gpr64(RD, lo.d[0]);
            break;
        }
        case 0x19: {
            u64 p = (u64)gpr[RS].w[0] * gpr[RT].w[0];
            lo.d[0] = sext32((u32)p);
            hi.d[0] = sext32((u32)(p >> 32));
            set_gpr64(RD, lo.d[0]);
            break;
        }
        case 0x1A: {  // DIV
            s32 n = (s32)gpr[RS].w[0], d = (s32)gpr[RT].w[0];
            if (d == 0) { lo.d[0] = sext32(n >= 0 ? 0xFFFFFFFF : 1); hi.d[0] = sext32((u32)n); }
            else if (n == INT32_MIN && d == -1) { lo.d[0] = sext32(0x80000000); hi.d[0] = 0; }
            else { lo.d[0] = sext32((u32)(n / d)); hi.d[0] = sext32((u32)(n % d)); }
            break;
        }
        case 0x1B: {
            u32 n = gpr[RS].w[0], d = gpr[RT].w[0];
            if (d == 0) { lo.d[0] = sext32(0xFFFFFFFF); hi.d[0] = sext32(n); }
            else { lo.d[0] = sext32(n / d); hi.d[0] = sext32(n % d); }
            break;
        }
        case 0x20: {
            s32 r;
            if (__builtin_add_overflow((s32)gpr[RS].w[0], (s32)gpr[RT].w[0], &r)) { raise_exception(EXC_OVF); break; }
            set_gpr32s(RD, (u32)r);
            break;
        }
        case 0x21: set_gpr32s(RD, gpr[RS].w[0] + gpr[RT].w[0]); break;
        case 0x22: {
            s32 r;
            if (__builtin_sub_overflow((s32)gpr[RS].w[0], (s32)gpr[RT].w[0], &r)) { raise_exception(EXC_OVF); break; }
            set_gpr32s(RD, (u32)r);
            break;
        }
        case 0x23: set_gpr32s(RD, gpr[RS].w[0] - gpr[RT].w[0]); break;
        case 0x24: set_gpr64(RD, gpr[RS].d[0] & gpr[RT].d[0]); break;
        case 0x25: set_gpr64(RD, gpr[RS].d[0] | gpr[RT].d[0]); break;
        case 0x26: set_gpr64(RD, gpr[RS].d[0] ^ gpr[RT].d[0]); break;
        case 0x27: set_gpr64(RD, ~(gpr[RS].d[0] | gpr[RT].d[0])); break;
        case 0x28: set_gpr64(RD, sa); break;  // MFSA
        case 0x29: sa = gpr[RS].d[0]; break;  // MTSA
        case 0x2A: set_gpr64(RD, gpr[RS].sd[0] < gpr[RT].sd[0]); break;
        case 0x2B: set_gpr64(RD, gpr[RS].d[0] < gpr[RT].d[0]); break;
        case 0x2C: {
            s64 r;
            if (__builtin_add_overflow(gpr[RS].sd[0], gpr[RT].sd[0], &r)) { raise_exception(EXC_OVF); break; }
            set_gpr64(RD, (u64)r);
            break;
        }
        case 0x2D: set_gpr64(RD, gpr[RS].d[0] + gpr[RT].d[0]); break;
        case 0x2E: {
            s64 r;
            if (__builtin_sub_overflow(gpr[RS].sd[0], gpr[RT].sd[0], &r)) { raise_exception(EXC_OVF); break; }
            set_gpr64(RD, (u64)r);
            break;
        }
        case 0x2F: set_gpr64(RD, gpr[RS].d[0] - gpr[RT].d[0]); break;
        case 0x30: if (gpr[RS].sd[0] >= gpr[RT].sd[0]) raise_exception(EXC_TRAP); break;
        case 0x31: if (gpr[RS].d[0] >= gpr[RT].d[0]) raise_exception(EXC_TRAP); break;
        case 0x32: if (gpr[RS].sd[0] < gpr[RT].sd[0]) raise_exception(EXC_TRAP); break;
        case 0x33: if (gpr[RS].d[0] < gpr[RT].d[0]) raise_exception(EXC_TRAP); break;
        case 0x34: if (gpr[RS].d[0] == gpr[RT].d[0]) raise_exception(EXC_TRAP); break;
        case 0x36: if (gpr[RS].d[0] != gpr[RT].d[0]) raise_exception(EXC_TRAP); break;
        case 0x38: set_gpr64(RD, gpr[RT].d[0] << SA); break;
        case 0x3A: set_gpr64(RD, gpr[RT].d[0] >> SA); break;
        case 0x3B: set_gpr64(RD, (u64)(gpr[RT].sd[0] >> SA)); break;
        case 0x3C: set_gpr64(RD, gpr[RT].d[0] << (SA + 32)); break;
        case 0x3E: set_gpr64(RD, gpr[RT].d[0] >> (SA + 32)); break;
        case 0x3F: set_gpr64(RD, (u64)(gpr[RT].sd[0] >> (SA + 32))); break;
        default: unknown(op); break;
    }
}

void EECpu::op_regimm(u32 op) {
    s64 v = gpr[RS].sd[0];
    u32 target = pc + (IMM << 2);
    switch (RT) {
        case 0x00: branch(v < 0, target); break;
        case 0x01: branch(v >= 0, target); break;
        case 0x02: branch_likely(v < 0, target); break;
        case 0x03: branch_likely(v >= 0, target); break;
        case 0x08: if (v >= (s64)IMM) raise_exception(EXC_TRAP); break;
        case 0x09: if ((u64)v >= (u64)(s64)IMM) raise_exception(EXC_TRAP); break;
        case 0x0A: if (v < (s64)IMM) raise_exception(EXC_TRAP); break;
        case 0x0B: if ((u64)v < (u64)(s64)IMM) raise_exception(EXC_TRAP); break;
        case 0x0C: if (v == (s64)IMM) raise_exception(EXC_TRAP); break;
        case 0x0E: if (v != (s64)IMM) raise_exception(EXC_TRAP); break;
        case 0x10: gpr[31].d[0] = cur_pc_ + 8; branch(v < 0, target); break;
        case 0x11: gpr[31].d[0] = cur_pc_ + 8; branch(v >= 0, target); break;
        case 0x12: gpr[31].d[0] = cur_pc_ + 8; branch_likely(v < 0, target); break;
        case 0x13: gpr[31].d[0] = cur_pc_ + 8; branch_likely(v >= 0, target); break;
        case 0x18: sa = ((gpr[RS].w[0] & 15) ^ (UIMM & 15)); break;        // MTSAB
        case 0x19: sa = ((gpr[RS].w[0] & 7) ^ (UIMM & 7)) << 1; break;     // MTSAH
        default: unknown(op); break;
    }
}

void EECpu::op_cop0(u32 op) {
    switch (RS) {
        case 0x00: {  // MFC0
            u32 v;
            if (RD == C0_PERF) v = 0;
            else v = cop0[RD];
            set_gpr32s(RT, v);
            break;
        }
        case 0x04: {  // MTC0
            u32 v = gpr[RT].w[0];
            switch (RD) {
                case C0_COMPARE: cop0[C0_CAUSE] &= ~0x8000u; cop0[RD] = v; break;
                case C0_CAUSE: cop0[RD] = (cop0[RD] & ~0x300u) | (v & 0x300); break;
                case C0_PRID: break;
                case C0_PERF: break;
                default: cop0[RD] = v; break;
            }
            break;
        }
        case 0x08: {  // BC0F/BC0T/BC0FL/BC0TL
            bool cond = cpcond0 ? cpcond0() : true;
            u32 target = pc + (IMM << 2);
            switch (RT) {
                case 0: branch(!cond, target); break;
                case 1: branch(cond, target); break;
                case 2: branch_likely(!cond, target); break;
                case 3: branch_likely(cond, target); break;
                default: unknown(op);
            }
            break;
        }
        case 0x10:
            switch (op & 63) {
                case 0x01: case 0x02: case 0x06: case 0x08: break;  // TLB ops: fixed mapping
                case 0x18: {  // ERET
                    u32& st = cop0[C0_STATUS];
                    if (st & 4) { set_pc(cop0[C0_ERROREPC]); st &= ~4u; }
                    else { set_pc(cop0[C0_EPC]); st &= ~2u; }
                    break;
                }
                case 0x38: cop0[C0_STATUS] |= 0x10000; break;    // EI
                case 0x39: cop0[C0_STATUS] &= ~0x10000u; break;  // DI
                default: unknown(op);
            }
            break;
        default: unknown(op); break;
    }
}

// ---- PS2 FPU: no infinities/NaNs/denormals; results saturate to +/-FLT_MAX ----
static FORCE_INLINE float fpu_in(u32 bits) {
    u32 e = bits & 0x7F800000;
    if (e == 0) bits &= 0x80000000;                         // denormal -> signed zero
    else if (e == 0x7F800000) bits = (bits & 0x80000000) | 0x7F7FFFFF;  // treat as max
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}
static FORCE_INLINE u32 fbits(float f) { u32 u; std::memcpy(&u, &f, 4); return u; }

float EECpu::fpu_clamp_result(float r) {
    u32 b = fbits(r);
    u32 e = b & 0x7F800000;
    if (e == 0x7F800000) {
        fcr31 |= 0x8008;  // O and SO
        b = (b & 0x80000000) | 0x7F7FFFFF;
    } else if (e == 0 && (b & 0x7FFFFF)) {
        fcr31 |= 0x4004;  // U and SU
        b &= 0x80000000;
    }
    std::memcpy(&r, &b, 4);
    return r;
}
float EECpu::fpu_add(float a, float b) { return fpu_clamp_result(a + b); }
float EECpu::fpu_sub(float a, float b) { return fpu_clamp_result(a - b); }
float EECpu::fpu_mul(float a, float b) { return fpu_clamp_result(a * b); }

void EECpu::op_cop1(u32 op) {
    const int ft = RT, fs = RD, fd = SA;
    switch (RS) {
        case 0x00: set_gpr32s(RT, fpr[fs].u); return;  // MFC1
        case 0x02: set_gpr32s(RT, fs == 31 ? fcr31 : (fs == 0 ? fcr0 : 0)); return;
        case 0x04: fpr[fs].u = gpr[RT].w[0]; return;
        case 0x06: if (fs == 31) fcr31 = (gpr[RT].w[0] & 0x0083C078) | 0x01000001; return;
        case 0x08: {
            bool c = (fcr31 >> 23) & 1;
            u32 target = pc + (IMM << 2);
            switch (RT) {
                case 0: branch(!c, target); break;
                case 1: branch(c, target); break;
                case 2: branch_likely(!c, target); break;
                case 3: branch_likely(c, target); break;
                default: unknown(op);
            }
            return;
        }
        case 0x14:  // W format
            if ((op & 63) == 0x20) { fpr[fd].f = (float)(s32)fpr[fs].u; return; }
            unknown(op);
            return;
        case 0x10: break;
        default: unknown(op); return;
    }
    float s = fpu_in(fpr[fs].u), t = fpu_in(fpr[ft].u);
    auto setc = [&](bool c) { fcr31 = c ? (fcr31 | 0x800000) : (fcr31 & ~0x800000u); };
    switch (op & 63) {
        case 0x00: fpr[fd].f = fpu_add(s, t); break;
        case 0x01: fpr[fd].f = fpu_sub(s, t); break;
        case 0x02: fpr[fd].f = fpu_mul(s, t); break;
        case 0x03:
            fcr31 &= ~0x30000u;
            if (t == 0.0f) {
                fcr31 |= (s == 0.0f) ? 0x20040 : 0x10020;  // I/SI or D/SD
                fpr[fd].u = ((fbits(s) ^ fbits(t)) & 0x80000000) | 0x7F7FFFFF;
            } else {
                fpr[fd].f = fpu_clamp_result(s / t);
            }
            break;
        case 0x04:
            fcr31 &= ~0x30000u;
            if (fbits(t) & 0x80000000 && t != 0.0f) fcr31 |= 0x20040;
            fpr[fd].f = std::sqrt(std::fabs(t));
            break;
        case 0x05: fpr[fd].u = fpr[fs].u & 0x7FFFFFFF; fcr31 &= ~0xC000u; break;
        case 0x06: fpr[fd].u = fpr[fs].u; break;
        case 0x07: fpr[fd].u = fpr[fs].u ^ 0x80000000; fcr31 &= ~0xC000u; break;
        case 0x16: {  // RSQRT
            fcr31 &= ~0x30000u;
            float r = std::sqrt(std::fabs(t));
            if (r == 0.0f) {
                fcr31 |= 0x10020;
                fpr[fd].u = ((fbits(s) ^ fbits(t)) & 0x80000000) | 0x7F7FFFFF;
            } else {
                if (fbits(t) & 0x80000000) fcr31 |= 0x20040;
                fpr[fd].f = fpu_clamp_result(s / r);
            }
            break;
        }
        case 0x18: acc.f = fpu_add(s, t); break;
        case 0x19: acc.f = fpu_sub(s, t); break;
        case 0x1A: acc.f = fpu_mul(s, t); break;
        case 0x1C: fpr[fd].f = fpu_add(fpu_in(acc.u), fpu_mul(s, t)); break;
        case 0x1D: fpr[fd].f = fpu_sub(fpu_in(acc.u), fpu_mul(s, t)); break;
        case 0x1E: acc.f = fpu_add(fpu_in(acc.u), fpu_mul(s, t)); break;
        case 0x1F: acc.f = fpu_sub(fpu_in(acc.u), fpu_mul(s, t)); break;
        case 0x24: {  // CVT.W.S
            u32 b = fpr[fs].u;
            if ((b & 0x7F800000) >= 0x4F000000) fpr[fd].u = (b & 0x80000000) ? 0x80000000 : 0x7FFFFFFF;
            else fpr[fd].u = (u32)(s32)fpu_in(b);
            break;
        }
        case 0x28: fpr[fd].f = s > t ? s : t; fcr31 &= ~0xC000u; break;
        case 0x29: fpr[fd].f = s < t ? s : t; fcr31 &= ~0xC000u; break;
        case 0x30: setc(false); break;
        case 0x32: setc(s == t); break;
        case 0x34: setc(s < t); break;
        case 0x36: setc(s <= t); break;
        default: unknown(op); break;
    }
}

void EECpu::op_cop2(u32 op) {
    if (!vu0_) { unknown(op); return; }
    switch (RS) {
        case 0x01: if (RT) gpr[RT] = vu0_->vf[RD]; return;                    // QMFC2
        case 0x02: set_gpr32s(RT, vu0_->read_ctrl(RD)); return;               // CFC2
        case 0x05: if (RD) vu0_->vf[RD] = gpr[RT]; return;                    // QMTC2
        case 0x06: vu0_->write_ctrl(RD, gpr[RT].w[0]); return;                // CTC2
        case 0x08: {                                                          // BC2x
            bool c = vu0_->running();
            u32 target = pc + (IMM << 2);
            switch (RT) {
                case 0: branch(!c, target); break;
                case 1: branch(c, target); break;
                case 2: branch_likely(!c, target); break;
                case 3: branch_likely(c, target); break;
            }
            return;
        }
        default:
            if (RS >= 0x10) { vu0_->execute_macro(op); return; }
            unknown(op);
    }
}
