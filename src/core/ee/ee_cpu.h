#pragma once
#include "common/types.h"
#include "core/memory.h"
#include <functional>

class VU;
class EEJit;

// Sony/Toshiba R5900 "Emotion Engine" core: MIPS III + 128-bit MMI, COP0, PS2 FPU (COP1).
class EECpu {
public:
    enum Exception : u32 {
        EXC_INT = 0, EXC_ADEL = 4, EXC_ADES = 5, EXC_SYSCALL = 8, EXC_BREAK = 9,
        EXC_RI = 10, EXC_CPU = 11, EXC_OVF = 12, EXC_TRAP = 13,
    };
    enum Cop0Reg {
        C0_INDEX = 0, C0_RANDOM = 1, C0_ENTRYLO0 = 2, C0_ENTRYLO1 = 3, C0_CONTEXT = 4, C0_PAGEMASK = 5,
        C0_WIRED = 6, C0_BADVADDR = 8, C0_COUNT = 9, C0_ENTRYHI = 10, C0_COMPARE = 11, C0_STATUS = 12,
        C0_CAUSE = 13, C0_EPC = 14, C0_PRID = 15, C0_CONFIG = 16, C0_BADPADDR = 23, C0_DEBUG = 24,
        C0_PERF = 25, C0_TAGLO = 28, C0_TAGHI = 29, C0_ERROREPC = 30,
    };

    explicit EECpu(EEBus& bus);
    void reset();
    // Runs for roughly 'cycles' EE cycles; returns cycles actually executed.
    int run(int cycles);
    void step();

    // Interrupt lines from INTC (INT0) and DMAC (INT1).
    void set_int0(bool level) { int0_ = level; }
    void set_int1(bool level) { int1_ = level; }
    // Condition flag for BC0F/BC0T (DMAC CPCOND0).
    std::function<bool()> cpcond0;
    // Called whenever the CPU reaches a given PC (used for fast-boot hooks).
    std::function<void(EECpu&)> on_pc_hook;
    u32 hook_pc = 0xFFFFFFFF;
    void attach_vu0(VU* vu0) { vu0_ = vu0; }

    // State (public for debugger / save states / HLE).
    u128 gpr[32];
    u128 hi, lo;
    u64 sa = 0;
    u32 pc = 0, next_pc = 0;
    u32 cop0[32] = {};
    union { float f; u32 u; } fpr[32];
    union { float f; u32 u; } acc;
    u32 fcr0 = 0x2E30, fcr31 = 0;
    u64 cycles = 0;

    void raise_exception(u32 code);
    // Enables the x86-64 recompiler (falls back to the interpreter if unavailable).
    bool enable_jit(bool on);
    bool jit_enabled() const { return jit_ != nullptr; }
    ~EECpu();
    void set_pc(u32 addr) { pc = addr; next_pc = addr + 4; branch_pending_ = false; }

private:
    friend class EEJit;
    friend struct EEJitAccess;
    void execute(u32 op);
    void op_special(u32 op);
    void op_regimm(u32 op);
    void op_cop0(u32 op);
    void op_cop1(u32 op);
    void op_cop2(u32 op);
    void op_mmi(u32 op);
    void op_mmi0(u32 op);
    void op_mmi1(u32 op);
    void op_mmi2(u32 op);
    void op_mmi3(u32 op);
    void check_interrupts();
    void unknown(u32 op);

    FORCE_INLINE void branch(bool cond, u32 target) {
        if (cond) next_pc = target;
        branch_pending_ = true;
    }
    FORCE_INLINE void branch_likely(bool cond, u32 target) {
        if (cond) {
            next_pc = target;
            branch_pending_ = true;
        } else {
            pc = next_pc;  // skip the delay slot
            next_pc += 4;
        }
    }
    FORCE_INLINE void set_gpr64(int r, u64 v) { if (r) gpr[r].d[0] = v; }
    FORCE_INLINE void set_gpr32s(int r, u32 v) { if (r) gpr[r].d[0] = (u64)(s64)(s32)v; }

    float fpu_mul(float a, float b);
    float fpu_add(float a, float b);
    float fpu_sub(float a, float b);
    float fpu_clamp_result(float r);

    EEBus& bus_;
    VU* vu0_ = nullptr;
    u32 cur_pc_ = 0;
    bool branch_pending_ = false;
    bool in_delay_ = false;
    bool int0_ = false, int1_ = false;
    EEJit* jit_ = nullptr;
};
