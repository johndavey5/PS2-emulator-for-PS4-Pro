#pragma once
#include "common/types.h"

// Executable memory for generated code. On PS4 the writable and executable views
// are different mappings of the same JIT shared memory; on desktop they are the same.
struct ExecMemory {
    u8* rw = nullptr;  // where the emitter writes
    u8* rx = nullptr;  // where the CPU executes
    size_t size = 0;
    bool allocate(size_t bytes);
    void release();
};
