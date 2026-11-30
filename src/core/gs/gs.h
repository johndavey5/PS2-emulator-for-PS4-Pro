#pragma once
#include "common/types.h"
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

struct Intc;

// PS2 Graphics Synthesizer: 4 MiB embedded VRAM, drawing environment registers,
// host<->local transfers, a rasterizer and the CRT display circuit.
class GS {
public:
    enum PSM : u32 {
        PSMCT32 = 0x00, PSMCT24 = 0x01, PSMCT16 = 0x02, PSMCT16S = 0x0A,
        PSMT8 = 0x13, PSMT4 = 0x14, PSMT8H = 0x1B, PSMT4HL = 0x24, PSMT4HH = 0x2C,
        PSMZ32 = 0x30, PSMZ24 = 0x31, PSMZ16 = 0x32, PSMZ16S = 0x3A,
    };
    static constexpr u32 kVramSize = 4 * 1024 * 1024;

    explicit GS(Intc& intc);
    ~GS();
    void reset();
    // Runs drawing on a worker thread (second CPU core). sync() waits until it caught up.
    void set_threaded(bool on);
    bool threaded() const { return threaded_; }
    void sync();

    // Privileged registers (0x12000000 range).
    u64 read_priv(u32 addr);
    void write_priv(u32 addr, u64 value);
    void write_priv32(u32 addr, u32 value);

    // General registers (from GIF: PACKED/REGLIST/A+D).
    void write_reg(u32 reg, u64 value);
    void write_packed(u32 reg, const u128& data);
    void write_hwreg(u64 data);  // IMAGE mode transfers (host -> local)
    bool read_hwreg(u64& out);   // local -> host transfers

    void vblank_start();
    void vblank_end();
    bool odd_field() const { return (csr_ >> 13) & 1; }

    // Produces the visible frame as RGBA8888 (returns false when display is off).
    bool get_display(std::vector<u32>& out, int& width, int& height);

    // Swizzled VRAM accessors (addresses in VRAM block/pixel units).
    static u32 addr32(u32 bp, u32 bw, u32 x, u32 y);    // word index
    static u32 addr16(u32 bp, u32 bw, u32 x, u32 y);    // halfword index
    static u32 addr16s(u32 bp, u32 bw, u32 x, u32 y);
    static u32 addr8(u32 bp, u32 bw, u32 x, u32 y);     // byte index
    static u32 addr4(u32 bp, u32 bw, u32 x, u32 y);     // nibble index
    static u32 addrz32(u32 bp, u32 bw, u32 x, u32 y);
    static u32 addrz16(u32 bp, u32 bw, u32 x, u32 y);
    static u32 addrz16s(u32 bp, u32 bw, u32 x, u32 y);

    u32 read_pixel(u32 psm, u32 bp, u32 bw, u32 x, u32 y);
    void write_pixel(u32 psm, u32 bp, u32 bw, u32 x, u32 y, u32 v);

    u8* vram() { return vram_.get(); }

    // Statistics for the performance overlay.
    u32 prims_this_frame = 0;
    u32 pixels_this_frame = 0;

private:
    void exec_reg(u32 reg, u64 value);
    void exec_packed(u32 reg, const u128& data);
    void exec_hwreg(u64 data);

    struct Cmd {
        enum Kind : u32 { Reg, Packed, Hwreg } kind;
        u32 reg;
        u128 data;
    };
    static constexpr u64 kQueueSize = 1 << 17;
    void push(Cmd::Kind kind, u32 reg, const u128& d);
    void worker();
    std::vector<Cmd> queue_;
    alignas(64) std::atomic<u64> head_{0};
    alignas(64) std::atomic<u64> tail_{0};
    std::atomic<bool> quit_{false}, worker_sleeping_{false};
    bool threaded_ = false;
    std::thread thread_;
    std::mutex mu_;
    std::condition_variable cv_;

    struct Vertex {
        s32 x, y;       // 12.4 fixed point, window relative
        u32 z;
        u8 r, g, b, a;
        float s, t, q;
        u32 u, v;       // 10.4 fixed
        u8 fog;
    };
    struct Context {
        u64 tex0, tex1, tex2, clamp, xyoffset, miptbp1, miptbp2, scissor, alpha, test, fba, frame, zbuf;
    };

    void vertex_kick(bool draw);
    void draw_point();
    void draw_line();
    void draw_triangle();
    void draw_sprite();
    void render_span_pixel(int x, int y, u32 z, u32 rgba, float s, float t, float q, u8 fog, bool use_uv,
                           float u, float v);
    u32 sample_texture(float u, float v);  // u, v in texels
    u32 fetch_texel(int u, int v);
    u32 lookup_clut(u32 index);
    void load_clut(u64 tex0);
    void begin_transfer();
    void local_to_local();
    u32 expand16(u16 c) const;

    Intc& intc_;
    std::unique_ptr<u8[]> vram_;

    // Privileged registers
    u64 pmode_ = 0, smode1_ = 0, smode2_ = 0, srfsh_ = 0, synch1_ = 0, synch2_ = 0, syncv_ = 0;
    u64 dispfb_[2] = {}, display_[2] = {}, extbuf_ = 0, extdata_ = 0, extwrite_ = 0, bgcolor_ = 0;
    u64 csr_ = 0, imr_ = 0xFF00, busdir_ = 0, siglblid_ = 0;

    // General registers
    u64 prim_ = 0, prmode_ = 0, prmodecont_ = 1, rgbaq_ = 0, st_ = 0, uv_ = 0, fog_ = 0;
    u64 texclut_ = 0, scanmsk_ = 0, texa_ = 0, fogcol_ = 0, dimx_ = 0, dthe_ = 0, colclamp_ = 1, pabe_ = 0;
    u64 bitbltbuf_ = 0, trxpos_ = 0, trxreg_ = 0, trxdir_ = 3;
    Context ctx_[2] = {};
    float q_ = 1.0f;

    // Vertex queue
    Vertex vq_[3];
    int vcount_ = 0;
    // Active per-draw state
    const Context* cur_ = nullptr;
    u64 cur_prim_ = 0;

    // CLUT buffer (512 x 16-bit, hardware layout)
    u16 clut_[512] = {};
    u32 cbp0_ = 0, cbp1_ = 0;

    // Transfer state
    u32 trx_x_ = 0, trx_y_ = 0;
    bool trx_active_ = false;
    std::vector<u8> trx_partial_;  // leftover bytes for 24-bit / 4-bit formats
};
