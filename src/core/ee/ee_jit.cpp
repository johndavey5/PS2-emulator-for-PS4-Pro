#include "ee_jit.h"
#include "ee_cpu.h"
#include "core/memory.h"
#include "core/jit/x64_emitter.h"
#include "common/log.h"

using namespace x64;

static constexpr size_t kCodeCacheSize = 64 * 1024 * 1024;
static constexpr int kMaxBlockInstrs = 96;
static const u32 kRamAliases[5] = {0x00000000u, 0x20000000u, 0x30000000u, 0x80000000u, 0xA0000000u};

EEJit::EEJit(EECpu& cpu, EEBus& bus) : cpu_(cpu), bus_(bus), pages_(new Entry*[1 << 20]()) {
    if (!mem_.allocate(kCodeCacheSize)) {
        LOGW("jit", "could not allocate executable memory; using the interpreter");
        return;
    }
    bus_.on_code_write = [this](u32 page) { invalidate_phys_page(page); };
}

EEJit::~EEJit() {
    for (u32 i = 0; i < (1u << 20); i++) delete[] pages_[i];
    mem_.release();
    bus_.on_code_write = nullptr;
}

void EEJit::flush() {
    for (u32 i = 0; i < (1u << 20); i++) { delete[] pages_[i]; pages_[i] = nullptr; }
    used_ = 0;
}

void EEJit::invalidate_phys_page(u32 page) {
    for (u32 base : kRamAliases) {
        u32 v = (base >> 12) + page;
        delete[] pages_[v];
        pages_[v] = nullptr;
    }
}

EEJit::Entry* EEJit::entry(u32 pc) {
    Entry*& page = pages_[pc >> 12];
    if (!page) page = new Entry[1024]();
    return &page[(pc & 0xFFF) >> 2];
}

// Executes one interpreted instruction on behalf of compiled code.
// Returns non-zero if control flow left the block (exception, ERET...).
static u32 jit_interp(EECpu* c, u32 op, u32 pc, u32 in_delay);

struct EEJitAccess {
    static u32 interp(EECpu* c, u32 op, u32 pc, u32 in_delay) {
        c->cur_pc_ = pc;
        c->in_delay_ = in_delay != 0;
        c->branch_pending_ = false;
        c->pc = pc + 4;
        c->next_pc = pc + 8;
        c->execute(op);
        return (c->pc != pc + 4 || c->branch_pending_) ? 1 : 0;
    }
};
static u32 jit_interp(EECpu* c, u32 op, u32 pc, u32 in_delay) { return EEJitAccess::interp(c, op, pc, in_delay); }

int EEJit::run(int budget) {
    int executed = 0;
    while (executed < budget) {
        if (UNLIKELY(cpu_.pc == cpu_.hook_pc) && cpu_.on_pc_hook) cpu_.on_pc_hook(cpu_);
        if (cpu_.branch_pending_) {  // finish a delay slot left by the interpreter
            cpu_.step();
            executed++;
            continue;
        }
        Entry* e = entry(cpu_.pc);
        if (!e->fn && !e->interp) {
            if (used_ + 64 * 1024 > mem_.size) flush(), e = entry(cpu_.pc);
            compile(cpu_.pc, *e);
        }
        if (e->fn) {
            executed += (int)e->fn(&cpu_);
        } else {
            for (int i = 0; i < e->interp; i++) cpu_.step();
            executed += e->interp;
        }
    }
    return executed;
}

// ---------------- Compiler ----------------
namespace {

bool is_branch(u32 op) {
    u32 opc = op >> 26;
    if (opc == 0 && ((op & 63) == 8 || (op & 63) == 9)) return true;  // JR/JALR
    if (opc == 1) { u32 rt = (op >> 16) & 31; return rt <= 3 || (rt >= 0x10 && rt <= 0x13); }
    if (opc >= 2 && opc <= 7) return true;
    if (opc >= 0x14 && opc <= 0x17) return true;
    return false;
}
// Coprocessor branches (BC0x/BC1x/BC2x) are left to the interpreter.
bool is_cop_branch(u32 op) {
    u32 opc = op >> 26;
    return (opc == 0x10 || opc == 0x11 || opc == 0x12) && ((op >> 21) & 31) == 8;
}

struct Ctx {
    Emitter& e;
    EEBus& bus;
    s32 gpr_off, hi_off, lo_off, pc_off, next_pc_off;
    s32 g(int r) const { return gpr_off + r * 16; }
};

void emit_exit(Ctx& c, u32 count, bool set_pc, u32 pc) {
    Emitter& e = c.e;
    if (set_pc) {
        e.mov32_store_imm(RBX, c.pc_off, pc);
        e.mov32_store_imm(RBX, c.next_pc_off, pc + 4);
    }
    e.mov32_imm(RAX, count);
    e.pop(R13);
    e.pop(R12);
    e.pop(RBX);
    e.ret();
}

void emit_exit_dynamic(Ctx& c, u32 count) {  // pc in R13
    Emitter& e = c.e;
    e.mov32_store(RBX, c.pc_off, R13);
    e.alu32_imm(ADD, R13, 4);
    e.mov32_store(RBX, c.next_pc_off, R13);
    e.mov32_imm(RAX, count);
    e.pop(R13);
    e.pop(R12);
    e.pop(RBX);
    e.ret();
}

void emit_fallback(Ctx& c, u32 op, u32 pc, bool in_delay, u32 count_if_exit) {
    Emitter& e = c.e;
    e.mov64_rr(RDI, RBX);
    e.mov32_imm(RSI, op);
    e.mov32_imm(RDX, pc);
    e.mov32_imm(RCX, in_delay ? 1 : 0);
    e.call((const void*)&jit_interp);
    e.test32(RAX, RAX);
    size_t ok = e.jcc(E);
    emit_exit(c, count_if_exit, false, 0);
    e.patch(ok);
}

// Computes the effective address into ESI and the host page pointer into RDX (may be null).
void emit_addr_and_page(Ctx& c, u32 op, bool write) {
    Emitter& e = c.e;
    int rs = (op >> 21) & 31;
    s32 imm = (s16)(op & 0xFFFF);
    e.mov32_load(RSI, RBX, c.g(rs));
    if (imm) e.alu32_imm(ADD, RSI, (u32)imm);
    e.mov32_rr(RAX, RSI);
    e.shift32_imm(SHR, RAX, 12);
    e.shift64_imm(SHL, RAX, 3);
    e.mov64_imm(RDX, (u64)(uintptr_t)(write ? c.bus.write_pages() : c.bus.read_pages()));
    e.alu64_rr(ADD, RDX, RAX);
    e.mov64_load(RDX, RDX, 0);
}

void emit_load(Ctx& c, u32 op, int bytes, bool sign) {
    Emitter& e = c.e;
    int rt = (op >> 16) & 31;
    emit_addr_and_page(c, op, false);
    e.test64(RDX, RDX);
    size_t slow = e.jcc(E);
    e.mov32_rr(RAX, RSI);
    e.alu32_imm(AND, RAX, 0xFFF);
    e.load_bi(RAX, RDX, RAX, bytes, sign);
    size_t done = e.jmp();
    e.patch(slow);
    e.mov64_imm(RDI, (u64)(uintptr_t)&c.bus);
    static const void* fns[9] = {nullptr, (void*)&EEBus::jit_read8, (void*)&EEBus::jit_read16, nullptr,
                                 (void*)&EEBus::jit_read32, nullptr, nullptr, nullptr, (void*)&EEBus::jit_read64};
    e.call(fns[bytes]);
    if (sign && bytes < 8) {
        e.shift64_imm(SHL, RAX, (u8)(64 - bytes * 8));
        e.shift64_imm(SAR, RAX, (u8)(64 - bytes * 8));
    }
    e.patch(done);
    if (rt) e.mov64_store(RBX, c.g(rt), RAX);
}

void emit_store(Ctx& c, u32 op, int bytes) {
    Emitter& e = c.e;
    int rt = (op >> 16) & 31;
    e.mov64_load(R8, RBX, c.g(rt));
    emit_addr_and_page(c, op, true);
    e.test64(RDX, RDX);
    size_t slow = e.jcc(E);
    e.mov32_rr(RAX, RSI);
    e.alu32_imm(AND, RAX, 0xFFF);
    e.store_bi(RDX, RAX, R8, bytes);
    size_t done = e.jmp();
    e.patch(slow);
    e.mov64_imm(RDI, (u64)(uintptr_t)&c.bus);
    e.mov64_rr(RDX, R8);
    static const void* fns[9] = {nullptr, (void*)&EEBus::jit_write8, (void*)&EEBus::jit_write16, nullptr,
                                 (void*)&EEBus::jit_write32, nullptr, nullptr, nullptr, (void*)&EEBus::jit_write64};
    e.call(fns[bytes]);
    e.patch(done);
}

// Returns false if the instruction has no native translation.
bool emit_native(Ctx& c, u32 op) {
    Emitter& e = c.e;
    int rs = (op >> 21) & 31, rt = (op >> 16) & 31, rd = (op >> 11) & 31, sa = (op >> 6) & 31;
    s32 imm = (s16)(op & 0xFFFF);
    u32 uimm = op & 0xFFFF;
    auto store32s = [&](int r) { if (r) { e.movsxd(RAX, RAX); e.mov64_store(RBX, c.g(r), RAX); } };
    auto store64 = [&](int r) { if (r) e.mov64_store(RBX, c.g(r), RAX); };

    switch (op >> 26) {
        case 0x00:
            switch (op & 63) {
                case 0x00: if (!rd) return true; e.mov32_load(RAX, RBX, c.g(rt)); if (sa) e.shift32_imm(SHL, RAX, (u8)sa); store32s(rd); return true;
                case 0x02: if (!rd) return true; e.mov32_load(RAX, RBX, c.g(rt)); if (sa) e.shift32_imm(SHR, RAX, (u8)sa); store32s(rd); return true;
                case 0x03: if (!rd) return true; e.mov32_load(RAX, RBX, c.g(rt)); if (sa) e.shift32_imm(SAR, RAX, (u8)sa); store32s(rd); return true;
                case 0x04: case 0x06: case 0x07: {
                    if (!rd) return true;
                    e.mov32_load(RCX, RBX, c.g(rs));
                    e.mov32_load(RAX, RBX, c.g(rt));
                    e.shift32_cl((op & 63) == 4 ? SHL : ((op & 63) == 6 ? SHR : SAR), RAX);
                    store32s(rd);
                    return true;
                }
                case 0x0A: case 0x0B: {  // MOVZ / MOVN
                    if (!rd) return true;
                    e.mov64_load(RAX, RBX, c.g(rt));
                    e.test64(RAX, RAX);
                    size_t skip = e.jcc((op & 63) == 0x0A ? NE : E);
                    e.mov64_load(RAX, RBX, c.g(rs));
                    e.mov64_store(RBX, c.g(rd), RAX);
                    e.patch(skip);
                    return true;
                }
                case 0x0F: return true;  // SYNC
                case 0x10: if (rd) { e.mov64_load(RAX, RBX, c.hi_off); store64(rd); } return true;
                case 0x11: e.mov64_load(RAX, RBX, c.g(rs)); e.mov64_store(RBX, c.hi_off, RAX); return true;
                case 0x12: if (rd) { e.mov64_load(RAX, RBX, c.lo_off); store64(rd); } return true;
                case 0x13: e.mov64_load(RAX, RBX, c.g(rs)); e.mov64_store(RBX, c.lo_off, RAX); return true;
                case 0x14: case 0x16: case 0x17: {
                    if (!rd) return true;
                    e.mov32_load(RCX, RBX, c.g(rs));
                    e.mov64_load(RAX, RBX, c.g(rt));
                    e.shift64_cl((op & 63) == 0x14 ? SHL : ((op & 63) == 0x16 ? SHR : SAR), RAX);
                    store64(rd);
                    return true;
                }
                case 0x21: case 0x23: {  // ADDU / SUBU
                    if (!rd) return true;
                    e.mov32_load(RAX, RBX, c.g(rs));
                    e.mov32_load(RCX, RBX, c.g(rt));
                    e.alu32_rr((op & 63) == 0x21 ? ADD : SUB, RAX, RCX);
                    store32s(rd);
                    return true;
                }
                case 0x24: case 0x25: case 0x26: case 0x27: case 0x2D: case 0x2F: {
                    if (!rd) return true;
                    e.mov64_load(RAX, RBX, c.g(rs));
                    e.mov64_load(RCX, RBX, c.g(rt));
                    switch (op & 63) {
                        case 0x24: e.alu64_rr(AND, RAX, RCX); break;
                        case 0x25: e.alu64_rr(OR, RAX, RCX); break;
                        case 0x26: e.alu64_rr(XOR, RAX, RCX); break;
                        case 0x27: e.alu64_rr(OR, RAX, RCX); e.not64(RAX); break;
                        case 0x2D: e.alu64_rr(ADD, RAX, RCX); break;
                        case 0x2F: e.alu64_rr(SUB, RAX, RCX); break;
                    }
                    store64(rd);
                    return true;
                }
                case 0x2A: case 0x2B: {  // SLT / SLTU
                    if (!rd) return true;
                    e.mov64_load(RAX, RBX, c.g(rs));
                    e.alu64_mem(CMP, RAX, RBX, c.g(rt));
                    e.setcc((op & 63) == 0x2A ? L : B, RAX);
                    e.movzx8(RAX, RAX);
                    store64(rd);
                    return true;
                }
                case 0x38: case 0x3A: case 0x3B: case 0x3C: case 0x3E: case 0x3F: {
                    if (!rd) return true;
                    e.mov64_load(RAX, RBX, c.g(rt));
                    u32 f = op & 63;
                    u8 n = (u8)(sa + (f >= 0x3C ? 32 : 0));
                    Shift s = (f == 0x38 || f == 0x3C) ? SHL : ((f == 0x3A || f == 0x3E) ? SHR : SAR);
                    if (n) e.shift64_imm(s, RAX, n);
                    store64(rd);
                    return true;
                }
            }
            return false;
        case 0x09: if (!rt) return true; e.mov32_load(RAX, RBX, c.g(rs)); if (imm) e.alu32_imm(ADD, RAX, (u32)imm); store32s(rt); return true;
        case 0x0A: case 0x0B:
            if (!rt) return true;
            e.mov64_load(RAX, RBX, c.g(rs));
            e.alu64_imm(CMP, RAX, imm);
            e.setcc((op >> 26) == 0x0A ? L : B, RAX);
            e.movzx8(RAX, RAX);
            store64(rt);
            return true;
        case 0x0C: case 0x0D: case 0x0E:
            if (!rt) return true;
            e.mov64_load(RAX, RBX, c.g(rs));
            e.alu64_imm((op >> 26) == 0x0C ? AND : ((op >> 26) == 0x0D ? OR : XOR), RAX, (s32)uimm);
            store64(rt);
            return true;
        case 0x0F: if (!rt) return true; e.mov64_imm(RAX, (u64)(s64)(s32)(uimm << 16)); store64(rt); return true;
        case 0x19: if (!rt) return true; e.mov64_load(RAX, RBX, c.g(rs)); if (imm) e.alu64_imm(ADD, RAX, imm); store64(rt); return true;
        case 0x20: emit_load(c, op, 1, true); return true;
        case 0x21: emit_load(c, op, 2, true); return true;
        case 0x23: emit_load(c, op, 4, true); return true;
        case 0x24: emit_load(c, op, 1, false); return true;
        case 0x25: emit_load(c, op, 2, false); return true;
        case 0x27: emit_load(c, op, 4, false); return true;
        case 0x37: emit_load(c, op, 8, false); return true;
        case 0x28: emit_store(c, op, 1); return true;
        case 0x29: emit_store(c, op, 2); return true;
        case 0x2B: emit_store(c, op, 4); return true;
        case 0x3F: emit_store(c, op, 8); return true;
        case 0x2F: case 0x33: return true;  // CACHE / PREF
    }
    return false;
}

void emit_instr(Ctx& c, u32 op, u32 pc, bool in_delay, u32 count_if_exit) {
    // Loads/stores can fault on misalignment in the interpreter; keep those exact.
    if (!emit_native(c, op)) emit_fallback(c, op, pc, in_delay, count_if_exit);
}

}  // namespace

void EEJit::compile(u32 pc, Entry& entry_out) {
    u32 phys = EEBus::virt_to_phys(pc);
    bool in_ram = phys < EEBus::kRamSize;
    bool in_bios = phys >= 0x1FC00000 && phys < 0x20000000;
    bool mapped = bus_.read_pages()[pc >> 12] != nullptr;
    if ((!in_ram && !in_bios) || !mapped || (pc & 3)) { entry_out.interp = 1; return; }
    if (in_ram) bus_.protect_code_page(phys >> 12);

    Emitter e(mem_.rw + used_, mem_.size - used_);
    Ctx c{e, bus_, 0, 0, 0, 0, 0};
    c.gpr_off = (s32)((u8*)&cpu_.gpr[0] - (u8*)&cpu_);
    c.hi_off = (s32)((u8*)&cpu_.hi - (u8*)&cpu_);
    c.lo_off = (s32)((u8*)&cpu_.lo - (u8*)&cpu_);
    c.pc_off = (s32)((u8*)&cpu_.pc - (u8*)&cpu_);
    c.next_pc_off = (s32)((u8*)&cpu_.next_pc - (u8*)&cpu_);

    e.push(RBX);
    e.push(R12);
    e.push(R13);
    e.mov64_rr(RBX, RDI);

    u32 page_end = (pc & ~0xFFFu) + 0x1000;
    u32 addr = pc;
    u32 n = 0;
    bool ended = false;
    while (!ended) {
        u32 op = bus_.read<u32>(addr);
        if (is_cop_branch(op) || (is_branch(op) && (addr + 4 >= page_end || is_branch(bus_.read<u32>(addr + 4)) ||
                                                     is_cop_branch(bus_.read<u32>(addr + 4))))) {
            if (n == 0) { entry_out.interp = 2; return; }
            emit_exit(c, n, true, addr);
            break;
        }
        if (is_branch(op)) {
            u32 opc = op >> 26;
            int rs = (op >> 21) & 31, rt = (op >> 16) & 31, rd = (op >> 11) & 31;
            s32 imm = (s16)(op & 0xFFFF);
            u32 target = addr + 4 + (u32)(imm << 2);
            u32 delay_op = bus_.read<u32>(addr + 4);
            bool likely = false, dynamic = false, always = false;
            Cond cc = E;
            // Evaluate the condition into R12 (1 = taken) before the delay slot runs.
            switch (opc) {
                case 0x00:  // JR / JALR
                    dynamic = true;
                    always = true;
                    e.mov32_load(R13, RBX, c.g(rs));
                    if ((op & 63) == 9 && rd) { e.mov32_imm(RAX, addr + 8); e.mov64_store(RBX, c.g(rd), RAX); }
                    break;
                case 0x02: case 0x03:
                    always = true;
                    target = ((addr + 4) & 0xF0000000) | ((op & 0x3FFFFFF) << 2);
                    if (opc == 3) { e.mov32_imm(RAX, addr + 8); e.mov64_store(RBX, c.g(31), RAX); }
                    break;
                case 0x04: case 0x05: case 0x14: case 0x15:
                    likely = opc >= 0x14;
                    e.mov64_load(RAX, RBX, c.g(rs));
                    e.alu64_mem(CMP, RAX, RBX, c.g(rt));
                    cc = ((opc & 1) == 0) ? E : NE;
                    break;
                case 0x06: case 0x07: case 0x16: case 0x17:
                    likely = opc >= 0x16;
                    e.cmp64_mem_imm8(RBX, c.g(rs), 0);
                    cc = ((opc & 1) == 0) ? LE : G;
                    break;
                case 0x01: {
                    likely = (rt & 2) != 0;
                    if (rt & 0x10) { e.mov32_imm(RAX, addr + 8); e.mov64_store(RBX, c.g(31), RAX); }
                    e.cmp64_mem_imm8(RBX, c.g(rs), 0);
                    cc = (rt & 1) ? GE : L;
                    break;
                }
            }
            if (!always) {
                e.setcc(cc, RAX);
                e.movzx8(R12, RAX);
            }
            if (likely) {
                e.test32(R12, R12);
                size_t not_taken = e.jcc(E);
                emit_instr(c, delay_op, addr + 4, true, n + 2);
                emit_exit(c, n + 2, true, target);
                e.patch(not_taken);
                emit_exit(c, n + 1, true, addr + 8);
            } else {
                emit_instr(c, delay_op, addr + 4, true, n + 2);
                if (dynamic) {
                    emit_exit_dynamic(c, n + 2);
                } else if (always) {
                    emit_exit(c, n + 2, true, target);
                } else {
                    e.test32(R12, R12);
                    size_t not_taken = e.jcc(E);
                    emit_exit(c, n + 2, true, target);
                    e.patch(not_taken);
                    emit_exit(c, n + 2, true, addr + 8);
                }
            }
            ended = true;
            break;
        }
        emit_instr(c, op, addr, false, n + 1);
        n++;
        addr += 4;
        if (n >= kMaxBlockInstrs || addr >= page_end) {
            emit_exit(c, n, true, addr);
            ended = true;
        }
        if (e.overflow()) { flush(); entry_out.interp = 1; return; }
    }
    if (e.overflow()) { flush(); entry_out.interp = 1; return; }
    entry_out.fn = (BlockFn)(void*)(mem_.rx + used_);
    used_ += (e.size() + 15) & ~(size_t)15;
    blocks_compiled++;
}
