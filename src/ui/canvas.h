#pragma once
#include "common/types.h"
#include <string>
#include <vector>

// Colors are R | G<<8 | B<<16 | A<<24 (RGBA8888 byte order). Alpha is used by the blending calls.
constexpr u32 rgb(u8 r, u8 g, u8 b) { return r | (g << 8) | (b << 16) | 0xFF000000u; }
constexpr u32 rgba(u8 r, u8 g, u8 b, u8 a) { return r | (g << 8) | (b << 16) | ((u32)a << 24); }
constexpr u32 with_alpha(u32 c, u8 a) { return (c & 0xFFFFFF) | ((u32)a << 24); }

struct Image {
    int w = 0, h = 0;
    std::vector<u32> px;
    bool empty() const { return px.empty(); }
};
bool load_image(const std::string& path, Image& out, int max_w = 0, int max_h = 0);
// Box-filtered downscale (used for blurred backgrounds).
Image shrink_image(const Image& src, int w, int h);

enum class Font { Regular, SemiBold, Bold };
enum class PadGlyph { Cross, Circle, Square, Triangle, L1, R1, L2, R2, Options, Touchpad };

class Canvas {
public:
    Canvas(int w, int h) : w(w), h(h), px((size_t)w * h, 0xFF000000u) {}

    // ---- basic ----
    void clear(u32 c);
    void fill_rect(int x, int y, int rw, int rh, u32 c);              // opaque
    void blend_rect(int x, int y, int rw, int rh, u32 c, int alpha);  // legacy: alpha 0..255
    void rect_outline(int x, int y, int rw, int rh, int thickness, u32 c);
    void gradient_v(int x, int y, int rw, int rh, u32 top, u32 bottom);

    // ---- anti-aliased shapes (color alpha is honoured) ----
    void fill_rrect(float x, float y, float rw, float rh, float r, u32 c);
    void stroke_rrect(float x, float y, float rw, float rh, float r, float t, u32 c);
    void shadow(float x, float y, float rw, float rh, float r, float spread, u8 alpha);
    void line(float x0, float y0, float x1, float y1, float t, u32 c);
    void circle(float cx, float cy, float r, u32 c);
    void ring(float cx, float cy, float r, float t, u32 c);
    void pad_glyph(float cx, float cy, float size, PadGlyph g);

    // ---- text (TrueType, anti-aliased). y is the top of the line box. ----
    float text(float x, float y, const std::string& s, float px_size, u32 c, Font f = Font::Regular);
    static float text_width(const std::string& s, float px_size, Font f = Font::Regular);
    static float line_height(float px_size) { return px_size * 1.25f; }
    static std::string ellipsize(const std::string& s, float px_size, Font f, float max_w);
    // Word-wrapped text; returns the height used.
    float text_wrap(float x, float y, float max_w, const std::string& s, float px_size, u32 c, Font f, int max_lines);

    // ---- images ----
    void image(const Image& img, float x, float y, float dw, float dh, float radius = 0, u8 alpha = 255);
    void blit_scaled(const Image& img, int x, int y, int dw, int dh, bool smooth = true);
    void blit_scaled(const u32* src, int sw, int sh, int x, int y, int dw, int dh, bool smooth);

    // Legacy 8x8 bitmap text straight into a raw surface (used by the in-game overlay).
    static void text_raw(u32* dst, int pitch, int w, int h, int x, int y, const std::string& s, int scale, u32 color);
    // Old bitmap-font helpers kept for small overlays.
    int text8(int x, int y, const std::string& s, int scale, u32 c);
    static int text8_width(const std::string& s, int scale) { return (int)s.size() * 8 * scale; }

    const int w, h;
    std::vector<u32> px;

private:
    FORCE_INLINE void blend(int x, int y, u32 c, int a) {
        if ((unsigned)x >= (unsigned)w || (unsigned)y >= (unsigned)h || a <= 0) return;
        u32& d = px[(size_t)y * w + x];
        if (a >= 255) { d = c | 0xFF000000u; return; }
        u32 ia = 255 - a;
        u32 rb = (((c & 0xFF00FF) * a + (d & 0xFF00FF) * ia) >> 8) & 0xFF00FF;
        u32 g = (((c & 0x00FF00) * a + (d & 0x00FF00) * ia) >> 8) & 0x00FF00;
        d = rb | g | 0xFF000000u;
    }
    void blend_span(int x0, int x1, int y, u32 c, int a);
};
