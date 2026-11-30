#include "scaler.h"
#include <algorithm>

void FrameScaler::setup(int sw, int sh, int dw, int dh) {
    sw_ = sw; sh_ = sh; dw_ = dw; dh_ = dh;
    xi_.resize(dw); xf_.resize(dw); yi_.resize(dh); yf_.resize(dh);
    auto build = [](int s, int d, std::vector<u16>& idx, std::vector<u8>& frac) {
        for (int i = 0; i < d; i++) {
            // Sample at pixel centers: src = (i + 0.5) * s / d - 0.5, in 8.8 fixed point
            s64 f = ((s64)(2 * i + 1) * s * 256) / (2 * d) - 128;
            if (f < 0) f = 0;
            int p = (int)(f >> 8);
            int w = (int)(f & 255);
            if (p >= s - 1) { p = s - 1; w = 0; }
            idx[i] = (u16)p;
            frac[i] = (u8)w;
        }
    };
    build(sw, dw, xi_, xf_);
    build(sh, dh, yi_, yf_);
    rows_[0].assign(dw, 0);
    rows_[1].assign(dw, 0);
    row_src_[0] = row_src_[1] = -1;
}

// Blends two packed RGBA pixels: (a * (256 - w) + b * w) / 256, two channels per multiply.
static FORCE_INLINE u32 lerp_px(u32 a, u32 b, u32 w) {
    u32 iw = 256 - w;
    u32 rb = (((a & 0x00FF00FF) * iw + (b & 0x00FF00FF) * w) >> 8) & 0x00FF00FF;
    u32 g = (((a >> 8) & 0x00FF00FF) * iw + ((b >> 8) & 0x00FF00FF) * w) & 0xFF00FF00;
    return rb | g;
}

void FrameScaler::hrow(const u32* srow, u32* out, bool swap_rb) {
    const int last = sw_ - 1;
    for (int x = 0; x < dw_; x++) {
        int i = xi_[x];
        u32 c = lerp_px(srow[i], srow[std::min(i + 1, last)], xf_[x]);
        if (swap_rb) c = (c & 0xFF00FF00u) | ((c & 0xFF) << 16) | ((c >> 16) & 0xFF);
        out[x] = c | 0xFF000000u;
    }
}

void FrameScaler::scale(const u32* src, int sw, int sh, u32* dst, int pitch, int dx, int dy, int dw, int dh,
                        bool swap_rb) {
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    if (sw != sw_ || sh != sh_ || dw != dw_ || dh != dh_) setup(sw, sh, dw, dh);
    row_src_[0] = row_src_[1] = -1;  // new frame contents
    for (int y = 0; y < dh; y++) {
        int sy = yi_[y], sy1 = std::min(sy + 1, sh - 1);
        // Keep the two source rows this output row needs, filtered horizontally.
        auto find = [&](int r) { return row_src_[0] == r ? 0 : (row_src_[1] == r ? 1 : -1); };
        int ka = find(sy);
        if (ka < 0) {
            ka = find(sy1) == 0 ? 1 : 0;
            hrow(src + (size_t)sy * sw, rows_[ka].data(), swap_rb);
            row_src_[ka] = sy;
        }
        int kb = find(sy1);
        if (kb < 0) {
            kb = ka ^ 1;
            hrow(src + (size_t)sy1 * sw, rows_[kb].data(), swap_rb);
            row_src_[kb] = sy1;
        }
        const u32* r0 = rows_[ka].data();
        const u32* r1 = rows_[kb].data();
        u32* out = dst + (size_t)(dy + y) * pitch + dx;
        u32 w = yf_[y];
        if (w == 0) std::copy(r0, r0 + dw, out);
        else for (int x = 0; x < dw; x++) out[x] = lerp_px(r0[x], r1[x], w) | 0xFF000000u;
    }
}
