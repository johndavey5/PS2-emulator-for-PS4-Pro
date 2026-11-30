#pragma once
#include "common/types.h"
#include <vector>

// Fast fixed-point bilinear scaler for presenting emulator frames.
// Each source row is filtered horizontally once and cached; every output pixel then
// needs only a vertical blend. Optionally swaps R/B (RGBA -> BGRA window surfaces).
class FrameScaler {
public:
    // Scales src (sw x sh, RGBA) into dst rectangle (dx, dy, dw, dh) of a surface with
    // 'pitch' pixels per row. Output alpha is forced to 0xFF.
    void scale(const u32* src, int sw, int sh, u32* dst, int pitch, int dx, int dy, int dw, int dh, bool swap_rb);

private:
    void setup(int sw, int sh, int dw, int dh);
    void hrow(const u32* srow, u32* out, bool swap_rb);
    int sw_ = 0, sh_ = 0, dw_ = 0, dh_ = 0;
    std::vector<u16> xi_;  // source index per output x
    std::vector<u8> xf_;   // weight of the right neighbour (0..255)
    std::vector<u16> yi_;
    std::vector<u8> yf_;
    std::vector<u32> rows_[2];
    int row_src_[2] = {-1, -1};
};
