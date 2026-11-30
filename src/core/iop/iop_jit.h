#pragma once
#include "common/types.h"
#include "core/jit/exec_memory.h"

class IopCpu;
class Iop;

// Block-based x86-64 recompiler for the IOP (MIPS R3000A).
// Load delay slots: a load's result is committed immediately. When the following
// instruction touches the loaded register (the only case where that differs from the
// hardware), the load and its successor are run by the interpreter instead.
class IopJit {
public:
    IopJit(IopCpu& cpu, Iop& iop);
    ~IopJit();
    bool ok() const { return mem_.rx != nullptr; }
    int run(int budget);
    void invalidate_page(u32 ram_page);  // 4 KiB page index within IOP RAM
    void flush();

private:
    using BlockFn = u32 (*)(IopCpu*);
    struct Entry {
        BlockFn fn = nullptr;
        u8 interp = 0;
    };
    Entry* entry(u32 pc);
    void compile(u32 pc, Entry& e);

    IopCpu& cpu_;
    Iop& iop_;
    ExecMemory mem_;
    size_t used_ = 0;
    // RAM (2 MiB) and BIOS (4 MiB) block tables, indexed by word address.
    Entry* ram_entries_ = nullptr;
    Entry* bios_entries_ = nullptr;
};
