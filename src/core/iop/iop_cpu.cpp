#include "iop_cpu.h"
#include "common/log.h"
#include "iop_jit.h"

#define RS ((op >> 21) & 31)
#define RT ((op >> 16) & 31)
#define RD ((op >> 11) & 31)
#define SA ((op >> 6) & 31)
#define IMM ((s32)(s16)(op & 0xFFFF))
#define UIMM (op & 0xFFFF)

IopCpu::~IopCpu() { delete jit_; }

bool IopCpu::enable_jit(Iop* owner, bool on) {
    if (!on) { delete jit_; jit_ = nullptr; return true; }
    if (jit_) return true;
    jit_ = new IopJit(*this, *owner);
    if (!jit_->ok()) { delete jit_; jit_ = nullptr; return false; }
    return true;
}

void IopCpu::reset() {
    std::memset(gpr, 0, sizeof(gpr));
    std::memset(cop0, 0, sizeof(cop0));
    hi = lo = 0;
    cop0[12] = 0x00400000;  // BEV
    cop0[15] = 0x0000001F;  // PRId: IOP
    set_pc(0xBFC00000);
    load_reg_ = next_load_reg_ = 0;
    cycles = 0;
}

void IopCpu::raise_exception(u32 code) {
    u32& sr = cop0[12];
    u32& cause = cop0[13];
    cause = (cause & ~0x7Cu) | (code << 2);
    cop0[14] = in_delay_ ? cur_pc_ - 4 : cur_pc_;
    if (in_delay_) cause |= 0x80000000u;
    else cause &= ~0x80000000u;
    sr = (sr & ~0x3Fu) | ((sr << 2) & 0x3F);
    set_pc((sr & 0x400000) ? 0xBFC00180 : 0x80000080);
}

int IopCpu::run(int budget) {
    if (jit_) {
        int done = jit_->run(budget);
        cycles += done;
        return done;
    }
    int n = 0;
    while (n < budget) {
        // Hardware interrupt line feeds Cause.IP2
        if (irq_) cop0[13] |= 0x400;
        else cop0[13] &= ~0x400u;
        u32 sr = cop0[12];
        if ((sr & 1) && (sr & cop0[13] & 0xFF00)) {
            cur_pc_ = pc;
            in_delay_ = branch_pending_;
            if (in_delay_) cur_pc_ = pc;
            raise_exception(0);
        }
        step();
        n++;
    }
    cycles += n;
    return n;
}

void IopCpu::step() {
    if (UNLIKELY(pc == hook_pc) && on_pc_hook) on_pc_hook(*this);
    cur_pc_ = pc;
    in_delay_ = branch_pending_;
    branch_pending_ = false;
    u32 op = bus_.read32(pc);
    pc = next_pc;
    next_pc += 4;
    next_load_reg_ = 0;
    execute(op);
    // Retire the load issued by the previous instruction, then promote this one.
    if (load_reg_) gpr[load_reg_] = load_val_;
    load_reg_ = next_load_reg_;
    load_val_ = next_load_val_;
    gpr[0] = 0;
}

void IopCpu::execute(u32 op) {
    switch (op >> 26) {
        case 0x00:
            switch (op & 63) {
                case 0x00: set_reg(RD, gpr[RT] << SA); break;
                case 0x02: set_reg(RD, gpr[RT] >> SA); break;
                case 0x03: set_reg(RD, (u32)((s32)gpr[RT] >> SA)); break;
                case 0x04: set_reg(RD, gpr[RT] << (gpr[RS] & 31)); break;
                case 0x06: set_reg(RD, gpr[RT] >> (gpr[RS] & 31)); break;
                case 0x07: set_reg(RD, (u32)((s32)gpr[RT] >> (gpr[RS] & 31))); break;
                case 0x08: branch(true, gpr[RS]); break;
                case 0x09: { u32 t = gpr[RS]; set_reg(RD, cur_pc_ + 8); branch(true, t); break; }
                case 0x0C: raise_exception(8); break;
                case 0x0D: raise_exception(9); break;
                case 0x10: set_reg(RD, hi); break;
                case 0x11: hi = gpr[RS]; break;
                case 0x12: set_reg(RD, lo); break;
                case 0x13: lo = gpr[RS]; break;
                case 0x18: { s64 p = (s64)(s32)gpr[RS] * (s32)gpr[RT]; lo = (u32)p; hi = (u32)(p >> 32); break; }
                case 0x19: { u64 p = (u64)gpr[RS] * gpr[RT]; lo = (u32)p; hi = (u32)(p >> 32); break; }
                case 0x1A: {
                    s32 n = (s32)gpr[RS], d = (s32)gpr[RT];
                    if (d == 0) { lo = n >= 0 ? 0xFFFFFFFF : 1; hi = (u32)n; }
                    else if (n == INT32_MIN && d == -1) { lo = 0x80000000; hi = 0; }
                    else { lo = (u32)(n / d); hi = (u32)(n % d); }
                    break;
                }
                case 0x1B: {
                    u32 n = gpr[RS], d = gpr[RT];
                    if (d == 0) { lo = 0xFFFFFFFF; hi = n; }
                    else { lo = n / d; hi = n % d; }
                    break;
                }
                case 0x20: {
                    s32 r;
                    if (__builtin_add_overflow((s32)gpr[RS], (s32)gpr[RT], &r)) raise_exception(12);
                    else set_reg(RD, (u32)r);
                    break;
                }
                case 0x21: set_reg(RD, gpr[RS] + gpr[RT]); break;
                case 0x22: {
                    s32 r;
                    if (__builtin_sub_overflow((s32)gpr[RS], (s32)gpr[RT], &r)) raise_exception(12);
                    else set_reg(RD, (u32)r);
                    break;
                }
                case 0x23: set_reg(RD, gpr[RS] - gpr[RT]); break;
                case 0x24: set_reg(RD, gpr[RS] & gpr[RT]); break;
                case 0x25: set_reg(RD, gpr[RS] | gpr[RT]); break;
                case 0x26: set_reg(RD, gpr[RS] ^ gpr[RT]); break;
                case 0x27: set_reg(RD, ~(gpr[RS] | gpr[RT])); break;
                case 0x2A: set_reg(RD, (s32)gpr[RS] < (s32)gpr[RT]); break;
                case 0x2B: set_reg(RD, gpr[RS] < gpr[RT]); break;
                default: LOGW("iop", "bad special %08x @%08x", op, cur_pc_); raise_exception(10); break;
            }
            break;
        case 0x01: {
            bool link = (RT & 0x1E) == 0x10;
            bool cond = (RT & 1) ? (s32)gpr[RS] >= 0 : (s32)gpr[RS] < 0;
            u32 target = pc + (IMM << 2);
            if (link) set_reg(31, cur_pc_ + 8);
            branch(cond, target);
            break;
        }
        case 0x02: branch(true, (pc & 0xF0000000) | ((op & 0x3FFFFFF) << 2)); break;
        case 0x03: set_reg(31, cur_pc_ + 8); branch(true, (pc & 0xF0000000) | ((op & 0x3FFFFFF) << 2)); break;
        case 0x04: branch(gpr[RS] == gpr[RT], pc + (IMM << 2)); break;
        case 0x05: branch(gpr[RS] != gpr[RT], pc + (IMM << 2)); break;
        case 0x06: branch((s32)gpr[RS] <= 0, pc + (IMM << 2)); break;
        case 0x07: branch((s32)gpr[RS] > 0, pc + (IMM << 2)); break;
        case 0x08: {
            s32 r;
            if (__builtin_add_overflow((s32)gpr[RS], IMM, &r)) raise_exception(12);
            else set_reg(RT, (u32)r);
            break;
        }
        case 0x09: set_reg(RT, gpr[RS] + IMM); break;
        case 0x0A: set_reg(RT, (s32)gpr[RS] < IMM); break;
        case 0x0B: set_reg(RT, gpr[RS] < (u32)IMM); break;
        case 0x0C: set_reg(RT, gpr[RS] & UIMM); break;
        case 0x0D: set_reg(RT, gpr[RS] | UIMM); break;
        case 0x0E: set_reg(RT, gpr[RS] ^ UIMM); break;
        case 0x0F: set_reg(RT, UIMM << 16); break;
        case 0x10:  // COP0
            switch (RS) {
                case 0x00: schedule_load(RT, cop0[RD]); break;
                case 0x04: cop0[RD] = gpr[RT]; if (RD == 13) cop0[13] &= ~0x300u, cop0[13] |= gpr[RT] & 0x300; break;
                case 0x10:
                    if ((op & 63) == 0x10) {  // RFE
                        u32& sr = cop0[12];
                        sr = (sr & ~0xFu) | ((sr >> 2) & 0xF);
                    }
                    break;
                default: break;
            }
            break;
        case 0x20: schedule_load(RT, (u32)(s32)(s8)bus_.read8(gpr[RS] + IMM)); break;
        case 0x21: schedule_load(RT, (u32)(s32)(s16)bus_.read16(gpr[RS] + IMM)); break;
        case 0x22: {  // LWL: merges with the in-flight value of rt
            u32 addr = gpr[RS] + IMM;
            u32 cur = (load_reg_ == (int)RT) ? load_val_ : gpr[RT];
            u32 w = bus_.read32(addr & ~3u);
            u32 sh = (addr & 3) * 8;
            schedule_load(RT, (cur & (0x00FFFFFFu >> sh)) | (w << (24 - sh)));
            break;
        }
        case 0x23: {
            u32 a = gpr[RS] + IMM;
            if (a & 3) { cop0[8] = a; raise_exception(4); break; }
            schedule_load(RT, bus_.read32(a));
            break;
        }
        case 0x24: schedule_load(RT, bus_.read8(gpr[RS] + IMM)); break;
        case 0x25: schedule_load(RT, bus_.read16(gpr[RS] + IMM)); break;
        case 0x26: {  // LWR
            u32 addr = gpr[RS] + IMM;
            u32 cur = (load_reg_ == (int)RT) ? load_val_ : gpr[RT];
            u32 w = bus_.read32(addr & ~3u);
            u32 sh = (addr & 3) * 8;
            u32 keep = sh ? (0xFFFFFF00u << (24 - sh)) : 0;
            schedule_load(RT, (cur & keep) | (w >> sh));
            break;
        }
        case 0x28: if (!(cop0[12] & 0x10000)) bus_.write8(gpr[RS] + IMM, (u8)gpr[RT]); break;
        case 0x29: if (!(cop0[12] & 0x10000)) bus_.write16(gpr[RS] + IMM, (u16)gpr[RT]); break;
        case 0x2A: {
            if (cop0[12] & 0x10000) break;
            u32 addr = gpr[RS] + IMM;
            u32 sh = (addr & 3) * 8;
            u32 w = bus_.read32(addr & ~3u);
            u32 keep = sh == 24 ? 0 : (0xFFFFFF00u << sh);
            bus_.write32(addr & ~3u, (w & keep) | (gpr[RT] >> (24 - sh)));
            break;
        }
        case 0x2B: {
            if (cop0[12] & 0x10000) break;  // cache isolated
            u32 a = gpr[RS] + IMM;
            if (a & 3) { cop0[8] = a; raise_exception(5); break; }
            bus_.write32(a, gpr[RT]);
            break;
        }
        case 0x2E: {
            if (cop0[12] & 0x10000) break;
            u32 addr = gpr[RS] + IMM;
            u32 sh = (addr & 3) * 8;
            u32 w = bus_.read32(addr & ~3u);
            u32 keep = sh ? (0x00FFFFFFu >> (24 - sh)) : 0;
            bus_.write32(addr & ~3u, (w & keep) | (gpr[RT] << sh));
            break;
        }
        case 0x32: case 0x3A: break;  // LWC2/SWC2 (no GTE on IOP)
        default: LOGW("iop", "bad opcode %08x @%08x", op, cur_pc_); raise_exception(10); break;
    }
}
