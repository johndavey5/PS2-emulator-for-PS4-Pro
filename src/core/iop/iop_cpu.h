#pragma once
#include "common/types.h"
#include <functional>

class IopJit;
class Iop;

class IopBus {
public:
    virtual ~IopBus() = default;
    virtual u32 read32(u32 addr) = 0;
    virtual u16 read16(u32 addr) = 0;
    virtual u8 read8(u32 addr) = 0;
    virtual void write32(u32 addr, u32 v) = 0;
    virtual void write16(u32 addr, u16 v) = 0;
    virtual void write8(u32 addr, u8 v) = 0;
};

// MIPS R3000A core of the I/O processor (36.864 MHz).
class IopCpu {
public:
    explicit IopCpu(IopBus& bus) : bus_(bus) { reset(); }
    void reset();
    int run(int cycles);
    void set_irq(bool level) { irq_ = level; }
    void raise_exception(u32 code);
    void set_pc(u32 a) { pc = a; next_pc = a + 4; branch_pending_ = false; }
    // Enables the x86-64 recompiler (needs the owning Iop for fast RAM access).
    bool enable_jit(Iop* owner, bool on);
    bool jit_enabled() const { return jit_ != nullptr; }
    ~IopCpu();

    std::function<void(IopCpu&)> on_pc_hook;
    u32 hook_pc = 0xFFFFFFFF;

    u32 gpr[32] = {};
    u32 hi = 0, lo = 0;
    u32 pc = 0, next_pc = 0;
    u32 cop0[32] = {};
    u64 cycles = 0;

private:
    friend class IopJit;
    friend struct IopJitAccess;
    void step();
    void execute(u32 op);
    void branch(bool cond, u32 target) {
        if (cond) next_pc = target;
        branch_pending_ = true;
    }
    void set_reg(int r, u32 v) {
        if (r) gpr[r] = v;
        if (load_reg_ == r) load_reg_ = 0;  // a later write cancels the pending load
    }
    void schedule_load(int r, u32 v) {
        if (load_reg_ && load_reg_ != r) gpr[load_reg_] = load_val_;
        next_load_reg_ = r;
        next_load_val_ = v;
    }

    IopBus& bus_;
    u32 cur_pc_ = 0;
    bool branch_pending_ = false, in_delay_ = false;
    bool irq_ = false;
    int load_reg_ = 0, next_load_reg_ = 0;
    u32 load_val_ = 0, next_load_val_ = 0;
    IopJit* jit_ = nullptr;
};
