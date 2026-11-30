// Software rasterizer for the GS. Reference implementation; a GPU backend
// will replace it on PS4 for full-speed rendering.
#include "gs.h"
#include <algorithm>
#include <cmath>

static FORCE_INLINE int clamp255(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }

u32 GS::fetch_texel(int u, int v) {
    u64 tex0 = cur_->tex0;
    u64 clamp = cur_->clamp;
    int tw = 1 << std::min<u32>((tex0 >> 26) & 15, 10);
    int th = 1 << std::min<u32>((tex0 >> 30) & 15, 10);
    auto wrap = [](int c, int size, u32 mode, int minv, int maxv) {
        switch (mode) {
            case 0: return c & (size - 1);
            case 1: return std::clamp(c, 0, size - 1);
            case 2: return std::clamp(c, minv, maxv);
            default: return (c & minv) | maxv;  // region repeat: UMSK / UFIX
        }
    };
    u32 wms = clamp & 3, wmt = (clamp >> 2) & 3;
    int minu = (clamp >> 4) & 0x3FF, maxu = (clamp >> 14) & 0x3FF;
    int minv = (clamp >> 24) & 0x3FF, maxv = (clamp >> 34) & 0x3FF;
    u = wrap(u, tw, wms, minu, maxu);
    v = wrap(v, th, wmt, minv, maxv);

    u32 tbp = tex0 & 0x3FFF, tbw = (tex0 >> 14) & 0x3F, psm = (tex0 >> 20) & 0x3F;
    u32 raw = read_pixel(psm, tbp, tbw, (u32)u, (u32)v);
    switch (psm) {
        case PSMCT32: case PSMZ32: return raw;
        case PSMCT24: case PSMZ24: {
            bool aem = (texa_ >> 15) & 1;
            u32 a = (aem && raw == 0) ? 0 : (texa_ & 0xFF);
            return raw | (a << 24);
        }
        case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: return expand16((u16)raw);
        default: return lookup_clut(raw);
    }
}

u32 GS::sample_texture(float u, float v) {
    bool bilinear = (cur_->tex1 >> 5) & 1;  // MMAG
    if (!bilinear) return fetch_texel((int)std::floor(u), (int)std::floor(v));
    u -= 0.5f;
    v -= 0.5f;
    int u0 = (int)std::floor(u), v0 = (int)std::floor(v);
    float fu = u - u0, fv = v - v0;
    u32 c00 = fetch_texel(u0, v0), c10 = fetch_texel(u0 + 1, v0);
    u32 c01 = fetch_texel(u0, v0 + 1), c11 = fetch_texel(u0 + 1, v0 + 1);
    u32 out = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        float a = (float)((c00 >> sh) & 0xFF) * (1 - fu) + (float)((c10 >> sh) & 0xFF) * fu;
        float b = (float)((c01 >> sh) & 0xFF) * (1 - fu) + (float)((c11 >> sh) & 0xFF) * fu;
        out |= (u32)clamp255((int)(a * (1 - fv) + b * fv + 0.5f)) << sh;
    }
    return out;
}

void GS::render_span_pixel(int x, int y, u32 z, u32 rgba, float s, float t, float q, u8 fog, bool use_uv,
                           float u, float v) {
    const Context& c = *cur_;
    u64 prim = cur_prim_;
    int r = rgba & 0xFF, g = (rgba >> 8) & 0xFF, b = (rgba >> 16) & 0xFF, a = rgba >> 24;

    if (prim & 0x10) {  // TME
        float tu, tv;
        if (use_uv) { tu = u; tv = v; }
        else {
            float tw = (float)(1 << ((c.tex0 >> 26) & 15)), th = (float)(1 << ((c.tex0 >> 30) & 15));
            float iq = q != 0.0f ? 1.0f / q : 0.0f;
            tu = s * iq * tw;
            tv = t * iq * th;
        }
        u32 tex = sample_texture(tu, tv);
        int tr = tex & 0xFF, tg = (tex >> 8) & 0xFF, tb = (tex >> 16) & 0xFF, ta = tex >> 24;
        bool tcc = (c.tex0 >> 34) & 1;
        switch ((c.tex0 >> 35) & 3) {
            case 0:  // MODULATE
                r = clamp255((r * tr) >> 7); g = clamp255((g * tg) >> 7); b = clamp255((b * tb) >> 7);
                if (tcc) a = clamp255((a * ta) >> 7);
                break;
            case 1:  // DECAL
                r = tr; g = tg; b = tb;
                if (tcc) a = ta;
                break;
            case 2:  // HIGHLIGHT
                r = clamp255(((r * tr) >> 7) + a); g = clamp255(((g * tg) >> 7) + a); b = clamp255(((b * tb) >> 7) + a);
                if (tcc) a = clamp255(a + ta);
                break;
            case 3:  // HIGHLIGHT2
                r = clamp255(((r * tr) >> 7) + a); g = clamp255(((g * tg) >> 7) + a); b = clamp255(((b * tb) >> 7) + a);
                if (tcc) a = ta;
                break;
        }
    }
    if (prim & 0x20) {  // FGE
        int fr = fogcol_ & 0xFF, fg = (fogcol_ >> 8) & 0xFF, fb = (fogcol_ >> 16) & 0xFF;
        r = (fog * r + (255 - fog) * fr) >> 8;
        g = (fog * g + (255 - fog) * fg) >> 8;
        b = (fog * b + (255 - fog) * fb) >> 8;
    }

    // Tests
    u64 test = c.test;
    bool write_fb = true, write_z = !((c.zbuf >> 32) & 1), write_alpha = true;
    if (test & 1) {  // ATE
        int aref = (test >> 4) & 0xFF;
        bool pass;
        switch ((test >> 1) & 7) {
            case 0: pass = false; break;
            case 1: pass = true; break;
            case 2: pass = a < aref; break;
            case 3: pass = a <= aref; break;
            case 4: pass = a == aref; break;
            case 5: pass = a >= aref; break;
            case 6: pass = a > aref; break;
            default: pass = a != aref; break;
        }
        if (!pass) {
            switch ((test >> 12) & 3) {
                case 0: return;
                case 1: write_z = false; break;
                case 2: write_fb = false; break;
                case 3: write_z = false; write_alpha = false; break;
            }
        }
    }

    u32 fbp = (c.frame & 0x1FF) * 32, fbw = (c.frame >> 16) & 0x3F, fpsm = (c.frame >> 24) & 0x3F;
    u32 fbmsk = (u32)(c.frame >> 32);
    u32 dst = read_pixel(fpsm, fbp, fbw, x, y);
    bool fb16 = fpsm == PSMCT16 || fpsm == PSMCT16S || fpsm == PSMZ16 || fpsm == PSMZ16S;

    if (test & 0x4000) {  // DATE
        bool bit = fb16 ? (dst >> 15) & 1 : (dst >> 31) & 1;
        bool datm = (test >> 15) & 1;
        if (bit != datm) return;
    }

    if (test & 0x10000) {  // ZTE
        u32 zbp = (c.zbuf & 0x1FF) * 32, zpsm = ((c.zbuf >> 24) & 0xF) | 0x30;
        u32 zmax = zpsm == PSMZ32 ? 0xFFFFFFFF : (zpsm == PSMZ24 ? 0xFFFFFF : 0xFFFF);
        z = std::min(z, zmax);
        u32 zd = read_pixel(zpsm, zbp, fbw, x, y);
        bool pass;
        switch ((test >> 17) & 3) {
            case 0: pass = false; break;
            case 1: pass = true; break;
            case 2: pass = z >= zd; break;
            default: pass = z > zd; break;
        }
        if (!pass) return;
        if (write_z) write_pixel(zpsm, zbp, fbw, x, y, z);
    }
    if (!write_fb) return;

    int dr, dg, db, da;
    if (fb16) {
        dr = (dst & 0x1F) << 3; dg = ((dst >> 5) & 0x1F) << 3; db = ((dst >> 10) & 0x1F) << 3; da = (dst & 0x8000) ? 0x80 : 0;
    } else {
        dr = dst & 0xFF; dg = (dst >> 8) & 0xFF; db = (dst >> 16) & 0xFF;
        da = (fpsm == PSMCT24 || fpsm == PSMZ24) ? 0x80 : (dst >> 24);
    }

    if ((prim & 0x40) && !((pabe_ & 1) && !(a & 0x80))) {  // ABE
        u64 al = c.alpha;
        int sel_a = al & 3, sel_b = (al >> 2) & 3, sel_c = (al >> 4) & 3, sel_d = (al >> 6) & 3;
        int fix = (al >> 32) & 0xFF;
        int cs[3] = {r, g, b}, cd[3] = {dr, dg, db};
        int av = sel_c == 0 ? a : (sel_c == 1 ? da : fix);
        int out[3];
        for (int i = 0; i < 3; i++) {
            int A = sel_a == 0 ? cs[i] : (sel_a == 1 ? cd[i] : 0);
            int B = sel_b == 0 ? cs[i] : (sel_b == 1 ? cd[i] : 0);
            int D = sel_d == 0 ? cs[i] : (sel_d == 1 ? cd[i] : 0);
            out[i] = (((A - B) * av) >> 7) + D;
        }
        r = out[0]; g = out[1]; b = out[2];
    }
    if (dthe_ & 1) {
        static const int kDither[4][4] = {{-4, 0, -3, 1}, {2, -2, 3, -1}, {-3, 1, -4, 0}, {3, -1, 2, -2}};
        int dm = kDither[y & 3][x & 3];
        r += dm; g += dm; b += dm;
    }
    if (colclamp_ & 1) { r = clamp255(r); g = clamp255(g); b = clamp255(b); }
    else { r &= 0xFF; g &= 0xFF; b &= 0xFF; }
    if (c.fba & 1) a |= 0x80;

    u32 out;
    if (fb16) {
        out = (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10) | ((a & 0x80) ? 0x8000 : 0);
        u32 m = ((fbmsk >> 3) & 0x1F) | (((fbmsk >> 11) & 0x1F) << 5) | (((fbmsk >> 19) & 0x1F) << 10) |
                ((fbmsk >> 31) << 15);
        if (!write_alpha) m |= 0x8000;
        out = (out & ~m) | (dst & m);
    } else {
        out = (u32)r | ((u32)g << 8) | ((u32)b << 16) | ((u32)(a & 0xFF) << 24);
        u32 m = fbmsk;
        if (!write_alpha) m |= 0xFF000000;
        out = (out & ~m) | (dst & m);
    }
    write_pixel(fpsm, fbp, fbw, x, y, out);
    pixels_this_frame++;
}

static FORCE_INLINE u32 pack_rgba(int r, int g, int b, int a) {
    return (u32)clamp255(r) | ((u32)clamp255(g) << 8) | ((u32)clamp255(b) << 16) | ((u32)clamp255(a) << 24);
}

void GS::draw_point() {
    const Vertex& v = vq_[0];
    int x = v.x >> 4, y = v.y >> 4;
    u64 sc = cur_->scissor;
    if (x < (int)(sc & 0x7FF) || x > (int)((sc >> 16) & 0x7FF) || y < (int)((sc >> 32) & 0x7FF) ||
        y > (int)((sc >> 48) & 0x7FF))
        return;
    render_span_pixel(x, y, v.z, pack_rgba(v.r, v.g, v.b, v.a), v.s, v.t, v.q, v.fog, (cur_prim_ >> 8) & 1,
                      v.u / 16.0f, v.v / 16.0f);
}

void GS::draw_line() {
    const Vertex& a = vq_[0];
    const Vertex& b = vq_[1];
    u64 sc = cur_->scissor;
    int sx0 = sc & 0x7FF, sx1 = (sc >> 16) & 0x7FF, sy0 = (sc >> 32) & 0x7FF, sy1 = (sc >> 48) & 0x7FF;
    float x0 = a.x / 16.0f, y0 = a.y / 16.0f, x1 = b.x / 16.0f, y1 = b.y / 16.0f;
    int steps = (int)std::max(std::fabs(x1 - x0), std::fabs(y1 - y0));
    if (steps == 0) steps = 1;
    bool gouraud = (cur_prim_ >> 3) & 1;
    bool uvmode = (cur_prim_ >> 8) & 1;
    for (int i = 0; i < steps; i++) {
        float t = (float)i / steps;
        int x = (int)(x0 + (x1 - x0) * t), y = (int)(y0 + (y1 - y0) * t);
        if (x < sx0 || x > sx1 || y < sy0 || y > sy1) continue;
        u32 col = gouraud ? pack_rgba((int)(a.r + (b.r - a.r) * t), (int)(a.g + (b.g - a.g) * t),
                                      (int)(a.b + (b.b - a.b) * t), (int)(a.a + (b.a - a.a) * t))
                          : pack_rgba(b.r, b.g, b.b, b.a);
        u32 z = (u32)(a.z + ((double)b.z - a.z) * t);
        render_span_pixel(x, y, z, col, a.s + (b.s - a.s) * t, a.t + (b.t - a.t) * t, a.q + (b.q - a.q) * t,
                          (u8)(a.fog + (b.fog - a.fog) * t), uvmode, (a.u + (b.u - (float)a.u) * t) / 16.0f,
                          (a.v + (b.v - (float)a.v) * t) / 16.0f);
    }
}

void GS::draw_sprite() {
    Vertex a = vq_[0], b = vq_[1];
    u64 sc = cur_->scissor;
    int sx0 = sc & 0x7FF, sx1 = (sc >> 16) & 0x7FF, sy0 = (sc >> 32) & 0x7FF, sy1 = (sc >> 48) & 0x7FF;
    if (a.x > b.x) std::swap(a.x, b.x), std::swap(a.s, b.s), std::swap(a.u, b.u);
    if (a.y > b.y) std::swap(a.y, b.y), std::swap(a.t, b.t), std::swap(a.v, b.v);
    // Pixel centers: cover [ceil(x0), ceil(x1))
    int x0 = (a.x + 15) >> 4, x1 = (b.x + 15) >> 4, y0 = (a.y + 15) >> 4, y1 = (b.y + 15) >> 4;
    int cx0 = std::max(x0, sx0), cx1 = std::min(x1 - 1, sx1);
    int cy0 = std::max(y0, sy0), cy1 = std::min(y1 - 1, sy1);
    if (cx0 > cx1 || cy0 > cy1) return;
    float w = (b.x - a.x) / 16.0f, h = (b.y - a.y) / 16.0f;
    bool uvmode = (cur_prim_ >> 8) & 1;
    u32 col = pack_rgba(b.r, b.g, b.b, b.a);
    for (int y = cy0; y <= cy1; y++) {
        float ty = h > 0 ? ((y - a.y / 16.0f)) / h : 0;
        for (int x = cx0; x <= cx1; x++) {
            float tx = w > 0 ? ((x - a.x / 16.0f)) / w : 0;
            float u = (a.u + (b.u - (float)a.u) * tx) / 16.0f;
            float v = (a.v + (b.v - (float)a.v) * ty) / 16.0f;
            float s = a.s + (b.s - a.s) * tx, t = a.t + (b.t - a.t) * ty;
            render_span_pixel(x, y, b.z, col, s, t, b.q, b.fog, uvmode, u, v);
        }
    }
}

void GS::draw_triangle() {
    const Vertex* v[3] = {&vq_[0], &vq_[1], &vq_[2]};
    u64 sc = cur_->scissor;
    int sx0 = sc & 0x7FF, sx1 = (sc >> 16) & 0x7FF, sy0 = (sc >> 32) & 0x7FF, sy1 = (sc >> 48) & 0x7FF;

    // Edge functions in 12.4 fixed point (64-bit to avoid overflow).
    s64 x0 = v[0]->x, y0 = v[0]->y, x1 = v[1]->x, y1 = v[1]->y, x2 = v[2]->x, y2 = v[2]->y;
    s64 area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
    if (area == 0) return;
    if (area < 0) {  // make counter-clockwise
        std::swap(v[1], v[2]);
        std::swap(x1, x2);
        std::swap(y1, y2);
        area = -area;
    }
    int minx = (int)((std::min({x0, x1, x2}) + 15) >> 4), maxx = (int)(std::max({x0, x1, x2}) >> 4);
    int miny = (int)((std::min({y0, y1, y2}) + 15) >> 4), maxy = (int)(std::max({y0, y1, y2}) >> 4);
    minx = std::max(minx, sx0); maxx = std::min(maxx, sx1);
    miny = std::max(miny, sy0); maxy = std::min(maxy, sy1);
    if (minx > maxx || miny > maxy) return;

    bool gouraud = (cur_prim_ >> 3) & 1;
    bool uvmode = (cur_prim_ >> 8) & 1;
    bool tme = (cur_prim_ >> 4) & 1;
    double inv_area = 1.0 / (double)area;

    auto edge = [](s64 ax, s64 ay, s64 bx, s64 by, s64 px, s64 py) {
        return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
    };
    // Top-left fill rule bias
    auto bias = [](s64 ax, s64 ay, s64 bx, s64 by) {
        bool top_left = (ay == by && bx < ax) || (by < ay);
        return top_left ? 0 : -1;
    };
    s64 b0 = bias(x1, y1, x2, y2), b1 = bias(x2, y2, x0, y0), b2 = bias(x0, y0, x1, y1);

    for (int y = miny; y <= maxy; y++) {
        s64 py = (s64)y << 4;
        for (int x = minx; x <= maxx; x++) {
            s64 px = (s64)x << 4;
            s64 w0 = edge(x1, y1, x2, y2, px, py);
            s64 w1 = edge(x2, y2, x0, y0, px, py);
            s64 w2 = edge(x0, y0, x1, y1, px, py);
            if (w0 + b0 < 0 || w1 + b1 < 0 || w2 + b2 < 0) continue;
            double l0 = w0 * inv_area, l1 = w1 * inv_area, l2 = w2 * inv_area;
            u32 z = (u32)std::min(4294967295.0, std::max(0.0, l0 * v[0]->z + l1 * v[1]->z + l2 * v[2]->z));
            u32 col;
            if (gouraud) {
                col = pack_rgba((int)(l0 * v[0]->r + l1 * v[1]->r + l2 * v[2]->r + 0.5),
                                (int)(l0 * v[0]->g + l1 * v[1]->g + l2 * v[2]->g + 0.5),
                                (int)(l0 * v[0]->b + l1 * v[1]->b + l2 * v[2]->b + 0.5),
                                (int)(l0 * v[0]->a + l1 * v[1]->a + l2 * v[2]->a + 0.5));
            } else {
                const Vertex& last = vq_[2];
                col = pack_rgba(last.r, last.g, last.b, last.a);
            }
            float s = 0, t = 0, q = 1, u = 0, vv = 0;
            if (tme) {
                if (uvmode) {
                    u = (float)(l0 * v[0]->u + l1 * v[1]->u + l2 * v[2]->u) / 16.0f;
                    vv = (float)(l0 * v[0]->v + l1 * v[1]->v + l2 * v[2]->v) / 16.0f;
                } else {
                    s = (float)(l0 * v[0]->s + l1 * v[1]->s + l2 * v[2]->s);
                    t = (float)(l0 * v[0]->t + l1 * v[1]->t + l2 * v[2]->t);
                    q = (float)(l0 * v[0]->q + l1 * v[1]->q + l2 * v[2]->q);
                }
            }
            u8 fog = (u8)(l0 * v[0]->fog + l1 * v[1]->fog + l2 * v[2]->fog);
            render_span_pixel(x, y, z, col, s, t, q, fog, uvmode, u, vv);
        }
    }
}

// ---------------- Display output ----------------
bool GS::get_display(std::vector<u32>& out, int& width, int& height) {
    int circuit = (pmode_ & 1) ? 0 : ((pmode_ & 2) ? 1 : -1);
    if (circuit < 0) return false;
    u64 fb = dispfb_[circuit], disp = display_[circuit];
    u32 fbp = (fb & 0x1FF) * 32, fbw = (fb >> 9) & 0x3F, psm = (fb >> 15) & 0x1F;
    u32 dbx = (fb >> 32) & 0x7FF, dby = (fb >> 43) & 0x7FF;
    u32 magh = ((disp >> 23) & 15) + 1, magv = ((disp >> 27) & 3) + 1;
    u32 dw = ((disp >> 32) & 0xFFF) + 1, dh = ((disp >> 44) & 0x7FF) + 1;
    width = (int)(dw / magh);
    height = (int)(dh / magv);
    bool interlaced = smode2_ & 1, frame_mode = (smode2_ >> 1) & 1;
    if (interlaced && frame_mode) height /= 2;
    if (width <= 0 || height <= 0 || width > 2048 || height > 2048) return false;
    out.resize((size_t)width * height);
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            u32 c = read_pixel(psm, fbp, fbw, dbx + x, dby + y);
            if (psm == PSMCT16 || psm == PSMCT16S) {
                c = ((c & 0x1F) << 3) | (((c >> 5) & 0x1F) << 11) | (((c >> 10) & 0x1F) << 19);
            }
            out[(size_t)y * width + x] = c | 0xFF000000;
        }
    }
    return true;
}
