#pragma once
#include "common/types.h"
#include <string>
#include <vector>

// Colors are stored as R | G<<8 | B<<16 | A<<24 (RGBA8888 byte order).
constexpr u32 rgb(u8 r, u8 g, u8 b) { return r | (g << 8) | (b << 16) | 0xFF000000u; }

struct Image {
    int w = 0, h = 0;
    std::vector<u32> px;
    bool empty() const { return px.empty(); }
};
bool load_image(const std::string& path, Image& out, int max_w = 0, int max_h = 0);

class Canvas {
public:
    Canvas(int w, int h) : w(w), h(h), px((size_t)w * h, 0xFF000000u) {}
    void clear(u32 c);
    void fill_rect(int x, int y, int rw, int rh, u32 c);
    void blend_rect(int x, int y, int rw, int rh, u32 c, int alpha);
    void rect_outline(int x, int y, int rw, int rh, int thickness, u32 c);
    // 8x8 bitmap font scaled by an integer factor. Returns the drawn width.
    int text(int x, int y, const std::string& s, int scale, u32 c);
    static int text_width(const std::string& s, int scale) { return (int)s.size() * 8 * scale; }
    // 8x8 text drawn straight into a raw 32-bit surface (any pixel order: 'color' is written as-is).
    static void text_raw(u32* dst, int pitch, int w, int h, int x, int y, const std::string& s, int scale, u32 color);
    void blit_scaled(const Image& img, int x, int y, int dw, int dh, bool smooth = true);
    void blit_scaled(const u32* src, int sw, int sh, int x, int y, int dw, int dh, bool smooth);

    const int w, h;
    std::vector<u32> px;
};
