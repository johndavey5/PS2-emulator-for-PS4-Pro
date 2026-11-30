#pragma once
#include "common/types.h"

// EE physical I/O space handler (implemented by System).
class Hardware {
public:
    virtual ~Hardware() = default;
    virtual u32 ee_read32(u32 paddr) = 0;
    virtual u64 ee_read64(u32 paddr) = 0;
    virtual u128 ee_read128(u32 paddr) = 0;
    virtual void ee_write(u32 paddr, u32 value, int size) = 0;
    virtual void ee_write64(u32 paddr, u64 value) = 0;
    virtual void ee_write128(u32 paddr, const u128& value) = 0;
};
