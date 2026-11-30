#include "iop_jit.h"
#include "iop_cpu.h"
#include "iop.h"
#include "core/jit/x64_emitter.h"
#include "common/log.h"

using namespace x64;

static constexpr size_t kCodeCacheSize = 32 * 1024 * 1024;
static constexpr int kMaxBlockInstrs = 96;
static constexpr u32 kRamWords = 0x200000 / 4, kBiosWords = 0x400000 / 4;

IopJit::IopJit(IopCpu& cpu, Iop& iop) : cpu_(cpu), iop_(iop) {
    if (!mem_.allocate(kCodeCacheSize)) return;
    ram_entries_ = new Entry[kRamWords]();
    bios_entries_ = new Entry[kBiosWords]();
    iop_.on_code_write = [this](u32 page) { invalidate_page(page); };
}

IopJit::~IopJit() {
    delete[] ram_entries_;
    delete[] bios_entries_;
    mem_.release();
    iop_.on_code_write = nullptr;
}

void IopJit::flush() {
    for (u32 i = 0; i < kRamWords; i++) ram_entries_[i] = Entry();
    for (u32 i = 0; i < kBiosWords; i++) bios_entries_[i] = Entry();
    std::memset(iop_.code_pages(), 0, 512);
    used_ = 0;
}

void IopJit::invalidate_page(u32 page) {
    for (u32 i = 0; i < 1024; i++) ram_entries_[page * 1024 + i] = Entry();
}

IopJit::Entry* IopJit::entry(u32 pc) {
    u32 p = pc & 0x1FFFFFFF;
    if (p < 0x00800000) return &ram_entries_[(p & 0x1FFFFF) >> 2];
    if (p >= 0x1FC00000 && p < 0x20000000) return &bios_entries_[(p & 0x3FFFFF) >> 2];
    return nullptr;
}

struct IopJitAccess {
    // Runs one instruction in the interpreter on behalf of compiled code.
    static u32 interp(IopCpu* c, u32 op, u32 pc, u32 in_delay) {
        c->cur_pc_ = pc;
        c->in_delay_ = in_delay != 0;
        c->branch_pending_ = false;
        c->pc = pc + 4;
        c->next_pc = pc + 8;
        c->next_load_reg_ = 0;
        c->execute(op);
        if (c->next_load_reg_) c->gpr[c->next_load_reg_] = c->next_load_val_;  // commit (e.g. MFC0)
        c->next_load_reg_ = 0;
        c->gpr[0] = 0;
        return (c->pc != pc + 4 || c->branch_pending_) ? 1 : 0;
    }
    static bool pending(IopCpu& c) { return c.branch_pending_ || c.load_reg_ != 0; }
    static void step(IopCpu& c) { c.step(); }
    static void check_irq(IopCpu& c) {
        if (c.irq_) c.cop0[13] |= 0x400;
        else c.cop0[13] &= ~0x400u;
        u32 sr = c.cop0[12];
        if ((sr & 1) && (sr & c.cop0[13] & 0xFF00)) {
            c.cur_pc_ = c.pc;
            c.in_delay_ = false;
            c.raise_exception(0);
        }
    }
};

int IopJit::run(int budget) {
    int executed = 0;
    while (executed < budget) {
        if (IopJitAccess::pending(cpu_)) {  // finish an interpreter delay slot / pending load
            IopJitAccess::step(cpu_);
            executed++;
            continue;
        }
        IopJitAccess::check_irq(cpu_);
        if (UNLIKELY(cpu_.pc == cpu_.hook_pc) && cpu_.on_pc_hook) cpu_.on_pc_hook(cpu_);
        Entry* e = entry(cpu_.pc);
        if (!e) { IopJitAccess::step(cpu_); executed++; continue; }
        if (!e->fn && !e->interp) {
            if (used_ + 64 * 1024 > mem_.size) { flush(); e = entry(cpu_.pc); }
            compile(cpu_.pc, *e);
        }
        if (e->fn) {
            executed += (int)e->fn(&cpu_);
        } else {
            for (int i = 0; i < e->interp; i++) IopJitAccess::step(cpu_);
            executed += e->interp;
        }
    }
    return executed;
}

namespace {

bool is_branch(u32 op) {
    u32 opc = op >> 26;
    if (opc == 0 && ((op & 63) == 8 || (op & 63) == 9)) return true;
    return opc >= 1 && opc <= 7;
}
bool is_load(u32 op) { u32 o = op >> 26; return (o >= 0x20 && o <= 0x26) || (o == 0x10 && ((op >> 21) & 31) == 0); }
int load_target(u32 op) { return (op >> 16) & 31; }
// Conservative: does 'op' read or write register r?
bool touches(u32 op, int r) {
    if (r == 0) return false;
    u32 opc = op >> 26;
    if (opc == 2 || opc == 3) return r == 31 && opc == 3;
    int rs = (op >> 21) & 31, rt = (op >> 16) & 31, rd = (op >> 11) & 31;
    return rs == r || rt == r || (opc == 0 && rd == r) || (opc == 1 && r == 31);
}

struct Ctx {
    Emitter& e;
    Iop& iop;
    s32 gpr_off, hi_off, lo_off, pc_off, next_pc_off, sr_off;
    s32 g(int r) const { return gpr_off + r * 4; }
};

void emit_exit(Ctx& c, u32 count, bool set_pc, u32 pc) {
    Emitter& e = c.e;
    if (set_pc) {
        e.mov32_store_imm(RBX, c.pc_off, pc);
        e.mov32_store_imm(RBX, c.next_pc_off, pc + 4);
    }
    e.mov32_imm(RAX, count);
    e.pop(R13); e.pop(R12); e.pop(RBX);
    e.ret();
}

void emit_exit_dynamic(Ctx& c, u32 count) {
    Emitter& e = c.e;
    e.mov32_store(RBX, c.pc_off, R13);
    e.alu32_imm(ADD, R13, 4);
    e.mov32_store(RBX, c.next_pc_off, R13);
    e.mov32_imm(RAX, count);
    e.pop(R13); e.pop(R12); e.pop(RBX);
    e.ret();
}

void emit_fallback(Ctx& c, u32 op, u32 pc, bool in_delay, u32 count_if_exit) {
    Emitter& e = c.e;
    e.mov64_rr(RDI, RBX);
    e.mov32_imm(RSI, op);
    e.mov32_imm(RDX, pc);
    e.mov32_imm(RCX, in_delay ? 1 : 0);
    e.call((const void*)&IopJitAccess::interp);
    e.test32(RAX, RAX);
    size_t ok = e.jcc(E);
    emit_exit(c, count_if_exit, false, 0);
    e.patch(ok);
}

// ESI = effective address; on the fast path RDX = host RAM pointer, RAX = offset.
void emit_ram_check(Ctx& c, u32 op, size_t& slow) {
    Emitter& e = c.e;
    int rs = (op >> 21) & 31;
    s32 imm = (s16)(op & 0xFFFF);
    e.mov32_load(RSI, RBX, c.g(rs));
    if (imm) e.alu32_imm(ADD, RSI, (u32)imm);
    e.mov32_rr(RAX, RSI);
    e.alu32_imm(AND, RAX, 0x1FFFFFFF);
    e.alu32_imm(CMP, RAX, 0x00800000);
    slow = e.jcc(AE);
    e.alu32_imm(AND, RAX, 0x1FFFFF);
    e.mov64_imm(RDX, (u64)(uintptr_t)c.iop.ram());
}

void emit_load(Ctx& c, u32 op, int bytes, bool sign) {
    Emitter& e = c.e;
    int rt = (op >> 16) & 31;
    size_t slow;
    emit_ram_check(c, op, slow);
    e.load_bi(RAX, RDX, RAX, bytes, sign);
    size_t done = e.jmp();
    e.patch(slow);
    e.mov64_imm(RDI, (u64)(uintptr_t)&c.iop);
    static const void* fns[5] = {nullptr, (void*)&Iop::jit_read8, (void*)&Iop::jit_read16, nullptr, (void*)&Iop::jit_read32};
    e.call(fns[bytes]);
    if (sign && bytes < 4) {
        e.shift32_imm(SHL, RAX, (u8)(32 - bytes * 8));
        e.shift32_imm(SAR, RAX, (u8)(32 - bytes * 8));
    }
    e.patch(done);
    if (rt) e.mov32_store(RBX, c.g(rt), RAX);
}

void emit_store(Ctx& c, u32 op, int bytes) {
    Emitter& e = c.e;
    int rt = (op >> 16) & 31;
    // Cache isolated (SR.IsC): stores are discarded.
    e.test32_mem_imm(RBX, c.sr_off, 0x10000);
    size_t isolated = e.jcc(NE);
    e.mov32_load(R8, RBX, c.g(rt));
    size_t slow;
    emit_ram_check(c, op, slow);
    // Page holds compiled code? take the slow path so it gets invalidated.
    e.mov32_rr(RCX, RAX);
    e.shift32_imm(SHR, RCX, 12);
    e.mov64_imm(RDI, (u64)(uintptr_t)c.iop.code_pages());
    e.alu64_rr(ADD, RDI, RCX);
    e.movzx8_load(RCX, RDI, 0);
    e.test32(RCX, RCX);
    size_t code = e.jcc(NE);
    e.store_bi(RDX, RAX, R8, bytes);
    size_t done = e.jmp();
    e.patch(slow);
    e.patch(code);
    e.mov64_imm(RDI, (u64)(uintptr_t)&c.iop);
    e.mov32_rr(RDX, R8);
    static const void* fns[5] = {nullptr, (void*)&Iop::jit_write8, (void*)&Iop::jit_write16, nullptr, (void*)&Iop::jit_write32};
    e.call(fns[bytes]);
    e.patch(done);
    e.patch(isolated);
}

bool emit_native(Ctx& c, u32 op) {
    Emitter& e = c.e;
    int rs = (op >> 21) & 31, rt = (op >> 16) & 31, rd = (op >> 11) & 31, sa = (op >> 6) & 31;
    s32 imm = (s16)(op & 0xFFFF);
    u32 uimm = op & 0xFFFF;
    auto st = [&](int r) { if (r) e.mov32_store(RBX, c.g(r), RAX); };
    switch (op >> 26) {
        case 0x00:
            switch (op & 63) {
                case 0x00: case 0x02: case 0x03:
                    if (!rd) return true;
                    e.mov32_load(RAX, RBX, c.g(rt));
                    if (sa) e.shift32_imm((op & 63) == 0 ? SHL : ((op & 63) == 2 ? SHR : SAR), RAX, (u8)sa);
                    st(rd);
                    return true;
                case 0x04: case 0x06: case 0x07:
                    if (!rd) return true;
                    e.mov32_load(RCX, RBX, c.g(rs));
                    e.mov32_load(RAX, RBX, c.g(rt));
                    e.shift32_cl((op & 63) == 4 ? SHL : ((op & 63) == 6 ? SHR : SAR), RAX);
                    st(rd);
                    return true;
                case 0x10: if (rd) { e.mov32_load(RAX, RBX, c.hi_off); st(rd); } return true;
                case 0x11: e.mov32_load(RAX, RBX, c.g(rs)); e.mov32_store(RBX, c.hi_off, RAX); return true;
                case 0x12: if (rd) { e.mov32_load(RAX, RBX, c.lo_off); st(rd); } return true;
                case 0x13: e.mov32_load(RAX, RBX, c.g(rs)); e.mov32_store(RBX, c.lo_off, RAX); return true;
                case 0x21: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27: {
                    if (!rd) return true;
                    e.mov32_load(RAX, RBX, c.g(rs));
                    e.mov32_load(RCX, RBX, c.g(rt));
                    switch (op & 63) {
                        case 0x21: e.alu32_rr(ADD, RAX, RCX); break;
                        case 0x23: e.alu32_rr(SUB, RAX, RCX); break;
                        case 0x24: e.alu32_rr(AND, RAX, RCX); break;
                        case 0x25: e.alu32_rr(OR, RAX, RCX); break;
                        case 0x26: e.alu32_rr(XOR, RAX, RCX); break;
                        case 0x27: e.alu32_rr(OR, RAX, RCX); e.alu32_imm(XOR, RAX, 0xFFFFFFFF); break;
                    }
                    st(rd);
                    return true;
                }
                case 0x2A: case 0x2B:
                    if (!rd) return true;
                    e.mov32_load(RAX, RBX, c.g(rs));
                    e.mov32_load(RCX, RBX, c.g(rt));
                    e.alu32_rr(CMP, RAX, RCX);
                    e.setcc((op & 63) == 0x2A ? L : B, RAX);
                    e.movzx8(RAX, RAX);
                    st(rd);
                    return true;
            }
            return false;
        case 0x09: if (!rt) return true; e.mov32_load(RAX, RBX, c.g(rs)); if (imm) e.alu32_imm(ADD, RAX, (u32)imm); st(rt); return true;
        case 0x0A: case 0x0B:
            if (!rt) return true;
            e.mov32_load(RAX, RBX, c.g(rs));
            e.alu32_imm(CMP, RAX, (u32)imm);
            e.setcc((op >> 26) == 0x0A ? L : B, RAX);
            e.movzx8(RAX, RAX);
            st(rt);
            return true;
        case 0x0C: case 0x0D: case 0x0E:
            if (!rt) return true;
            e.mov32_load(RAX, RBX, c.g(rs));
            e.alu32_imm((op >> 26) == 0x0C ? AND : ((op >> 26) == 0x0D ? OR : XOR), RAX, uimm);
            st(rt);
            return true;
        case 0x0F: if (rt) { e.mov32_imm(RAX, uimm << 16); st(rt); } return true;
        case 0x20: emit_load(c, op, 1, true); return true;
        case 0x21: emit_load(c, op, 2, true); return true;
        case 0x23: emit_load(c, op, 4, false); return true;
        case 0x24: emit_load(c, op, 1, false); return true;
        case 0x25: emit_load(c, op, 2, false); return true;
        case 0x28: emit_store(c, op, 1); return true;
        case 0x29: emit_store(c, op, 2); return true;
        case 0x2B: emit_store(c, op, 4); return true;
    }
    return false;
}

// Unaligned LW/LH/SW/SH raise address errors in the interpreter; keep those exact by
// only translating them natively (alignment faults essentially never occur in IOP code).
void emit_instr(Ctx& c, u32 op, u32 pc, bool in_delay, u32 count_if_exit) {
    if (!emit_native(c, op)) emit_fallback(c, op, pc, in_delay, count_if_exit);
}

}  // namespace

void IopJit::compile(u32 pc, Entry& out) {
    if (pc & 3) { out.interp = 1; return; }
    u32 phys = pc & 0x1FFFFFFF;
    bool in_ram = phys < 0x00800000;
    if (in_ram) iop_.code_pages()[(phys & 0x1FFFFF) >> 12] = 1;

    Emitter e(mem_.rw + used_, mem_.size - used_);
    Ctx c{e, iop_, 0, 0, 0, 0, 0, 0};
    c.gpr_off = (s32)((u8*)&cpu_.gpr[0] - (u8*)&cpu_);
    c.hi_off = (s32)((u8*)&cpu_.hi - (u8*)&cpu_);
    c.lo_off = (s32)((u8*)&cpu_.lo - (u8*)&cpu_);
    c.pc_off = (s32)((u8*)&cpu_.pc - (u8*)&cpu_);
    c.next_pc_off = (s32)((u8*)&cpu_.next_pc - (u8*)&cpu_);
    c.sr_off = (s32)((u8*)&cpu_.cop0[12] - (u8*)&cpu_);

    e.push(RBX); e.push(R12); e.push(R13);
    e.mov64_rr(RBX, RDI);

    u32 page_end = (pc & ~0xFFFu) + 0x1000;
    u32 addr = pc, n = 0;
    auto rd = [&](u32 a) { return iop_.read32(a); };
    for (;;) {
        u32 op = rd(addr);
        // Load-delay hazard: hand the load and its successor to the interpreter.
        if (is_load(op) && touches(rd(addr + 4), load_target(op))) {
            if (n == 0) { out.interp = 2; return; }
            emit_exit(c, n, true, addr);
            break;
        }
        if (is_branch(op)) {
            u32 delay = rd(addr + 4);
            if (addr + 4 >= page_end || is_branch(delay)) {
                if (n == 0) { out.interp = 2; return; }
                emit_exit(c, n, true, addr);
                break;
            }
            u32 opc = op >> 26;
            int rs = (op >> 21) & 31, rt = (op >> 16) & 31, rdr = (op >> 11) & 31;
            s32 imm = (s16)(op & 0xFFFF);
            u32 target = addr + 4 + (u32)(imm << 2);
            bool dynamic = false, always = false;
            Cond cc = E;
            switch (opc) {
                case 0x00:
                    dynamic = always = true;
                    e.mov32_load(R13, RBX, c.g(rs));
                    if ((op & 63) == 9 && rdr) { e.mov32_imm(RAX, addr + 8); e.mov32_store(RBX, c.g(rdr), RAX); }
                    break;
                case 0x02: case 0x03:
                    always = true;
                    target = ((addr + 4) & 0xF0000000) | ((op & 0x3FFFFFF) << 2);
                    if (opc == 3) { e.mov32_imm(RAX, addr + 8); e.mov32_store(RBX, c.g(31), RAX); }
                    break;
                case 0x04: case 0x05:
                    e.mov32_load(RAX, RBX, c.g(rs));
                    e.mov32_load(RCX, RBX, c.g(rt));
                    e.alu32_rr(CMP, RAX, RCX);
                    cc = opc == 4 ? E : NE;
                    break;
                case 0x06: case 0x07:
                    e.mov32_load(RAX, RBX, c.g(rs));
                    e.alu32_imm(CMP, RAX, 0);
                    cc = opc == 6 ? LE : G;
                    break;
                case 0x01:
                    e.mov32_load(RAX, RBX, c.g(rs));
                    e.alu32_imm(CMP, RAX, 0);
                    cc = (rt & 1) ? GE : L;
                    break;
            }
            if (!always) {
                e.setcc(cc, RAX);
                e.movzx8(R12, RAX);
            }
            if (opc == 0x01 && (rt & 0x1E) == 0x10) { e.mov32_imm(RAX, addr + 8); e.mov32_store(RBX, c.g(31), RAX); }
            emit_instr(c, delay, addr + 4, true, n + 2);
            if (dynamic) emit_exit_dynamic(c, n + 2);
            else if (always) emit_exit(c, n + 2, true, target);
            else {
                e.test32(R12, R12);
                size_t nt = e.jcc(E);
                emit_exit(c, n + 2, true, target);
                e.patch(nt);
                emit_exit(c, n + 2, true, addr + 8);
            }
            break;
        }
        emit_instr(c, op, addr, false, n + 1);
        n++;
        addr += 4;
        if (n >= kMaxBlockInstrs || addr >= page_end) { emit_exit(c, n, true, addr); break; }
        if (e.overflow()) break;
    }
    if (e.overflow()) { flush(); out = Entry(); out.interp = 1; return; }
    out.fn = (BlockFn)(void*)(mem_.rx + used_);
    used_ += (e.size() + 15) & ~(size_t)15;
}
