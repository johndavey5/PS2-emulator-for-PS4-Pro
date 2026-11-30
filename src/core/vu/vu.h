#pragma once
#include "common/types.h"
#include <functional>
#include <memory>

// PS2 Vector Unit. VU0 runs either as COP2 ("macro mode", driven by EE
// instructions) or as a micro-program; VU1 only runs micro-programs and can
// kick GS packets straight to the GIF (PATH1).
class VU {
public:
    explicit VU(int index);
    void reset();

    // Micro-program control.
    void start(u32 addr);          // begin executing at TPC = addr (in 8-byte instruction units)
    bool running() const { return running_; }
    int run(int cycles);           // executes up to 'cycles' instruction pairs
    void force_break() { running_ = false; }

    // COP2 interface (VU0 only).
    void execute_macro(u32 op);
    u32 read_ctrl(int reg);
    void write_ctrl(int reg, u32 value);

    static u128 vf0_value() { u128 v; v.w[3] = 0x3F800000; return v; }

    u8* code() { return code_.get(); }
    u8* data() { return data_.get(); }
    u32 code_size() const { return code_size_; }
    u32 data_size() const { return data_size_; }

    // VU1 only: XGKICK sends a GIF packet starting at the given data address.
    std::function<void(u32 qw_addr)> on_xgkick;
    // VU0: CTC2 to CMSAR1 starts VU1.
    std::function<void(u32 addr)> on_start_vu1;
    // VU0: data accesses at 0x4000+ hit VU1 registers.
    VU* vu1_for_vu0 = nullptr;

    u128 vf[32];
    u16 vi[16] = {};
    u128 acc;
    float Q = 0, P = 0;
    u32 I = 0, R = 0x3F800000;
    u32 status = 0, mac = 0, clip = 0;
    u32 tpc = 0, cmsar = 0;
    u32 itop = 0, top = 0;  // VIF-provided

    const int index;

    // Recompiler (VU1)
    bool enable_jit(bool on);
    bool jit_enabled() const { return jit_ != nullptr; }
    // Must be called when micro memory changes (VIF MPG, EE writes) so stale code is dropped.
    void code_written(u32 byte_addr, u32 bytes);
    ~VU();
    static bool upper_sets_flags(u32 op);
    static bool upper_is_clip(u32 op);
    // Scratch used by generated code
    u128 jit_tmp;
    u32 jit_os = 0, jit_mxcsr_save = 0, jit_mxcsr = 0;

private:
    friend class VuJit;
    friend struct VuJitAccess;
    int run_impl(int cycles);
    int interp_run(int cycles);
    int jit_run(int cycles);
    bool in_interp_sequence() const { return ebit_delay_ != 0 || delay_ != 0 || branch_pending_; }
    void execute_macro_impl(u32 op);
    void exec_pair(u32 upper, u32 lower);
    void exec_upper(u32 op);
    void exec_lower(u32 op);
    bool exec_lower_special(u32 op, bool macro);  // shared by micro mode and COP2
    void store_result(int dest, int fd, const float* r, bool to_acc);
    float fmac(float a, float b);
    u128 load_qw(u32 addr);
    void store_qw(u32 addr, int dest, const u128& v);
    u16 load_vi(u32 addr);
    void store_vi(u32 addr, int dest, u16 v);

    std::unique_ptr<u8[]> code_, data_;
    u32 code_size_, data_size_;
    bool running_ = false;
    int ebit_delay_ = 0;       // countdown after E-bit
    bool branch_pending_ = false;
    u32 branch_target_ = 0;
    int delay_ = 0;
    class VuJit* jit_ = nullptr;
};

// Name used by the EE CPU for its COP2 coprocessor.
using VU0 = VU;
