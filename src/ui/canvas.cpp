#include "canvas.h"
#include <algorithm>
#include "font8x8_basic.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO_FALLBACK
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "stb_image.h"
#pragma GCC diagnostic pop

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
        // Box-filter downscale once so drawing the grid stays cheap.
        float s = std::min((float)max_w / w, (float)max_h / h);
        int nw = std::max(1, (int)(w * s)), nh = std::max(1, (int)(h * s));
        out.w = nw;
        out.h = nh;
        out.px.assign((size_t)nw * nh, 0);
        for (int y = 0; y < nh; y++) {
            int y0 = y * h / nh, y1 = std::max(y0 + 1, (y + 1) * h / nh);
            for (int x = 0; x < nw; x++) {
                int x0 = x * w / nw, x1 = std::max(x0 + 1, (x + 1) * w / nw);
                u32 acc[4] = {}, cnt = 0;
                for (int yy = y0; yy < y1; yy++)
                    for (int xx = x0; xx < x1; xx++) {
                        u32 c = full.px[(size_t)yy * w + xx];
                        for (int k = 0; k < 4; k++) acc[k] += (c >> (k * 8)) & 0xFF;
                        cnt++;
                    }
                u32 c = 0;
                for (int k = 0; k < 4; k++) c |= (acc[k] / cnt) << (k * 8);
                out.px[(size_t)y * nw + x] = c;
            }
        }
    } else {
        out = std::move(full);
    }
    return true;
}

void Canvas::clear(u32 c) { std::fill(px.begin(), px.end(), c); }

void Canvas::fill_rect(int x, int y, int rw, int rh, u32 c) {
    int x0 = std::max(0, x), y0 = std::max(0, y), x1 = std::min(w, x + rw), y1 = std::min(h, y + rh);
    for (int yy = y0; yy < y1; yy++) std::fill(&px[(size_t)yy * w + x0], &px[(size_t)yy * w + x0] + std::max(0, x1 - x0), c);
}

void Canvas::blend_rect(int x, int y, int rw, int rh, u32 c, int alpha) {
    int x0 = std::max(0, x), y0 = std::max(0, y), x1 = std::min(w, x + rw), y1 = std::min(h, y + rh);
    for (int yy = y0; yy < y1; yy++)
        for (int xx = x0; xx < x1; xx++) {
            u32& d = px[(size_t)yy * w + xx];
            u32 out = 0xFF000000u;
            for (int k = 0; k < 24; k += 8) {
                int s = (c >> k) & 0xFF, t = (d >> k) & 0xFF;
                out |= (u32)((s * alpha + t * (255 - alpha)) / 255) << k;
            }
            d = out;
        }
}

void Canvas::rect_outline(int x, int y, int rw, int rh, int t, u32 c) {
    fill_rect(x, y, rw, t, c);
    fill_rect(x, y + rh - t, rw, t, c);
    fill_rect(x, y, t, rh, c);
    fill_rect(x + rw - t, y, t, rh, c);
}

int Canvas::text(int x, int y, const std::string& s, int scale, u32 c) {
    int cx = x;
    for (unsigned char ch : s) {
        const unsigned char* glyph = font8x8_basic[ch < 128 ? ch : '?'];
        for (int gy = 0; gy < 8; gy++)
            for (int gx = 0; gx < 8; gx++)
                if (glyph[gy] & (1 << gx)) fill_rect(cx + gx * scale, y + gy * scale, scale, scale, c);
        cx += 8 * scale;
    }
    return cx - x;
}

void Canvas::text_raw(u32* dst, int pitch, int w, int h, int x, int y, const std::string& s, int scale, u32 color) {
    int cx = x;
    for (unsigned char ch : s) {
        const unsigned char* glyph = font8x8_basic[ch < 128 ? ch : '?'];
        for (int gy = 0; gy < 8 * scale; gy++) {
            int py = y + gy;
            if (py < 0 || py >= h) continue;
            for (int gx = 0; gx < 8 * scale; gx++) {
                int px = cx + gx;
                if (px >= 0 && px < w && (glyph[gy / scale] & (1 << (gx / scale)))) dst[(size_t)py * pitch + px] = color;
            }
        }
        cx += 8 * scale;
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
        float ty = smooth ? std::clamp(fy - sy, 0.0f, 1.0f) : 0.0f;
        for (int xx = x0; xx < x1; xx++) {
            float fx = ((xx - x) + 0.5f) * sw / dw - 0.5f;
            int sx = std::clamp((int)fx, 0, sw - 1), sx2 = std::min(sx + 1, sw - 1);
            u32 out;
            if (!smooth) {
                out = src[(size_t)sy * sw + sx];
            } else {
                float tx = std::clamp(fx - sx, 0.0f, 1.0f);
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
