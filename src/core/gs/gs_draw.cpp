// Software rasterizer for the GS. Reference implementation; a GPU backend
// will replace it on PS4 for full-speed rendering.
#include "gs.h"
#include <algorithm>
#include <cmath>

static FORCE_INLINE int clamp255(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }

u32 GS::Raster::fetch_texel(int u, int v) {
    u64 tex0 = j_.ctx.tex0;
    u64 clamp = j_.ctx.clamp;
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
    u32 raw = gs_.read_pixel(psm, tbp, tbw, (u32)u, (u32)v);
    switch (psm) {
        case PSMCT32: case PSMZ32: return raw;
        case PSMCT24: case PSMZ24: {
            bool aem = (j_.texa >> 15) & 1;
            u32 a = (aem && raw == 0) ? 0 : (j_.texa & 0xFF);
            return raw | (a << 24);
        }
        case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: return expand16((u16)raw);
        default: return lookup_clut(raw);
    }
}

u32 GS::Raster::sample_texture(float u, float v) {
    bool bilinear = (j_.ctx.tex1 >> 5) & 1;  // MMAG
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

void GS::Raster::render_span_pixel(int x, int y, u32 z, u32 rgba, float s, float t, float q, u8 fog, bool use_uv,
                           float u, float v) {
    const Context& c = j_.ctx;
    u64 prim = j_.prim;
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
        int fr = j_.fogcol & 0xFF, fg = (j_.fogcol >> 8) & 0xFF, fb = (j_.fogcol >> 16) & 0xFF;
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
    bool fb16 = fpsm == PSMCT16 || fpsm == PSMCT16S || fpsm == PSMZ16 || fpsm == PSMZ16S;
    // Compute the frame buffer address once; read and write through it.
    u32* fp32 = nullptr;
    u16* fp16 = nullptr;
    switch (fpsm) {
        case PSMCT32: case PSMCT24: fp32 = (u32*)gs_.vram_.get() + addr32(fbp, fbw, x, y); break;
        case PSMZ32: case PSMZ24: fp32 = (u32*)gs_.vram_.get() + addrz32(fbp, fbw, x, y); break;
        case PSMCT16: fp16 = (u16*)gs_.vram_.get() + addr16(fbp, fbw, x, y); break;
        case PSMCT16S: fp16 = (u16*)gs_.vram_.get() + addr16s(fbp, fbw, x, y); break;
        case PSMZ16: fp16 = (u16*)gs_.vram_.get() + addrz16(fbp, fbw, x, y); break;
        case PSMZ16S: fp16 = (u16*)gs_.vram_.get() + addrz16s(fbp, fbw, x, y); break;
    }
    u32 dst = fp32 ? (fpsm == PSMCT24 || fpsm == PSMZ24 ? (*fp32 & 0xFFFFFF) : *fp32) : fp16 ? *fp16 : gs_.read_pixel(fpsm, fbp, fbw, x, y);

    if (test & 0x4000) {  // DATE
        bool bit = fb16 ? (dst >> 15) & 1 : (dst >> 31) & 1;
        bool datm = (test >> 15) & 1;
        if (bit != datm) return;
    }

    if (test & 0x10000) {  // ZTE
        u32 zbp = (c.zbuf & 0x1FF) * 32, zpsm = ((c.zbuf >> 24) & 0xF) | 0x30;
        u32 zmax = zpsm == PSMZ32 ? 0xFFFFFFFF : (zpsm == PSMZ24 ? 0xFFFFFF : 0xFFFF);
        z = std::min(z, zmax);
        u32* zp32 = nullptr;
        u16* zp16 = nullptr;
        if (zpsm == PSMZ32 || zpsm == PSMZ24) zp32 = (u32*)gs_.vram_.get() + addrz32(zbp, fbw, x, y);
        else zp16 = (u16*)gs_.vram_.get() + (zpsm == PSMZ16 ? addrz16(zbp, fbw, x, y) : addrz16s(zbp, fbw, x, y));
        u32 zd = zp32 ? (zpsm == PSMZ24 ? (*zp32 & 0xFFFFFF) : *zp32) : *zp16;
        bool pass;
        switch ((test >> 17) & 3) {
            case 0: pass = false; break;
            case 1: pass = true; break;
            case 2: pass = z >= zd; break;
            default: pass = z > zd; break;
        }
        if (!pass) return;
        if (write_z) {
            if (zp32) *zp32 = zpsm == PSMZ24 ? ((*zp32 & 0xFF000000) | (z & 0xFFFFFF)) : z;
            else *zp16 = (u16)z;
        }
    }
    if (!write_fb) return;

    int dr, dg, db, da;
    if (fb16) {
        dr = (dst & 0x1F) << 3; dg = ((dst >> 5) & 0x1F) << 3; db = ((dst >> 10) & 0x1F) << 3; da = (dst & 0x8000) ? 0x80 : 0;
    } else {
        dr = dst & 0xFF; dg = (dst >> 8) & 0xFF; db = (dst >> 16) & 0xFF;
        da = (fpsm == PSMCT24 || fpsm == PSMZ24) ? 0x80 : (dst >> 24);
    }

    if ((prim & 0x40) && !((j_.pabe & 1) && !(a & 0x80))) {  // ABE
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
    if (j_.dthe & 1) {
        static const int kDither[4][4] = {{-4, 0, -3, 1}, {2, -2, 3, -1}, {-3, 1, -4, 0}, {3, -1, 2, -2}};
        int dm = kDither[y & 3][x & 3];
        r += dm; g += dm; b += dm;
    }
    if (j_.colclamp & 1) { r = clamp255(r); g = clamp255(g); b = clamp255(b); }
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
    if (fp32) *fp32 = (fpsm == PSMCT24 || fpsm == PSMZ24) ? ((*fp32 & 0xFF000000) | (out & 0xFFFFFF)) : out;
    else if (fp16) *fp16 = (u16)out;
    else gs_.write_pixel(fpsm, fbp, fbw, x, y, out);
    pixels++;
}

static FORCE_INLINE u32 pack_rgba(int r, int g, int b, int a) {
    return (u32)clamp255(r) | ((u32)clamp255(g) << 8) | ((u32)clamp255(b) << 16) | ((u32)clamp255(a) << 24);
}

void GS::Raster::draw_point() {
    const Vertex& v = j_.v[0];
    int x = v.x >> 4, y = v.y >> 4;
    u64 sc = j_.ctx.scissor;
    if (x < (int)(sc & 0x7FF) || x > (int)((sc >> 16) & 0x7FF) || y < (int)((sc >> 32) & 0x7FF) ||
        y > (int)((sc >> 48) & 0x7FF) || !owns(y))
        return;
    render_span_pixel(x, y, v.z, pack_rgba(v.r, v.g, v.b, v.a), v.s, v.t, v.q, v.fog, (j_.prim >> 8) & 1,
                      v.u / 16.0f, v.v / 16.0f);
}

void GS::Raster::draw_line() {
    const Vertex& a = j_.v[0];
    const Vertex& b = j_.v[1];
    u64 sc = j_.ctx.scissor;
    int sx0 = sc & 0x7FF, sx1 = (sc >> 16) & 0x7FF, sy0 = (sc >> 32) & 0x7FF, sy1 = (sc >> 48) & 0x7FF;
    float x0 = a.x / 16.0f, y0 = a.y / 16.0f, x1 = b.x / 16.0f, y1 = b.y / 16.0f;
    int steps = (int)std::max(std::fabs(x1 - x0), std::fabs(y1 - y0));
    if (steps == 0) steps = 1;
    bool gouraud = (j_.prim >> 3) & 1;
    bool uvmode = (j_.prim >> 8) & 1;
    for (int i = 0; i < steps; i++) {
        float t = (float)i / steps;
        int x = (int)(x0 + (x1 - x0) * t), y = (int)(y0 + (y1 - y0) * t);
        if (x < sx0 || x > sx1 || y < sy0 || y > sy1 || !owns(y)) continue;
        u32 col = gouraud ? pack_rgba((int)(a.r + (b.r - a.r) * t), (int)(a.g + (b.g - a.g) * t),
                                      (int)(a.b + (b.b - a.b) * t), (int)(a.a + (b.a - a.a) * t))
                          : pack_rgba(b.r, b.g, b.b, b.a);
        u32 z = (u32)(a.z + ((double)b.z - a.z) * t);
        render_span_pixel(x, y, z, col, a.s + (b.s - a.s) * t, a.t + (b.t - a.t) * t, a.q + (b.q - a.q) * t,
                          (u8)(a.fog + (b.fog - a.fog) * t), uvmode, (a.u + (b.u - (float)a.u) * t) / 16.0f,
                          (a.v + (b.v - (float)a.v) * t) / 16.0f);
    }
}

void GS::Raster::draw_sprite() {
    Vertex a = j_.v[0], b = j_.v[1];
    u64 sc = j_.ctx.scissor;
    int sx0 = sc & 0x7FF, sx1 = (sc >> 16) & 0x7FF, sy0 = (sc >> 32) & 0x7FF, sy1 = (sc >> 48) & 0x7FF;
    if (a.x > b.x) std::swap(a.x, b.x), std::swap(a.s, b.s), std::swap(a.u, b.u);
    if (a.y > b.y) std::swap(a.y, b.y), std::swap(a.t, b.t), std::swap(a.v, b.v);
    // Pixel centers: cover [ceil(x0), ceil(x1))
    int x0 = (a.x + 15) >> 4, x1 = (b.x + 15) >> 4, y0 = (a.y + 15) >> 4, y1 = (b.y + 15) >> 4;
    int cx0 = std::max(x0, sx0), cx1 = std::min(x1 - 1, sx1);
    int cy0 = std::max(y0, sy0), cy1 = std::min(y1 - 1, sy1);
    if (cx0 > cx1 || cy0 > cy1) return;
    float w = (b.x - a.x) / 16.0f, h = (b.y - a.y) / 16.0f;
    bool uvmode = (j_.prim >> 8) & 1;
    u32 col = pack_rgba(b.r, b.g, b.b, b.a);
    for (int y = cy0; y <= cy1; y++) {
        if (!owns(y)) continue;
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

void GS::Raster::draw_triangle() {
    const Vertex* v[3] = {&j_.v[0], &j_.v[1], &j_.v[2]};
    u64 sc = j_.ctx.scissor;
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

    bool gouraud = (j_.prim >> 3) & 1;
    bool uvmode = (j_.prim >> 8) & 1;
    bool tme = (j_.prim >> 4) & 1;
    bool fge = (j_.prim >> 5) & 1;

    // Edge i: E(px,py) = A*px + B*py + C, with E >= 0 (plus top-left bias) inside.
    struct Edge { s64 A, B, C, bias; };
    auto make_edge = [](s64 ax, s64 ay, s64 bx, s64 by) {
        Edge e;
        e.A = -(by - ay);
        e.B = (bx - ax);
        e.C = -(e.A * ax + e.B * ay);
        bool top_left = (ay == by && bx < ax) || (by < ay);
        e.bias = top_left ? 0 : -1;
        return e;
    };
    Edge E[3] = {make_edge(x1, y1, x2, y2), make_edge(x2, y2, x0, y0), make_edge(x0, y0, x1, y1)};

    // Attribute interpolation via barycentric weights l1, l2 (l0 = 1 - l1 - l2), stepped per x.
    double inv_area = 1.0 / (double)area;
    double dl1dx = (double)(E[1].A * 16) * inv_area, dl2dx = (double)(E[2].A * 16) * inv_area;
    const Vertex& V0 = *v[0];
    const Vertex& V1 = *v[1];
    const Vertex& V2 = *v[2];
    auto d = [](double a, double b) { return b - a; };
    double z0 = V0.z, dz1 = d(V0.z, V1.z), dz2 = d(V0.z, V2.z);
    double c0[4] = {(double)V0.r, (double)V0.g, (double)V0.b, (double)V0.a};
    double c1[4] = {d(V0.r, V1.r), d(V0.g, V1.g), d(V0.b, V1.b), d(V0.a, V1.a)};
    double c2[4] = {d(V0.r, V2.r), d(V0.g, V2.g), d(V0.b, V2.b), d(V0.a, V2.a)};
    double t0[3], t1[3], t2[3];  // s,t,q or u,v
    if (uvmode) {
        t0[0] = V0.u; t1[0] = d(V0.u, V1.u); t2[0] = d(V0.u, V2.u);
        t0[1] = V0.v; t1[1] = d(V0.v, V1.v); t2[1] = d(V0.v, V2.v);
        t0[2] = 1; t1[2] = 0; t2[2] = 0;
    } else {
        t0[0] = V0.s; t1[0] = d(V0.s, V1.s); t2[0] = d(V0.s, V2.s);
        t0[1] = V0.t; t1[1] = d(V0.t, V1.t); t2[1] = d(V0.t, V2.t);
        t0[2] = V0.q; t1[2] = d(V0.q, V1.q); t2[2] = d(V0.q, V2.q);
    }
    double f0 = V0.fog, f1 = d(V0.fog, V1.fog), f2 = d(V0.fog, V2.fog);
    u32 flat = pack_rgba(j_.v[2].r, j_.v[2].g, j_.v[2].b, j_.v[2].a);

    for (int y = miny; y <= maxy; y++) {
        if (!owns(y)) continue;
        s64 py = (s64)y << 4;
        // Exact covered x-range on this row: intersect the half-planes of the three edges.
        int xa = minx, xb = maxx;
        for (const Edge& e : E) {
            s64 row = e.B * py + e.C + e.bias;  // need A*px + row >= 0, px = 16x
            s64 a16 = e.A * 16;
            if (a16 == 0) {
                if (row < 0) { xa = 1; xb = 0; }
            } else if (a16 > 0) {  // x >= ceil(-row / a16)
                s64 num = -row;
                s64 xmin = num >= 0 ? (num + a16 - 1) / a16 : -((-num) / a16);
                if (xmin > xa) xa = (int)std::min<s64>(xmin, (s64)maxx + 1);
            } else {  // x <= floor(row / -a16)
                s64 den = -a16;
                s64 xmax = row >= 0 ? row / den : -((-row + den - 1) / den);
                if (xmax < xb) xb = (int)std::max<s64>(xmax, (s64)minx - 1);
            }
        }
        if (xa > xb) continue;
        s64 pxa = (s64)xa << 4;
        double l1 = (double)(E[1].A * pxa + E[1].B * py + E[1].C) * inv_area;
        double l2 = (double)(E[2].A * pxa + E[2].B * py + E[2].C) * inv_area;
        for (int x = xa; x <= xb; x++, l1 += dl1dx, l2 += dl2dx) {
            double zz = z0 + dz1 * l1 + dz2 * l2;
            u32 z = (u32)std::min(4294967295.0, std::max(0.0, zz));
            u32 col = gouraud ? pack_rgba((int)(c0[0] + c1[0] * l1 + c2[0] * l2 + 0.5), (int)(c0[1] + c1[1] * l1 + c2[1] * l2 + 0.5),
                                          (int)(c0[2] + c1[2] * l1 + c2[2] * l2 + 0.5), (int)(c0[3] + c1[3] * l1 + c2[3] * l2 + 0.5))
                              : flat;
            float s = 0, t = 0, q = 1, u = 0, vv = 0;
            if (tme) {
                if (uvmode) {
                    u = (float)(t0[0] + t1[0] * l1 + t2[0] * l2) / 16.0f;
                    vv = (float)(t0[1] + t1[1] * l1 + t2[1] * l2) / 16.0f;
                } else {
                    s = (float)(t0[0] + t1[0] * l1 + t2[0] * l2);
                    t = (float)(t0[1] + t1[1] * l1 + t2[1] * l2);
                    q = (float)(t0[2] + t1[2] * l1 + t2[2] * l2);
                }
            }
            u8 fog = fge ? (u8)(f0 + f1 * l1 + f2 * l2) : 0;
            render_span_pixel(x, y, z, col, s, t, q, fog, uvmode, u, vv);
        }
    }
}


u32 GS::Raster::expand16(u16 c) const {
    u32 r = (c & 0x1F) << 3, g = ((c >> 5) & 0x1F) << 3, b = ((c >> 10) & 0x1F) << 3;
    u32 rgb = r | (g << 8) | (b << 16);
    u32 a;
    bool aem = (j_.texa >> 15) & 1;
    if (c & 0x8000) a = (j_.texa >> 32) & 0xFF;
    else a = (aem && rgb == 0) ? 0 : (j_.texa & 0xFF);
    return rgb | (a << 24);
}

u32 GS::Raster::lookup_clut(u32 index) {
    u64 tex0 = j_.ctx.tex0;
    u32 psm = (tex0 >> 20) & 0x3F;
    u32 cpsm = (tex0 >> 51) & 0xF;
    u32 csa = (tex0 >> 56) & 0x1F;
    bool t4 = psm == PSMT4 || psm == PSMT4HL || psm == PSMT4HH;
    if (cpsm == PSMCT32 || cpsm == PSMCT24) {
        u32 i = t4 ? ((csa & 15) * 16 + index) & 255 : index & 255;
        u32 c = gs_.clut_[i] | ((u32)gs_.clut_[i + 256] << 16);
        if (cpsm == PSMCT24) {
            bool aem = (j_.texa >> 15) & 1;
            c = (c & 0xFFFFFF) | ((aem && (c & 0xFFFFFF) == 0) ? 0 : ((u32)(j_.texa & 0xFF) << 24));
        }
        return c;
    }
    u32 i = t4 ? (csa * 16 + index) & 511 : index & 255;
    return expand16(gs_.clut_[i]);
}

void GS::Raster::run() {
    switch (j_.type) {
        case 0: draw_point(); break;
        case 1: draw_line(); break;
        case 2: draw_triangle(); break;
        default: draw_sprite(); break;
    }
}

// ---------------- Display output ----------------
bool GS::get_display(std::vector<u32>& out, int& width, int& height) {
    sync();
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
