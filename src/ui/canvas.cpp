#include "canvas.h"
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include "font8x8_basic.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STB_TRUETYPE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#include "stb_image.h"
#include "stb_truetype.h"
#pragma GCC diagnostic pop

// ---------------- Embedded fonts (Inter, SIL Open Font License) ----------------
#ifndef PS2EMU_FONT_DIR
#error "PS2EMU_FONT_DIR must point at third_party/fonts"
#endif
#define PS2EMU_INCBIN(sym, file)                                                         \
    __asm__(".section .rodata\n.balign 16\n.global " #sym "\n" #sym ":\n.incbin \"" file \
            "\"\n.global " #sym "_end\n" #sym "_end:\n.byte 0\n.previous\n");             \
    extern "C" const unsigned char sym[], sym##_end[];
PS2EMU_INCBIN(ps2emu_font_regular, PS2EMU_FONT_DIR "/Inter-Regular.ttf")
PS2EMU_INCBIN(ps2emu_font_semibold, PS2EMU_FONT_DIR "/Inter-SemiBold.ttf")
PS2EMU_INCBIN(ps2emu_font_bold, PS2EMU_FONT_DIR "/Inter-Bold.ttf")

namespace {
struct Glyph {
    int w = 0, h = 0, xoff = 0, yoff = 0;
    float advance = 0;
    std::vector<u8> bmp;
};
struct FontData {
    stbtt_fontinfo info;
    float ascent_units = 0;
    bool ok = false;
};
FontData& font_data(Font f) {
    static FontData fonts[3];
    static bool init = false;
    if (!init) {
        const unsigned char* data[3] = {ps2emu_font_regular, ps2emu_font_semibold, ps2emu_font_bold};
        for (int i = 0; i < 3; i++) {
            fonts[i].ok = stbtt_InitFont(&fonts[i].info, data[i], stbtt_GetFontOffsetForIndex(data[i], 0)) != 0;
            int asc, desc, gap;
            stbtt_GetFontVMetrics(&fonts[i].info, &asc, &desc, &gap);
            fonts[i].ascent_units = (float)asc;
        }
        init = true;
    }
    return fonts[(int)f];
}
const Glyph& glyph(Font f, float px_size, u32 cp) {
    static std::unordered_map<u64, Glyph> cache;
    u32 size_key = (u32)(px_size * 4.0f + 0.5f);
    u64 key = ((u64)(int)f << 56) | ((u64)size_key << 32) | cp;
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    FontData& fd = font_data(f);
    Glyph g;
    if (fd.ok) {
        float scale = stbtt_ScaleForMappingEmToPixels(&fd.info, size_key / 4.0f);
        int adv, lsb;
        stbtt_GetCodepointHMetrics(&fd.info, (int)cp, &adv, &lsb);
        g.advance = adv * scale;
        int x0, y0, x1, y1;
        stbtt_GetCodepointBitmapBox(&fd.info, (int)cp, scale, scale, &x0, &y0, &x1, &y1);
        g.w = x1 - x0;
        g.h = y1 - y0;
        g.xoff = x0;
        g.yoff = y0;
        if (g.w > 0 && g.h > 0) {
            g.bmp.resize((size_t)g.w * g.h);
            stbtt_MakeCodepointBitmap(&fd.info, g.bmp.data(), g.w, g.h, g.w, scale, scale, (int)cp);
        }
    }
    return cache[key] = std::move(g);
}
// Minimal UTF-8 decoder (invalid bytes become '?').
std::vector<u32> utf8(const std::string& s) {
    std::vector<u32> out;
    for (size_t i = 0; i < s.size();) {
        u8 c = (u8)s[i];
        u32 cp;
        int n;
        if (c < 0x80) { cp = c; n = 1; }
        else if ((c >> 5) == 6) { cp = c & 0x1F; n = 2; }
        else if ((c >> 4) == 14) { cp = c & 0x0F; n = 3; }
        else if ((c >> 3) == 30) { cp = c & 0x07; n = 4; }
        else { out.push_back('?'); i++; continue; }
        if (i + n > s.size()) { out.push_back('?'); break; }
        for (int k = 1; k < n; k++) cp = (cp << 6) | ((u8)s[i + k] & 0x3F);
        out.push_back(cp);
        i += n;
    }
    return out;
}
FORCE_INLINE float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
// Signed distance from p to a rounded box centered at origin with half size (hx, hy) and radius r.
FORCE_INLINE float sd_rrect(float px, float py, float hx, float hy, float r) {
    float qx = std::fabs(px) - (hx - r), qy = std::fabs(py) - (hy - r);
    float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
    return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - r;
}
}  // namespace

// ---------------- Images ----------------
bool load_image(const std::string& path, Image& out, int max_w, int max_h) {
    int w, h, n;
    unsigned char* data = stbi_load(path.c_str(), &w, &h, &n, 4);
    if (!data) return false;
    Image full;
    full.w = w;
    full.h = h;
    full.px.resize((size_t)w * h);
    std::memcpy(full.px.data(), data, full.px.size() * 4);
    stbi_image_free(data);
    if (max_w > 0 && max_h > 0 && (w > max_w || h > max_h)) {
        float s = std::min((float)max_w / w, (float)max_h / h);
        out = shrink_image(full, std::max(1, (int)(w * s)), std::max(1, (int)(h * s)));
    } else {
        out = std::move(full);
    }
    return true;
}

Image shrink_image(const Image& src, int nw, int nh) {
    Image out;
    out.w = nw;
    out.h = nh;
    out.px.assign((size_t)nw * nh, 0);
    for (int y = 0; y < nh; y++) {
        int y0 = y * src.h / nh, y1 = std::max(y0 + 1, (y + 1) * src.h / nh);
        for (int x = 0; x < nw; x++) {
            int x0 = x * src.w / nw, x1 = std::max(x0 + 1, (x + 1) * src.w / nw);
            u32 acc[4] = {}, cnt = 0;
            for (int yy = y0; yy < y1; yy++)
                for (int xx = x0; xx < x1; xx++) {
                    u32 c = src.px[(size_t)yy * src.w + xx];
                    for (int k = 0; k < 4; k++) acc[k] += (c >> (k * 8)) & 0xFF;
                    cnt++;
                }
            u32 c = 0;
            for (int k = 0; k < 4; k++) c |= (acc[k] / cnt) << (k * 8);
            out.px[(size_t)y * nw + x] = c;
        }
    }
    return out;
}

// ---------------- Basic ----------------
void Canvas::clear(u32 c) { std::fill(px.begin(), px.end(), c | 0xFF000000u); }

void Canvas::fill_rect(int x, int y, int rw, int rh, u32 c) {
    int x0 = std::max(0, x), y0 = std::max(0, y), x1 = std::min(w, x + rw), y1 = std::min(h, y + rh);
    if (x1 <= x0) return;
    for (int yy = y0; yy < y1; yy++) std::fill(&px[(size_t)yy * w + x0], &px[(size_t)yy * w + x0] + (x1 - x0), c | 0xFF000000u);
}

void Canvas::blend_span(int x0, int x1, int y, u32 c, int a) {
    if ((unsigned)y >= (unsigned)h) return;
    x0 = std::max(0, x0);
    x1 = std::min(w, x1);
    if (a >= 255) { std::fill(&px[(size_t)y * w + x0], &px[(size_t)y * w + std::max(x0, x1)], c | 0xFF000000u); return; }
    for (int x = x0; x < x1; x++) blend(x, y, c, a);
}

void Canvas::blend_rect(int x, int y, int rw, int rh, u32 c, int alpha) {
    for (int yy = std::max(0, y); yy < std::min(h, y + rh); yy++) blend_span(x, x + rw, yy, c, alpha);
}

void Canvas::rect_outline(int x, int y, int rw, int rh, int t, u32 c) {
    fill_rect(x, y, rw, t, c);
    fill_rect(x, y + rh - t, rw, t, c);
    fill_rect(x, y, t, rh, c);
    fill_rect(x + rw - t, y, t, rh, c);
}

void Canvas::gradient_v(int x, int y, int rw, int rh, u32 top, u32 bottom) {
    for (int yy = std::max(0, y); yy < std::min(h, y + rh); yy++) {
        float t = rh > 1 ? (float)(yy - y) / (rh - 1) : 0;
        u32 c = 0xFF000000u;
        for (int k = 0; k < 24; k += 8) {
            float a = (top >> k) & 0xFF, b = (bottom >> k) & 0xFF;
            c |= (u32)(a + (b - a) * t + 0.5f) << k;
        }
        blend_span(x, x + rw, yy, c, 255);
    }
}

// ---------------- Anti-aliased shapes ----------------
void Canvas::fill_rrect(float x, float y, float rw, float rh, float r, u32 c) {
    int a = (int)(c >> 24);
    if (rw <= 0 || rh <= 0 || a == 0) return;
    r = std::min({r, rw * 0.5f, rh * 0.5f});
    float cx = x + rw * 0.5f, cy = y + rh * 0.5f, hx = rw * 0.5f, hy = rh * 0.5f;
    int y0 = std::max(0, (int)std::floor(y)), y1 = std::min(h, (int)std::ceil(y + rh));
    int x0 = std::max(0, (int)std::floor(x)), x1 = std::min(w, (int)std::ceil(x + rw));
    for (int py = y0; py < y1; py++) {
        float fy = py + 0.5f;
        bool corner_band = fy < y + r + 1 || fy > y + rh - r - 1;
        if (corner_band) {
            for (int pxx = x0; pxx < x1; pxx++) {
                float d = sd_rrect(pxx + 0.5f - cx, fy - cy, hx, hy, r);
                float cov = clampf(0.5f - d, 0, 1);
                if (cov > 0) blend(pxx, py, c, (int)(a * cov + 0.5f));
            }
        } else {
            // straight section: only the left/right edge pixels need coverage
            float lc = clampf((float)x0 + 1 - x, 0, 1), rc = clampf(x + rw - (float)(x1 - 1), 0, 1);
            blend(x0, py, c, (int)(a * lc + 0.5f));
            blend_span(x0 + 1, x1 - 1, py, c, a);
            if (x1 - 1 > x0) blend(x1 - 1, py, c, (int)(a * rc + 0.5f));
        }
    }
}

void Canvas::stroke_rrect(float x, float y, float rw, float rh, float r, float t, u32 c) {
    int a = (int)(c >> 24);
    r = std::min({r, rw * 0.5f, rh * 0.5f});
    float cx = x + rw * 0.5f, cy = y + rh * 0.5f, hx = rw * 0.5f, hy = rh * 0.5f;
    int y0 = std::max(0, (int)std::floor(y - 1)), y1 = std::min(h, (int)std::ceil(y + rh + 1));
    int x0 = std::max(0, (int)std::floor(x - 1)), x1 = std::min(w, (int)std::ceil(x + rw + 1));
    float band = r + t + 2;
    for (int py = y0; py < y1; py++) {
        float fy = py + 0.5f;
        bool full = fy < y + band || fy > y + rh - band;
        auto do_px = [&](int pxx) {
            float d = sd_rrect(pxx + 0.5f - cx, fy - cy, hx, hy, r);
            float cov = clampf(t * 0.5f + 0.5f - std::fabs(d + t * 0.5f), 0, 1);
            if (cov > 0) blend(pxx, py, c, (int)(a * cov + 0.5f));
        };
        if (full) { for (int pxx = x0; pxx < x1; pxx++) do_px(pxx); }
        else {
            for (int pxx = x0; pxx < std::min(x1, (int)(x + t + 2)); pxx++) do_px(pxx);
            for (int pxx = std::max(x0, (int)(x + rw - t - 2)); pxx < x1; pxx++) do_px(pxx);
        }
    }
}

void Canvas::shadow(float x, float y, float rw, float rh, float r, float spread, u8 alpha) {
    const int steps = 8;
    for (int i = steps; i >= 1; i--) {
        float g = spread * i / steps;
        fill_rrect(x - g, y - g + spread * 0.35f, rw + 2 * g, rh + 2 * g, r + g, rgba(0, 0, 0, (u8)(alpha / steps)));
    }
}

void Canvas::line(float x0, float y0, float x1, float y1, float t, u32 c) {
    int a = (int)(c >> 24);
    float minx = std::min(x0, x1) - t, maxx = std::max(x0, x1) + t, miny = std::min(y0, y1) - t, maxy = std::max(y0, y1) + t;
    float dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy;
    for (int py = std::max(0, (int)minx * 0 + (int)miny); py < std::min(h, (int)std::ceil(maxy)); py++)
        for (int pxx = std::max(0, (int)minx); pxx < std::min(w, (int)std::ceil(maxx)); pxx++) {
            float qx = pxx + 0.5f - x0, qy = py + 0.5f - y0;
            float tt = len2 > 0 ? clampf((qx * dx + qy * dy) / len2, 0, 1) : 0;
            float ex = qx - dx * tt, ey = qy - dy * tt;
            float cov = clampf(t * 0.5f + 0.5f - std::sqrt(ex * ex + ey * ey), 0, 1);
            if (cov > 0) blend(pxx, py, c, (int)(a * cov + 0.5f));
        }
}

void Canvas::circle(float cx, float cy, float r, u32 c) { fill_rrect(cx - r, cy - r, 2 * r, 2 * r, r, c); }

void Canvas::ring(float cx, float cy, float r, float t, u32 c) {
    stroke_rrect(cx - r - t * 0.5f, cy - r - t * 0.5f, 2 * r + t, 2 * r + t, r + t * 0.5f, t, c);
}

void Canvas::pad_glyph(float cx, float cy, float size, PadGlyph g) {
    float r = size * 0.5f;
    auto pill = [&](const char* label) {
        float tw = text_width(label, size * 0.42f, Font::Bold);
        float pw = std::max(size * 1.3f, tw + size * 0.6f);
        fill_rrect(cx - pw * 0.5f, cy - r * 0.78f, pw, r * 1.56f, r * 0.45f, rgb(58, 66, 92));
        text(cx - tw * 0.5f, cy - line_height(size * 0.42f) * 0.5f, label, size * 0.42f, rgb(235, 238, 248), Font::Bold);
    };
    switch (g) {
        case PadGlyph::L1: pill("L1"); return;
        case PadGlyph::R1: pill("R1"); return;
        case PadGlyph::L2: pill("L2"); return;
        case PadGlyph::R2: pill("R2"); return;
        case PadGlyph::Options: pill("OPTIONS"); return;
        case PadGlyph::Touchpad: pill("TOUCHPAD"); return;
        default: break;
    }
    circle(cx, cy, r, rgb(40, 46, 66));
    float s = size * 0.26f, t = std::max(1.5f, size * 0.085f);
    switch (g) {
        case PadGlyph::Cross:
            line(cx - s, cy - s, cx + s, cy + s, t, rgb(124, 178, 232));
            line(cx - s, cy + s, cx + s, cy - s, t, rgb(124, 178, 232));
            break;
        case PadGlyph::Circle: ring(cx, cy, s, t, rgb(255, 102, 102)); break;
        case PadGlyph::Square: stroke_rrect(cx - s, cy - s, 2 * s, 2 * s, 1, t, rgb(232, 153, 211)); break;
        case PadGlyph::Triangle: {
            float hh = s * 1.1f;
            line(cx, cy - hh, cx - hh, cy + hh * 0.7f, t, rgb(79, 209, 176));
            line(cx - hh, cy + hh * 0.7f, cx + hh, cy + hh * 0.7f, t, rgb(79, 209, 176));
            line(cx + hh, cy + hh * 0.7f, cx, cy - hh, t, rgb(79, 209, 176));
            break;
        }
        default: break;
    }
}

// ---------------- Text ----------------
float Canvas::text(float x, float y, const std::string& s, float size, u32 c, Font f) {
    FontData& fd = font_data(f);
    if (!fd.ok) return 0;
    int a = (int)(c >> 24);
    float scale = stbtt_ScaleForMappingEmToPixels(&fd.info, (u32)(size * 4.0f + 0.5f) / 4.0f);
    float baseline = std::round(y + (line_height(size) - size) * 0.5f + fd.ascent_units * scale);
    float pen = x;
    u32 prev = 0;
    for (u32 cp : utf8(s)) {
        if (prev) pen += stbtt_GetCodepointKernAdvance(&fd.info, (int)prev, (int)cp) * scale;
        const Glyph& g = glyph(f, size, cp);
        int gx = (int)std::round(pen) + g.xoff, gy = (int)baseline + g.yoff;
        for (int yy = 0; yy < g.h; yy++) {
            int py = gy + yy;
            if ((unsigned)py >= (unsigned)h) continue;
            const u8* row = &g.bmp[(size_t)yy * g.w];
            for (int xx = 0; xx < g.w; xx++)
                if (row[xx]) blend(gx + xx, py, c, (row[xx] * a + 127) / 255);
        }
        pen += g.advance;
        prev = cp;
    }
    return pen - x;
}

float Canvas::text_width(const std::string& s, float size, Font f) {
    FontData& fd = font_data(f);
    if (!fd.ok) return 0;
    float scale = stbtt_ScaleForMappingEmToPixels(&fd.info, (u32)(size * 4.0f + 0.5f) / 4.0f);
    float pen = 0;
    u32 prev = 0;
    for (u32 cp : utf8(s)) {
        if (prev) pen += stbtt_GetCodepointKernAdvance(&fd.info, (int)prev, (int)cp) * scale;
        pen += glyph(f, size, cp).advance;
        prev = cp;
    }
    return pen;
}

std::string Canvas::ellipsize(const std::string& s, float size, Font f, float max_w) {
    if (text_width(s, size, f) <= max_w) return s;
    std::vector<u32> cps = utf8(s);
    std::string out;
    while (!cps.empty()) {
        cps.pop_back();
        out.clear();
        for (u32 cp : cps) {
            if (cp < 0x80) out += (char)cp;
            else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
            else { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
        }
        while (!out.empty() && out.back() == ' ') out.pop_back();
        if (text_width(out + "...", size, f) <= max_w) return out + "...";
    }
    return "...";
}

float Canvas::text_wrap(float x, float y, float max_w, const std::string& s, float size, u32 c, Font f, int max_lines) {
    std::vector<std::string> words;
    std::string cur;
    for (char ch : s) {
        if (ch == ' ') { if (!cur.empty()) words.push_back(cur); cur.clear(); }
        else cur += ch;
    }
    if (!cur.empty()) words.push_back(cur);
    std::vector<std::string> lines;
    std::string line;
    for (size_t i = 0; i < words.size(); i++) {
        std::string trial = line.empty() ? words[i] : line + " " + words[i];
        if (text_width(trial, size, f) <= max_w || line.empty()) line = trial;
        else { lines.push_back(line); line = words[i]; }
    }
    if (!line.empty()) lines.push_back(line);
    float lh = line_height(size);
    int n = std::min((int)lines.size(), max_lines);
    for (int i = 0; i < n; i++) {
        std::string l = lines[i];
        if (i == n - 1 && n < (int)lines.size()) l = ellipsize(l + " " + lines[i + 1], size, f, max_w);
        l = ellipsize(l, size, f, max_w);
        text(x, y + i * lh, l, size, c, f);
    }
    return n * lh;
}

// ---------------- Images ----------------
void Canvas::image(const Image& img, float x, float y, float dw, float dh, float radius, u8 alpha) {
    if (img.empty() || dw <= 0 || dh <= 0) return;
    // Fast path: pre-scaled image at an integer position -> copy, blending only rounded corners.
    if ((int)dw == img.w && (int)dh == img.h && x == std::floor(x) && y == std::floor(y)) {
        int ix = (int)x, iy = (int)y;
        float r = std::min({radius, dw * 0.5f, dh * 0.5f});
        float cx = x + dw * 0.5f, cy = y + dh * 0.5f;
        for (int yy = 0; yy < img.h; yy++) {
            int py = iy + yy;
            if ((unsigned)py >= (unsigned)h) continue;
            const u32* srow = &img.px[(size_t)yy * img.w];
            bool corner_rows = r > 0 && (yy < r + 1 || yy > img.h - r - 2);
            int x0 = std::max(0, -ix), x1 = std::min(img.w, w - ix);
            if (!corner_rows && alpha == 255) {
                u32* d = &px[(size_t)py * w + ix];
                for (int xx = x0; xx < x1; xx++) d[xx] = srow[xx] | 0xFF000000u;
                continue;
            }
            for (int xx = x0; xx < x1; xx++) {
                float cov = 1;
                if (corner_rows) cov = clampf(0.5f - sd_rrect(ix + xx + 0.5f - cx, py + 0.5f - cy, dw * 0.5f, dh * 0.5f, r), 0, 1);
                if (cov > 0) blend(ix + xx, py, srow[xx], (int)(alpha * cov + 0.5f));
            }
        }
        return;
    }
    int x0 = std::max(0, (int)std::floor(x)), x1 = std::min(w, (int)std::ceil(x + dw));
    int y0 = std::max(0, (int)std::floor(y)), y1 = std::min(h, (int)std::ceil(y + dh));
    float cx = x + dw * 0.5f, cy = y + dh * 0.5f;
    radius = std::min({radius, dw * 0.5f, dh * 0.5f});
    for (int py = y0; py < y1; py++) {
        float fy = (py + 0.5f - y) * img.h / dh - 0.5f;
        int sy = std::clamp((int)std::floor(fy), 0, img.h - 1), sy2 = std::min(sy + 1, img.h - 1);
        float ty = clampf(fy - sy, 0, 1);
        bool corner_rows = radius > 0 && (py + 0.5f < y + radius + 1 || py + 0.5f > y + dh - radius - 1);
        for (int pxx = x0; pxx < x1; pxx++) {
            float cov = 1;
            if (corner_rows) cov = clampf(0.5f - sd_rrect(pxx + 0.5f - cx, py + 0.5f - cy, dw * 0.5f, dh * 0.5f, radius), 0, 1);
            else {
                if (pxx == x0) cov = clampf((float)x0 + 1 - x, 0, 1);
                if (pxx == x1 - 1) cov = std::min(cov, clampf(x + dw - (float)(x1 - 1), 0, 1));
            }
            if (cov <= 0) continue;
            float fx = (pxx + 0.5f - x) * img.w / dw - 0.5f;
            int sx = std::clamp((int)std::floor(fx), 0, img.w - 1), sx2 = std::min(sx + 1, img.w - 1);
            float tx = clampf(fx - sx, 0, 1);
            u32 p00 = img.px[(size_t)sy * img.w + sx], p10 = img.px[(size_t)sy * img.w + sx2];
            u32 p01 = img.px[(size_t)sy2 * img.w + sx], p11 = img.px[(size_t)sy2 * img.w + sx2];
            u32 out = 0;
            for (int k = 0; k < 24; k += 8) {
                float t0 = ((p00 >> k) & 0xFF) * (1 - tx) + ((p10 >> k) & 0xFF) * tx;
                float t1 = ((p01 >> k) & 0xFF) * (1 - tx) + ((p11 >> k) & 0xFF) * tx;
                out |= (u32)(t0 * (1 - ty) + t1 * ty + 0.5f) << k;
            }
            blend(pxx, py, out, (int)(alpha * cov + 0.5f));
        }
    }
}

void Canvas::blit_scaled(const Image& img, int x, int y, int dw, int dh, bool smooth) {
    if (!img.empty()) blit_scaled(img.px.data(), img.w, img.h, x, y, dw, dh, smooth);
}

void Canvas::blit_scaled(const u32* src, int sw, int sh, int x, int y, int dw, int dh, bool smooth) {
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    int y0 = std::max(0, y), y1 = std::min(h, y + dh), x0 = std::max(0, x), x1 = std::min(w, x + dw);
    for (int yy = y0; yy < y1; yy++) {
        float fy = ((yy - y) + 0.5f) * sh / dh - 0.5f;
        int sy = std::clamp((int)fy, 0, sh - 1), sy2 = std::min(sy + 1, sh - 1);
        float ty = smooth ? clampf(fy - sy, 0.0f, 1.0f) : 0.0f;
        for (int xx = x0; xx < x1; xx++) {
            float fx = ((xx - x) + 0.5f) * sw / dw - 0.5f;
            int sx = std::clamp((int)fx, 0, sw - 1), sx2 = std::min(sx + 1, sw - 1);
            u32 out;
            if (!smooth) {
                out = src[(size_t)sy * sw + sx];
            } else {
                float tx = clampf(fx - sx, 0.0f, 1.0f);
                u32 a = src[(size_t)sy * sw + sx], b = src[(size_t)sy * sw + sx2];
                u32 c = src[(size_t)sy2 * sw + sx], d = src[(size_t)sy2 * sw + sx2];
                out = 0;
                for (int k = 0; k < 32; k += 8) {
                    float top = ((a >> k) & 0xFF) * (1 - tx) + ((b >> k) & 0xFF) * tx;
                    float bot = ((c >> k) & 0xFF) * (1 - tx) + ((d >> k) & 0xFF) * tx;
                    out |= (u32)(top * (1 - ty) + bot * ty + 0.5f) << k;
                }
            }
            px[(size_t)yy * w + xx] = out | 0xFF000000u;
        }
    }
}

// ---------------- 8x8 bitmap text (overlays) ----------------
int Canvas::text8(int x, int y, const std::string& s, int scale, u32 c) {
    text_raw(px.data(), w, w, h, x, y, s, scale, c | 0xFF000000u);
    return (int)s.size() * 8 * scale;
}

void Canvas::text_raw(u32* dst, int pitch, int w, int h, int x, int y, const std::string& s, int scale, u32 color) {
    int cx = x;
    for (unsigned char ch : s) {
        const unsigned char* g = font8x8_basic[ch < 128 ? ch : '?'];
        for (int gy = 0; gy < 8 * scale; gy++) {
            int py = y + gy;
            if (py < 0 || py >= h) continue;
            for (int gx = 0; gx < 8 * scale; gx++) {
                int px = cx + gx;
                if (px >= 0 && px < w && (g[gy / scale] & (1 << (gx / scale)))) dst[(size_t)py * pitch + px] = color;
            }
        }
        cx += 8 * scale;
    }
}
