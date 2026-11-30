// R5900 MultiMedia Instructions: 128-bit packed integer SIMD.
#include "ee_cpu.h"
#include "common/log.h"
#include <algorithm>
#include <limits>
#include <cstdlib>

#define RS ((op >> 21) & 31)
#define RT ((op >> 16) & 31)
#define RD ((op >> 11) & 31)
#define SA ((op >> 6) & 31)

static FORCE_INLINE u64 sext32(u32 v) { return (u64)(s64)(s32)v; }
template <typename T, typename W> static FORCE_INLINE T sat(W v) {
    if (v > (W)std::numeric_limits<T>::max()) return std::numeric_limits<T>::max();
    if (v < (W)std::numeric_limits<T>::min()) return std::numeric_limits<T>::min();
    return (T)v;
}

#define DEST(r) u128 r; const u128 s = gpr[RS], t = gpr[RT]; (void)s; (void)t
#define COMMIT(r) if (RD) gpr[RD] = r

void EECpu::op_mmi(u32 op) {
    switch (op & 63) {
        case 0x00: case 0x01: case 0x20: case 0x21: {  // MADD, MADDU, MADD1, MADDU1
            bool pipe1 = (op & 0x20) != 0;
            int i = pipe1 ? 1 : 0;
            u64 accv = ((u64)hi.w[i * 2] << 32) | lo.w[i * 2];
            u64 r;
            if (op & 1) r = accv + (u64)gpr[RS].w[0] * gpr[RT].w[0];
            else r = (u64)((s64)accv + (s64)(s32)gpr[RS].w[0] * (s32)gpr[RT].w[0]);
            lo.d[i] = sext32((u32)r);
            hi.d[i] = sext32((u32)(r >> 32));
            set_gpr64(RD, lo.d[i]);
            break;
        }
        case 0x04: {  // PLZCW
            if (!RD) break;
            for (int i = 0; i < 2; i++) {
                u32 v = gpr[RS].w[i];
                if (v & 0x80000000) v = ~v;
                gpr[RD].w[i] = v == 0 ? 31 : (u32)(__builtin_clz(v) - 1);
            }
            break;
        }
        case 0x08: op_mmi0(op); break;
        case 0x09: op_mmi2(op); break;
        case 0x10: set_gpr64(RD, hi.d[1]); break;
        case 0x11: hi.d[1] = gpr[RS].d[0]; break;
        case 0x12: set_gpr64(RD, lo.d[1]); break;
        case 0x13: lo.d[1] = gpr[RS].d[0]; break;
        case 0x18: {  // MULT1
            s64 p = (s64)(s32)gpr[RS].w[0] * (s32)gpr[RT].w[0];
            lo.d[1] = sext32((u32)p);
            hi.d[1] = sext32((u32)(p >> 32));
            set_gpr64(RD, lo.d[1]);
            break;
        }
        case 0x19: {
            u64 p = (u64)gpr[RS].w[0] * gpr[RT].w[0];
            lo.d[1] = sext32((u32)p);
            hi.d[1] = sext32((u32)(p >> 32));
            set_gpr64(RD, lo.d[1]);
            break;
        }
        case 0x1A: {  // DIV1
            s32 n = (s32)gpr[RS].w[0], d = (s32)gpr[RT].w[0];
            if (d == 0) { lo.d[1] = sext32(n >= 0 ? 0xFFFFFFFF : 1); hi.d[1] = sext32((u32)n); }
            else if (n == INT32_MIN && d == -1) { lo.d[1] = sext32(0x80000000); hi.d[1] = 0; }
            else { lo.d[1] = sext32((u32)(n / d)); hi.d[1] = sext32((u32)(n % d)); }
            break;
        }
        case 0x1B: {
            u32 n = gpr[RS].w[0], d = gpr[RT].w[0];
            if (d == 0) { lo.d[1] = sext32(0xFFFFFFFF); hi.d[1] = sext32(n); }
            else { lo.d[1] = sext32(n / d); hi.d[1] = sext32(n % d); }
            break;
        }
        case 0x28: op_mmi1(op); break;
        case 0x29: op_mmi3(op); break;
        case 0x30: {  // PMFHL
            DEST(r);
            switch (SA) {
                case 0: r.w[0] = lo.w[0]; r.w[1] = hi.w[0]; r.w[2] = lo.w[2]; r.w[3] = hi.w[2]; break;
                case 1: r.w[0] = lo.w[1]; r.w[1] = hi.w[1]; r.w[2] = lo.w[3]; r.w[3] = hi.w[3]; break;
                case 2:
                    for (int i = 0; i < 2; i++) {
                        s64 v = (s64)(((u64)hi.w[i * 2] << 32) | lo.w[i * 2]);
                        r.d[i] = (u64)(s64)sat<s32>(v);
                    }
                    break;
                case 3:
                    r.h[0] = lo.h[0]; r.h[1] = lo.h[2]; r.h[2] = hi.h[0]; r.h[3] = hi.h[2];
                    r.h[4] = lo.h[4]; r.h[5] = lo.h[6]; r.h[6] = hi.h[4]; r.h[7] = hi.h[6];
                    break;
                case 4:
                    r.sh[0] = sat<s16>(lo.sw[0]); r.sh[1] = sat<s16>(lo.sw[1]);
                    r.sh[2] = sat<s16>(hi.sw[0]); r.sh[3] = sat<s16>(hi.sw[1]);
                    r.sh[4] = sat<s16>(lo.sw[2]); r.sh[5] = sat<s16>(lo.sw[3]);
                    r.sh[6] = sat<s16>(hi.sw[2]); r.sh[7] = sat<s16>(hi.sw[3]);
                    break;
                default: unknown(op); return;
            }
            COMMIT(r);
            break;
        }
        case 0x31:  // PMTHL.LW
            lo.w[0] = gpr[RS].w[0]; hi.w[0] = gpr[RS].w[1];
            lo.w[2] = gpr[RS].w[2]; hi.w[2] = gpr[RS].w[3];
            break;
        case 0x34: { DEST(r); for (int i = 0; i < 8; i++) r.h[i] = t.h[i] << (SA & 15); COMMIT(r); break; }
        case 0x36: { DEST(r); for (int i = 0; i < 8; i++) r.h[i] = t.h[i] >> (SA & 15); COMMIT(r); break; }
        case 0x37: { DEST(r); for (int i = 0; i < 8; i++) r.sh[i] = t.sh[i] >> (SA & 15); COMMIT(r); break; }
        case 0x3C: { DEST(r); for (int i = 0; i < 4; i++) r.w[i] = t.w[i] << SA; COMMIT(r); break; }
        case 0x3E: { DEST(r); for (int i = 0; i < 4; i++) r.w[i] = t.w[i] >> SA; COMMIT(r); break; }
        case 0x3F: { DEST(r); for (int i = 0; i < 4; i++) r.sw[i] = t.sw[i] >> SA; COMMIT(r); break; }
        default: unknown(op); break;
    }
}

void EECpu::op_mmi0(u32 op) {
    DEST(r);
    switch (SA) {
        case 0x00: for (int i = 0; i < 4; i++) r.w[i] = s.w[i] + t.w[i]; break;
        case 0x01: for (int i = 0; i < 4; i++) r.w[i] = s.w[i] - t.w[i]; break;
        case 0x02: for (int i = 0; i < 4; i++) r.w[i] = s.sw[i] > t.sw[i] ? 0xFFFFFFFF : 0; break;
        case 0x03: for (int i = 0; i < 4; i++) r.sw[i] = std::max(s.sw[i], t.sw[i]); break;
        case 0x04: for (int i = 0; i < 8; i++) r.h[i] = s.h[i] + t.h[i]; break;
        case 0x05: for (int i = 0; i < 8; i++) r.h[i] = s.h[i] - t.h[i]; break;
        case 0x06: for (int i = 0; i < 8; i++) r.h[i] = s.sh[i] > t.sh[i] ? 0xFFFF : 0; break;
        case 0x07: for (int i = 0; i < 8; i++) r.sh[i] = std::max(s.sh[i], t.sh[i]); break;
        case 0x08: for (int i = 0; i < 16; i++) r.b[i] = s.b[i] + t.b[i]; break;
        case 0x09: for (int i = 0; i < 16; i++) r.b[i] = s.b[i] - t.b[i]; break;
        case 0x0A: for (int i = 0; i < 16; i++) r.b[i] = s.sb[i] > t.sb[i] ? 0xFF : 0; break;
        case 0x10: for (int i = 0; i < 4; i++) r.sw[i] = sat<s32>((s64)s.sw[i] + t.sw[i]); break;
        case 0x11: for (int i = 0; i < 4; i++) r.sw[i] = sat<s32>((s64)s.sw[i] - t.sw[i]); break;
        case 0x12: r.w[0] = t.w[0]; r.w[1] = s.w[0]; r.w[2] = t.w[1]; r.w[3] = s.w[1]; break;
        case 0x13: r.w[0] = t.w[0]; r.w[1] = t.w[2]; r.w[2] = s.w[0]; r.w[3] = s.w[2]; break;
        case 0x14: for (int i = 0; i < 8; i++) r.sh[i] = sat<s16>((s32)s.sh[i] + t.sh[i]); break;
        case 0x15: for (int i = 0; i < 8; i++) r.sh[i] = sat<s16>((s32)s.sh[i] - t.sh[i]); break;
        case 0x16: for (int i = 0; i < 4; i++) { r.h[i * 2] = t.h[i]; r.h[i * 2 + 1] = s.h[i]; } break;
        case 0x17: for (int i = 0; i < 4; i++) { r.h[i] = t.h[i * 2]; r.h[i + 4] = s.h[i * 2]; } break;
        case 0x18: for (int i = 0; i < 16; i++) r.sb[i] = sat<s8>((s32)s.sb[i] + t.sb[i]); break;
        case 0x19: for (int i = 0; i < 16; i++) r.sb[i] = sat<s8>((s32)s.sb[i] - t.sb[i]); break;
        case 0x1A: for (int i = 0; i < 8; i++) { r.b[i * 2] = t.b[i]; r.b[i * 2 + 1] = s.b[i]; } break;
        case 0x1B: for (int i = 0; i < 8; i++) { r.b[i] = t.b[i * 2]; r.b[i + 8] = s.b[i * 2]; } break;
        case 0x1E:  // PEXT5
            for (int i = 0; i < 4; i++) {
                u32 x = t.w[i];
                r.w[i] = ((x & 0x1F) << 3) | (((x >> 5) & 0x1F) << 11) | (((x >> 10) & 0x1F) << 19) |
                         (((x >> 15) & 1) << 31);
            }
            break;
        case 0x1F:  // PPAC5
            for (int i = 0; i < 4; i++) {
                u32 x = t.w[i];
                r.w[i] = ((x >> 3) & 0x1F) | (((x >> 11) & 0x1F) << 5) | (((x >> 19) & 0x1F) << 10) |
                         (((x >> 31) & 1) << 15);
            }
            break;
        default: unknown(op); return;
    }
    COMMIT(r);
}

void EECpu::op_mmi1(u32 op) {
    DEST(r);
    switch (SA) {
        case 0x01: for (int i = 0; i < 4; i++) r.w[i] = t.sw[i] == INT32_MIN ? 0x7FFFFFFF : (u32)std::abs(t.sw[i]); break;
        case 0x02: for (int i = 0; i < 4; i++) r.w[i] = s.w[i] == t.w[i] ? 0xFFFFFFFF : 0; break;
        case 0x03: for (int i = 0; i < 4; i++) r.sw[i] = std::min(s.sw[i], t.sw[i]); break;
        case 0x04:
            for (int i = 0; i < 4; i++) r.h[i] = s.h[i] - t.h[i];
            for (int i = 4; i < 8; i++) r.h[i] = s.h[i] + t.h[i];
            break;
        case 0x05: for (int i = 0; i < 8; i++) r.h[i] = t.sh[i] == INT16_MIN ? 0x7FFF : (u16)std::abs(t.sh[i]); break;
        case 0x06: for (int i = 0; i < 8; i++) r.h[i] = s.h[i] == t.h[i] ? 0xFFFF : 0; break;
        case 0x07: for (int i = 0; i < 8; i++) r.sh[i] = std::min(s.sh[i], t.sh[i]); break;
        case 0x0A: for (int i = 0; i < 16; i++) r.b[i] = s.b[i] == t.b[i] ? 0xFF : 0; break;
        case 0x10: for (int i = 0; i < 4; i++) r.w[i] = (u32)std::min<u64>((u64)s.w[i] + t.w[i], 0xFFFFFFFF); break;
        case 0x11: for (int i = 0; i < 4; i++) r.w[i] = s.w[i] > t.w[i] ? s.w[i] - t.w[i] : 0; break;
        case 0x12: r.w[0] = t.w[2]; r.w[1] = s.w[2]; r.w[2] = t.w[3]; r.w[3] = s.w[3]; break;
        case 0x14: for (int i = 0; i < 8; i++) r.h[i] = (u16)std::min<u32>((u32)s.h[i] + t.h[i], 0xFFFF); break;
        case 0x15: for (int i = 0; i < 8; i++) r.h[i] = s.h[i] > t.h[i] ? s.h[i] - t.h[i] : 0; break;
        case 0x16: for (int i = 0; i < 4; i++) { r.h[i * 2] = t.h[i + 4]; r.h[i * 2 + 1] = s.h[i + 4]; } break;
        case 0x18: for (int i = 0; i < 16; i++) r.b[i] = (u8)std::min<u32>((u32)s.b[i] + t.b[i], 0xFF); break;
        case 0x19: for (int i = 0; i < 16; i++) r.b[i] = s.b[i] > t.b[i] ? s.b[i] - t.b[i] : 0; break;
        case 0x1A: for (int i = 0; i < 8; i++) { r.b[i * 2] = t.b[i + 8]; r.b[i * 2 + 1] = s.b[i + 8]; } break;
        case 0x1B: {  // QFSRV: funnel shift (rs:rt) right by SA bytes
            u32 bytes = (u32)sa & 15;
            u8 tmp[32];
            std::memcpy(tmp, t.b, 16);
            std::memcpy(tmp + 16, s.b, 16);
            std::memcpy(r.b, tmp + bytes, 16);
            break;
        }
        default: unknown(op); return;
    }
    COMMIT(r);
}

void EECpu::op_mmi2(u32 op) {
    DEST(r);
    switch (SA) {
        case 0x00: case 0x04: {  // PMADDW / PMSUBW
            for (int i = 0; i < 2; i++) {
                s64 a = (s64)(((u64)hi.w[i * 2] << 32) | lo.w[i * 2]);
                s64 p = (s64)s.sw[i * 2] * t.sw[i * 2];
                s64 v = SA == 0 ? a + p : a - p;
                lo.d[i] = sext32((u32)v);
                hi.d[i] = sext32((u32)((u64)v >> 32));
                r.d[i] = (u64)v;
            }
            break;
        }
        case 0x02: for (int i = 0; i < 2; i++) r.d[i] = sext32(t.w[i * 2] << (s.w[i * 2] & 31)); break;
        case 0x03: for (int i = 0; i < 2; i++) r.d[i] = sext32(t.w[i * 2] >> (s.w[i * 2] & 31)); break;
        case 0x08: r = hi; break;
        case 0x09: r = lo; break;
        case 0x0A: for (int i = 0; i < 4; i++) { r.h[i * 2] = t.h[i]; r.h[i * 2 + 1] = s.h[i + 4]; } break;
        case 0x0C:
            for (int i = 0; i < 2; i++) {
                s64 p = (s64)s.sw[i * 2] * t.sw[i * 2];
                lo.d[i] = sext32((u32)p);
                hi.d[i] = sext32((u32)((u64)p >> 32));
                r.d[i] = (u64)p;
            }
            break;
        case 0x0D:  // PDIVW
            for (int i = 0; i < 2; i++) {
                s32 n = s.sw[i * 2], d = t.sw[i * 2];
                if (d == 0) { lo.d[i] = sext32(n >= 0 ? 0xFFFFFFFF : 1); hi.d[i] = sext32((u32)n); }
                else if (n == INT32_MIN && d == -1) { lo.d[i] = sext32(0x80000000); hi.d[i] = 0; }
                else { lo.d[i] = sext32((u32)(n / d)); hi.d[i] = sext32((u32)(n % d)); }
            }
            return;
        case 0x0E: r.d[0] = t.d[0]; r.d[1] = s.d[0]; break;
        case 0x10: case 0x14: {  // PMADDH / PMSUBH
            s32 p[8];
            for (int i = 0; i < 8; i++) p[i] = (s32)s.sh[i] * t.sh[i];
            s32* dst[8] = {&lo.sw[0], &lo.sw[1], &hi.sw[0], &hi.sw[1], &lo.sw[2], &lo.sw[3], &hi.sw[2], &hi.sw[3]};
            for (int i = 0; i < 8; i++) *dst[i] = SA == 0x10 ? *dst[i] + p[i] : *dst[i] - p[i];
            r.w[0] = lo.w[0]; r.w[1] = hi.w[0]; r.w[2] = lo.w[2]; r.w[3] = hi.w[2];
            break;
        }
        case 0x11: case 0x15: {  // PHMADH / PHMSBH
            s32 p[8];
            for (int i = 0; i < 8; i++) p[i] = (s32)s.sh[i] * t.sh[i];
            bool sub = SA == 0x15;
            auto f = [&](int a) { return sub ? p[a + 1] - p[a] : p[a + 1] + p[a]; };
            lo.sw[0] = f(0); hi.sw[0] = f(2); lo.sw[2] = f(4); hi.sw[2] = f(6);
            r.w[0] = lo.w[0]; r.w[1] = hi.w[0]; r.w[2] = lo.w[2]; r.w[3] = hi.w[2];
            break;
        }
        case 0x12: r.d[0] = s.d[0] & t.d[0]; r.d[1] = s.d[1] & t.d[1]; break;
        case 0x13: r.d[0] = s.d[0] ^ t.d[0]; r.d[1] = s.d[1] ^ t.d[1]; break;
        case 0x1A: {
            static const int m[8] = {2, 1, 0, 3, 6, 5, 4, 7};
            for (int i = 0; i < 8; i++) r.h[i] = t.h[m[i]];
            break;
        }
        case 0x1B: {
            static const int m[8] = {3, 2, 1, 0, 7, 6, 5, 4};
            for (int i = 0; i < 8; i++) r.h[i] = t.h[m[i]];
            break;
        }
        case 0x1C: {  // PMULTH
            s32 p[8];
            for (int i = 0; i < 8; i++) p[i] = (s32)s.sh[i] * t.sh[i];
            lo.sw[0] = p[0]; lo.sw[1] = p[1]; hi.sw[0] = p[2]; hi.sw[1] = p[3];
            lo.sw[2] = p[4]; lo.sw[3] = p[5]; hi.sw[2] = p[6]; hi.sw[3] = p[7];
            r.sw[0] = p[0]; r.sw[1] = p[2]; r.sw[2] = p[4]; r.sw[3] = p[6];
            break;
        }
        case 0x1D: {  // PDIVBW
            s16 d = t.sh[0];
            for (int i = 0; i < 4; i++) {
                s32 n = s.sw[i];
                if (d == 0) { lo.sw[i] = n >= 0 ? -1 : 1; hi.sw[i] = n; }
                else if (n == INT32_MIN && d == -1) { lo.sw[i] = INT32_MIN; hi.sw[i] = 0; }
                else { lo.sw[i] = n / d; hi.sw[i] = n % d; }
            }
            return;
        }
        case 0x1E: r.w[0] = t.w[2]; r.w[1] = t.w[1]; r.w[2] = t.w[0]; r.w[3] = t.w[3]; break;
        case 0x1F: r.w[0] = t.w[1]; r.w[1] = t.w[2]; r.w[2] = t.w[0]; r.w[3] = t.w[3]; break;
        default: unknown(op); return;
    }
    COMMIT(r);
}

void EECpu::op_mmi3(u32 op) {
    DEST(r);
    switch (SA) {
        case 0x00:  // PMADDUW
            for (int i = 0; i < 2; i++) {
                u64 a = ((u64)hi.w[i * 2] << 32) | lo.w[i * 2];
                u64 v = a + (u64)s.w[i * 2] * t.w[i * 2];
                lo.d[i] = sext32((u32)v);
                hi.d[i] = sext32((u32)(v >> 32));
                r.d[i] = v;
            }
            break;
        case 0x03: for (int i = 0; i < 2; i++) r.d[i] = sext32((u32)(t.sw[i * 2] >> (s.w[i * 2] & 31))); break;
        case 0x08: hi = gpr[RS]; return;
        case 0x09: lo = gpr[RS]; return;
        case 0x0A: for (int i = 0; i < 4; i++) { r.h[i * 2] = t.h[i * 2]; r.h[i * 2 + 1] = s.h[i * 2]; } break;
        case 0x0C:
            for (int i = 0; i < 2; i++) {
                u64 p = (u64)s.w[i * 2] * t.w[i * 2];
                lo.d[i] = sext32((u32)p);
                hi.d[i] = sext32((u32)(p >> 32));
                r.d[i] = p;
            }
            break;
        case 0x0D:
            for (int i = 0; i < 2; i++) {
                u32 n = s.w[i * 2], d = t.w[i * 2];
                if (d == 0) { lo.d[i] = sext32(0xFFFFFFFF); hi.d[i] = sext32(n); }
                else { lo.d[i] = sext32(n / d); hi.d[i] = sext32(n % d); }
            }
            return;
        case 0x0E: r.d[0] = s.d[1]; r.d[1] = t.d[1]; break;
        case 0x12: r.d[0] = s.d[0] | t.d[0]; r.d[1] = s.d[1] | t.d[1]; break;
        case 0x13: r.d[0] = ~(s.d[0] | t.d[0]); r.d[1] = ~(s.d[1] | t.d[1]); break;
        case 0x1A: {
            static const int m[8] = {0, 2, 1, 3, 4, 6, 5, 7};
            for (int i = 0; i < 8; i++) r.h[i] = t.h[m[i]];
            break;
        }
        case 0x1B: for (int i = 0; i < 4; i++) { r.h[i] = t.h[0]; r.h[i + 4] = t.h[4]; } break;
        case 0x1E: r.w[0] = t.w[0]; r.w[1] = t.w[2]; r.w[2] = t.w[1]; r.w[3] = t.w[3]; break;
        default: unknown(op); return;
    }
    COMMIT(r);
}
