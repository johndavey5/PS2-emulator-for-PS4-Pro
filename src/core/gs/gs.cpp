#include "gs.h"
#include "core/intc.h"
#include "common/log.h"
#include <algorithm>
#include <cmath>
#include <chrono>

GS::GS(Intc& intc) : intc_(intc), vram_(new u8[kVramSize]()) { reset(); }

GS::~GS() { set_threaded(false); }

void GS::reset() {
    sync();
    std::memset(vram_.get(), 0, kVramSize);
    pmode_ = smode1_ = smode2_ = 0;
    dispfb_[0] = dispfb_[1] = display_[0] = display_[1] = 0;
    csr_ = 0;
    imr_ = 0xFF00;
    prim_ = 0;
    prmodecont_ = 1;
    vcount_ = 0;
    trxdir_ = 3;
    trx_active_ = false;
    for (auto& c : ctx_) c = Context();
    std::memset(clut_, 0, sizeof(clut_));
}

// ---------------- Privileged registers ----------------
u64 GS::read_priv(u32 addr) {
    switch (addr & 0x13F0) {
        case 0x1000: return csr_ | (0x55ull << 24) | (0x1Bull << 16) | (1ull << 14);  // ID/REV, FIFO empty
        case 0x1010: return imr_;
        case 0x1040: return busdir_;
        case 0x1080: return siglblid_;
        case 0x0000: return pmode_;
        case 0x0020: return smode2_;
        case 0x0070: return dispfb_[0];
        case 0x0080: return display_[0];
        case 0x0090: return dispfb_[1];
        case 0x00A0: return display_[1];
        default: return 0;
    }
}

void GS::write_priv(u32 addr, u64 v) {
    switch (addr & 0x13F0) {
        case 0x0000: pmode_ = v; break;
        case 0x0010: smode1_ = v; break;
        case 0x0020: smode2_ = v; break;
        case 0x0030: srfsh_ = v; break;
        case 0x0040: synch1_ = v; break;
        case 0x0050: synch2_ = v; break;
        case 0x0060: syncv_ = v; break;
        case 0x0070: dispfb_[0] = v; break;
        case 0x0080: display_[0] = v; break;
        case 0x0090: dispfb_[1] = v; break;
        case 0x00A0: display_[1] = v; break;
        case 0x00B0: extbuf_ = v; break;
        case 0x00C0: extdata_ = v; break;
        case 0x00D0: extwrite_ = v; break;
        case 0x00E0: bgcolor_ = v; break;
        case 0x1000:
            if (v & 0x200) sync();
            if (v & 0x200) {  // RESET
                vcount_ = 0;
                trx_active_ = false;
                csr_ = 0;
            }
            csr_ &= ~(v & 0x1F);  // write 1 to clear interrupt flags
            break;
        case 0x1010: imr_ = v & 0x7F00; break;
        case 0x1040: busdir_ = v; break;
        case 0x1080: siglblid_ = v; break;
        default: break;
    }
}

void GS::write_priv32(u32 addr, u32 value) {
    u64 cur = read_priv(addr & ~7u);
    if (addr & 4) cur = (cur & 0xFFFFFFFFull) | ((u64)value << 32);
    else cur = (cur & ~0xFFFFFFFFull) | value;
    if ((addr & 0x13F0) == 0x1000) {  // CSR: don't re-apply read-only ID bits
        write_priv(addr & ~7u, (addr & 4) ? 0 : value);
        return;
    }
    write_priv(addr & ~7u, cur);
}

void GS::vblank_start() {
    csr_ |= 8;  // VSINT
    csr_ ^= 1ull << 13;  // FIELD
    if (!(imr_ & 0x800)) intc_.raise(Intc::GS);
}

void GS::vblank_end() {}

// ---------------- General registers ----------------
void GS::exec_packed(u32 reg, const u128& d) {
    switch (reg) {
        case 0x01:  // RGBAQ: Q comes from the last ST
            rgbaq_ = (d.w[0] & 0xFF) | ((u64)(d.w[1] & 0xFF) << 8) | ((u64)(d.w[2] & 0xFF) << 16) |
                     ((u64)(d.w[3] & 0xFF) << 24);
            {
                u32 qb;
                std::memcpy(&qb, &q_, 4);
                rgbaq_ |= (u64)qb << 32;
            }
            break;
        case 0x02:
            st_ = d.d[0];
            std::memcpy(&q_, &d.w[2], 4);
            break;
        case 0x03: uv_ = (d.w[0] & 0x3FFF) | ((u64)(d.w[1] & 0x3FFF) << 16); break;
        case 0x04: {  // XYZF2 / XYZF3 (ADC bit 111)
            u64 v = (d.w[0] & 0xFFFF) | ((u64)(d.w[1] & 0xFFFF) << 16) | ((u64)((d.w[2] >> 4) & 0xFFFFFF) << 32) |
                    ((u64)((d.w[3] >> 4) & 0xFF) << 56);
            exec_reg((d.w[3] >> 15) & 1 ? 0x0C : 0x04, v);
            break;
        }
        case 0x05: {  // XYZ2 / XYZ3
            u64 v = (d.w[0] & 0xFFFF) | ((u64)(d.w[1] & 0xFFFF) << 16) | ((u64)d.w[2] << 32);
            exec_reg((d.w[3] >> 15) & 1 ? 0x0D : 0x05, v);
            break;
        }
        case 0x0A: exec_reg(0x0A, (u64)((d.w[3] >> 4) & 0xFF) << 56); break;
        case 0x0E: exec_reg(d.w[2] & 0xFF, d.d[0]); break;  // A+D
        case 0x0F: break;                                    // NOP
        default: exec_reg(reg, d.d[0]); break;
    }
}

void GS::exec_reg(u32 reg, u64 v) {
    switch (reg) {
        case 0x00:
            prim_ = v;
            vcount_ = 0;
            break;
        case 0x01: rgbaq_ = v; break;
        case 0x02: st_ = v; break;
        case 0x03: uv_ = v; break;
        case 0x04: case 0x0C: {
            fog_ = v & 0xFF00000000000000ull;
            u64 xyz = (v & 0xFFFFFFFFull) | ((v & 0x00FFFFFF00000000ull));
            // Store as XYZ with 24-bit Z
            vq_[vcount_ < 3 ? vcount_ : 2] = Vertex();
            (void)xyz;
            Vertex& vx = vq_[std::min(vcount_, 2)];
            vx.x = (s32)(v & 0xFFFF);
            vx.y = (s32)((v >> 16) & 0xFFFF);
            vx.z = (u32)((v >> 32) & 0xFFFFFF);
            vx.fog = (u8)(v >> 56);
            vertex_kick(reg == 0x04);
            break;
        }
        case 0x05: case 0x0D: {
            Vertex& vx = vq_[std::min(vcount_, 2)];
            vx.x = (s32)(v & 0xFFFF);
            vx.y = (s32)((v >> 16) & 0xFFFF);
            vx.z = (u32)(v >> 32);
            vx.fog = (u8)(fog_ >> 56);
            vertex_kick(reg == 0x05);
            break;
        }
        case 0x06: case 0x07: {
            Context& c = ctx_[reg - 0x06];
            c.tex0 = v;
            load_clut(v);
            break;
        }
        case 0x08: case 0x09: ctx_[reg - 0x08].clamp = v; break;
        case 0x0A: fog_ = v; break;
        case 0x14: case 0x15: ctx_[reg - 0x14].tex1 = v; break;
        case 0x16: case 0x17: {
            // TEX2 updates only the CLUT-related fields of TEX0.
            Context& c = ctx_[reg - 0x16];
            const u64 mask = 0xFFFFFFE003F00000ull;  // PSM + CBP/CPSM/CSM/CSA/CLD
            c.tex0 = (c.tex0 & ~mask) | (v & mask);
            load_clut(c.tex0);
            break;
        }
        case 0x18: case 0x19: ctx_[reg - 0x18].xyoffset = v; break;
        case 0x1A: prmodecont_ = v; break;
        case 0x1B: prmode_ = v; break;
        case 0x1C: texclut_ = v; break;
        case 0x22: scanmsk_ = v; break;
        case 0x34: case 0x35: ctx_[reg - 0x34].miptbp1 = v; break;
        case 0x36: case 0x37: ctx_[reg - 0x36].miptbp2 = v; break;
        case 0x3B: texa_ = v; break;
        case 0x3D: fogcol_ = v; break;
        case 0x3F: break;  // TEXFLUSH
        case 0x40: case 0x41: ctx_[reg - 0x40].scissor = v; break;
        case 0x42: case 0x43: ctx_[reg - 0x42].alpha = v; break;
        case 0x44: dimx_ = v; break;
        case 0x45: dthe_ = v; break;
        case 0x46: colclamp_ = v; break;
        case 0x47: case 0x48: ctx_[reg - 0x47].test = v; break;
        case 0x49: pabe_ = v; break;
        case 0x4A: case 0x4B: ctx_[reg - 0x4A].fba = v; break;
        case 0x4C: case 0x4D: ctx_[reg - 0x4C].frame = v; break;
        case 0x4E: case 0x4F: ctx_[reg - 0x4E].zbuf = v; break;
        case 0x50: bitbltbuf_ = v; break;
        case 0x51: trxpos_ = v; break;
        case 0x52: trxreg_ = v; break;
        case 0x53: trxdir_ = v; begin_transfer(); break;
        case 0x54: exec_hwreg(v); break;
        case 0x60: {  // SIGNAL
            u32 mask = (u32)(v >> 32);
            u32 id = (u32)siglblid_;
            id = (id & ~mask) | ((u32)v & mask);
            siglblid_ = (siglblid_ & 0xFFFFFFFF00000000ull) | id;
            csr_ |= 1;
            if (!(imr_ & 0x100)) intc_.raise(Intc::GS);
            break;
        }
        case 0x61:  // FINISH
            csr_ |= 2;
            if (!(imr_ & 0x200)) intc_.raise(Intc::GS);
            break;
        case 0x62: {  // LABEL
            u32 mask = (u32)(v >> 32);
            u32 id = (u32)(siglblid_ >> 32);
            id = (id & ~mask) | ((u32)v & mask);
            siglblid_ = (siglblid_ & 0xFFFFFFFFull) | ((u64)id << 32);
            break;
        }
        default: break;
    }
}

void GS::vertex_kick(bool draw) {
    Vertex& vx = vq_[std::min(vcount_, 2)];
    vx.r = (u8)rgbaq_;
    vx.g = (u8)(rgbaq_ >> 8);
    vx.b = (u8)(rgbaq_ >> 16);
    vx.a = (u8)(rgbaq_ >> 24);
    u32 qb = (u32)(rgbaq_ >> 32);
    std::memcpy(&vx.q, &qb, 4);
    u32 sb = (u32)st_, tb = (u32)(st_ >> 32);
    std::memcpy(&vx.s, &sb, 4);
    std::memcpy(&vx.t, &tb, 4);
    vx.u = uv_ & 0x3FFF;
    vx.v = (uv_ >> 16) & 0x3FFF;

    u64 prim = prmodecont_ & 1 ? prim_ : ((prim_ & 7) | (prmode_ & ~7ull));
    cur_prim_ = prim;
    cur_ = &ctx_[(prim >> 9) & 1];
    // Convert to window coordinates (still 12.4)
    vx.x -= (s32)(cur_->xyoffset & 0xFFFF);
    vx.y -= (s32)((cur_->xyoffset >> 32) & 0xFFFF);

    vcount_++;
    u32 type = prim_ & 7;
    static const int need[8] = {1, 2, 2, 3, 3, 3, 2, 0};
    if (type == 7) { vcount_ = 0; return; }
    if (vcount_ < need[type]) return;

    if (draw) {
        prims_this_frame++;
        switch (type) {
            case 0: draw_point(); break;
            case 1: case 2: draw_line(); break;
            case 3: case 4: case 5: draw_triangle(); break;
            case 6: draw_sprite(); break;
        }
    }
    switch (type) {
        case 0: case 1: case 3: case 6: vcount_ = 0; break;
        case 2: vq_[0] = vq_[1]; vcount_ = 1; break;
        case 4: vq_[0] = vq_[1]; vq_[1] = vq_[2]; vcount_ = 2; break;
        case 5: vq_[1] = vq_[2]; vcount_ = 2; break;
    }
}

// ---------------- GS thread ----------------
// The drawing side of the GS runs on its own thread. GIF writes are queued in order;
// SIGNAL/FINISH/LABEL (interrupt + CSR state the EE polls) are applied immediately.
static bool is_sync_reg(u32 reg) { return reg >= 0x60 && reg <= 0x62; }

void GS::write_reg(u32 reg, u64 v) {
    if (is_sync_reg(reg) || !threaded_) { exec_reg(reg, v); return; }
    u128 d;
    d.d[0] = v;
    push(Cmd::Reg, reg, d);
}

void GS::write_packed(u32 reg, const u128& d) {
    if (reg == 0x0E && is_sync_reg(d.w[2] & 0xFF)) { exec_reg(d.w[2] & 0xFF, d.d[0]); return; }
    if (!threaded_) { exec_packed(reg, d); return; }
    push(Cmd::Packed, reg, d);
}

void GS::write_hwreg(u64 data) {
    if (!threaded_) { exec_hwreg(data); return; }
    u128 d;
    d.d[0] = data;
    push(Cmd::Hwreg, 0, d);
}

void GS::push(Cmd::Kind kind, u32 reg, const u128& d) {
    u64 h = head_.load(std::memory_order_relaxed);
    while (h - tail_.load(std::memory_order_acquire) >= kQueueSize) std::this_thread::yield();  // full
    Cmd& c = queue_[h & (kQueueSize - 1)];
    c.kind = kind;
    c.reg = reg;
    c.data = d;
    head_.store(h + 1, std::memory_order_release);
    if (worker_sleeping_.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> l(mu_);
        cv_.notify_one();
    }
}

void GS::sync() {
    if (!threaded_) return;
    while (tail_.load(std::memory_order_acquire) != head_.load(std::memory_order_relaxed)) std::this_thread::yield();
}

void GS::worker() {
    while (!quit_.load(std::memory_order_acquire)) {
        u64 t = tail_.load(std::memory_order_relaxed);
        if (t == head_.load(std::memory_order_acquire)) {
            // Spin briefly (commands usually arrive in bursts), then sleep.
            bool got = false;
            for (int i = 0; i < 4000 && !got; i++) got = t != head_.load(std::memory_order_acquire);
            if (!got) {
                std::unique_lock<std::mutex> l(mu_);
                worker_sleeping_.store(true, std::memory_order_release);
                cv_.wait_for(l, std::chrono::milliseconds(2), [&] {
                    return quit_.load() || t != head_.load(std::memory_order_acquire);
                });
                worker_sleeping_.store(false, std::memory_order_release);
            }
            continue;
        }
        const Cmd& c = queue_[t & (kQueueSize - 1)];
        switch (c.kind) {
            case Cmd::Reg: exec_reg(c.reg, c.data.d[0]); break;
            case Cmd::Packed: exec_packed(c.reg, c.data); break;
            case Cmd::Hwreg: exec_hwreg(c.data.d[0]); break;
        }
        tail_.store(t + 1, std::memory_order_release);
    }
}

void GS::set_threaded(bool on) {
    if (on == threaded_) return;
    if (on) {
        queue_.resize(kQueueSize);
        head_ = tail_ = 0;
        quit_ = false;
        threaded_ = true;
        thread_ = std::thread([this] { worker(); });
    } else {
        sync();
        quit_ = true;
        {
            std::lock_guard<std::mutex> l(mu_);
            cv_.notify_one();
        }
        if (thread_.joinable()) thread_.join();
        threaded_ = false;
    }
}
