#pragma once
#include "common/types.h"
#include "core/jit/exec_memory.h"
#include <memory>

class EECpu;
class EEBus;

// Block-based x86-64 recompiler for the Emotion Engine.
// Common integer / load-store / branch instructions are translated to native code;
// everything else calls the interpreter for that single instruction, so behaviour
// matches the interpreter exactly.
class EEJit {
public:
    EEJit(EECpu& cpu, EEBus& bus);
    ~EEJit();
    bool ok() const { return mem_.rx != nullptr; }
    int run(int budget);
    void invalidate_phys_page(u32 page);
    void flush();
    u64 blocks_compiled = 0;

private:
    using BlockFn = u32 (*)(EECpu*);
    struct Entry {
        BlockFn fn = nullptr;
        u8 interp = 0;  // >0: interpret this many instructions instead
    };
    Entry* entry(u32 pc);
    void compile(u32 pc, Entry& e);

    EECpu& cpu_;
    EEBus& bus_;
    ExecMemory mem_;
    size_t used_ = 0;
    std::unique_ptr<Entry*[]> pages_;  // one table per 4 KiB virtual page (1024 entries)
};
