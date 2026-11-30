#pragma once
#include <cstdint>
#include <cstddef>
#include <cstring>

using u8 = uint8_t;   using s8 = int8_t;
using u16 = uint16_t; using s16 = int16_t;
using u32 = uint32_t; using s32 = int32_t;
using u64 = uint64_t; using s64 = int64_t;

struct alignas(16) u128 {
    union {
        u64 d[2];
        u32 w[4];
        u16 h[8];
        u8  b[16];
        s64 sd[2];
        s32 sw[4];
        s16 sh[8];
        s8  sb[16];
    };
    u128() : d{0, 0} {}
    u128(u64 lo, u64 hi) : d{lo, hi} {}
};

#define FORCE_INLINE inline __attribute__((always_inline))
#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)
