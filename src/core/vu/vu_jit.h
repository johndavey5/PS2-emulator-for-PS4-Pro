#pragma once
#include "common/types.h"
#include "core/jit/exec_memory.h"
#include <vector>

class VU;

// x86-64/SSE recompiler for VU micro-programs (used for VU1).
// Common FMAC (upper) and integer/load-store/branch (lower) instructions are translated
// to native code; the rest run through the interpreter one instruction pair at a time.
// MAC/status flags are computed exactly like the interpreter does.
class VuJit {
public:
    explicit VuJit(VU& vu);
    ~VuJit();
    bool ok() const { return mem_.rx != nullptr; }
    int run(int cycles);
    void mark_dirty(u32 byte_addr, u32 bytes);

private:
    using BlockFn = u32 (*)(VU*);
    struct Entry {
        BlockFn fn = nullptr;
        u16 len = 0;     // pairs covered
        u8 interp = 0;   // >0: interpret this many pairs instead
    };
    void compile(u32 pc, Entry& e);
    void apply_dirty();

    VU& vu_;
    ExecMemory mem_;
    size_t used_ = 0;
    std::vector<Entry> entries_;
    std::vector<u8> dirty_;
    bool any_dirty_ = false;
};
