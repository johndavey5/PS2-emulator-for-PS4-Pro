#include "dmac.h"
#include "memory.h"
#include "vif.h"
#include "gif.h"
#include "sif.h"
#include "intc.h"
#include "common/log.h"

static const u32 kChanBase[10] = {0x8000, 0x9000, 0xA000, 0xB000, 0xB400, 0xC000, 0xC400, 0xC800, 0xD000, 0xD400};

void Dmac::reset() {
    for (auto& c : ch_) c = Chan();
    ctrl_ = stat_ = pcr_ = sqwc_ = rbsr_ = rbor_ = stadr_ = 0;
    enable_ = 0x1201;
}

int Dmac::channel_from_addr(u32 addr) {
    u32 off = addr & 0xFF00;
    for (int i = 0; i < 10; i++)
        if ((kChanBase[i] & 0xFF00) == off) return i;
    return -1;
}

u32 Dmac::read(u32 addr) {
    addr &= 0xFFFF;
    if (addr >= 0xE000 && addr < 0xF000) {
        switch (addr) {
            case 0xE000: return ctrl_;
            case 0xE010: return stat_;
            case 0xE020: return pcr_;
            case 0xE030: return sqwc_;
            case 0xE040: return rbsr_;
            case 0xE050: return rbor_;
            case 0xE060: return stadr_;
        }
        return 0;
    }
    if (addr == 0xF520) return enable_;
    int c = channel_from_addr(addr);
    if (c < 0) return 0;
    Chan& ch = ch_[c];
    switch (addr & 0xF0) {
        case 0x00: return ch.chcr;
        case 0x10: return ch.madr;
        case 0x20: return ch.qwc;
        case 0x30: return ch.tadr;
        case 0x40: return ch.asr[0];
        case 0x50: return ch.asr[1];
        case 0x80: return ch.sadr;
    }
    return 0;
}

void Dmac::write(u32 addr, u32 v) {
    addr &= 0xFFFF;
    if (addr >= 0xE000 && addr < 0xF000) {
        switch (addr) {
            case 0xE000: ctrl_ = v; break;
            case 0xE010:
                stat_ &= ~(v & 0xE3FF);           // clear interrupt status bits
                stat_ ^= (v & 0x63FF0000);        // toggle mask bits
                break;
            case 0xE020: pcr_ = v; break;
            case 0xE030: sqwc_ = v; break;
            case 0xE040: rbsr_ = v; break;
            case 0xE050: rbor_ = v; break;
            case 0xE060: stadr_ = v; break;
        }
        return;
    }
    if (addr == 0xF590) { enable_ = v; if (!(v & 0x10000)) run(); return; }
    int c = channel_from_addr(addr);
    if (c < 0) return;
    Chan& ch = ch_[c];
    switch (addr & 0xF0) {
        case 0x00: {
            bool was = (ch.chcr >> 8) & 1;
            ch.chcr = v;
            if (!was && (v & 0x100)) {
                ch.tag_end = false;
                transfer(c);
            }
            break;
        }
        case 0x10: ch.madr = v & ~15u; break;
        case 0x20: ch.qwc = v & 0xFFFF; break;
        case 0x30: ch.tadr = v & ~15u; break;
        case 0x40: ch.asr[0] = v & ~15u; break;
        case 0x50: ch.asr[1] = v & ~15u; break;
        case 0x80: ch.sadr = v & 0x3FF0; break;
    }
}

bool Dmac::int1_pending() const {
    return ((stat_ & 0x3FF) & ((stat_ >> 16) & 0x3FF)) != 0 || ((stat_ >> 13) & (stat_ >> 29) & 1);
}

bool Dmac::cpcond0() const {
    return ((~pcr_ | stat_) & 0x3FF) == 0x3FF;
}

u128* Dmac::qw_ptr(u32 addr, bool spr) {
    if (spr || (addr & 0x80000000)) return (u128*)(bus_.scratchpad() + (addr & 0x3FF0));
    u8* p = bus_.phys_ptr(addr & 0x01FFFFF0);
    return (u128*)p;
}

void Dmac::finish(int c) {
    Chan& ch = ch_[c];
    ch.chcr &= ~0x100u;
    stat_ |= 1u << c;
}

// Reads a source-chain DMAtag at TADR and sets up MADR/QWC. Returns false if the chain ended.
bool Dmac::read_source_tag(int c) {
    Chan& ch = ch_[c];
    u128* tp = qw_ptr(ch.tadr, (ch.tadr & 0x80000000) != 0);
    if (!tp) { LOGW("dmac", "ch%d bad TADR %08x", c, ch.tadr); return false; }
    u128 tag = *tp;
    u64 t = tag.d[0];
    u32 qwc = t & 0xFFFF, id = (t >> 28) & 7, addr = (u32)(t >> 32) & 0x7FFFFFF0;
    bool irq = (t >> 31) & 1;
    if ((t >> 63) & 1) addr |= 0x80000000;  // SPR
    ch.chcr = (ch.chcr & 0xFFFF) | ((u32)(t >> 16) & 0xFFFF0000);
    ch.qwc = qwc;
    // TTE: VIF channels transfer the upper 64 bits of the tag as VIFcodes.
    if ((ch.chcr & 0x40) && (c == VIF0 || c == VIF1)) {
        (c == VIF0 ? vif0_ : vif1_).write_words(&tag.w[2], 2);
    }
    switch (id) {
        case 0: ch.madr = addr; ch.tag_end = true; break;                         // refe
        case 1: ch.madr = ch.tadr + 16; ch.tadr = ch.madr + qwc * 16; break;       // cnt
        case 2: ch.madr = ch.tadr + 16; ch.tadr = addr; break;                     // next
        case 3: case 4: ch.madr = addr; ch.tadr += 16; break;                      // ref/refs
        case 5: {                                                                  // call
            ch.madr = ch.tadr + 16;
            int asp = (ch.chcr >> 4) & 3;
            if (asp < 2) ch.asr[asp] = ch.madr + qwc * 16;
            ch.chcr = (ch.chcr & ~0x30u) | ((u32)(asp + 1) << 4);
            ch.tadr = addr;
            break;
        }
        case 6: {                                                                  // ret
            ch.madr = ch.tadr + 16;
            int asp = (ch.chcr >> 4) & 3;
            if (asp > 0) {
                asp--;
                ch.tadr = ch.asr[asp];
                ch.chcr = (ch.chcr & ~0x30u) | ((u32)asp << 4);
            } else {
                ch.tag_end = true;
            }
            break;
        }
        case 7: ch.madr = ch.tadr + 16; ch.tag_end = true; break;                 // end
    }
    if (irq && (ch.chcr & 0x80)) ch.tag_end = true;  // TIE
    return true;
}

bool Dmac::send_qwords(int c, u32& count) {
    Chan& ch = ch_[c];
    while (ch.qwc > 0) {
        u128* p = qw_ptr(ch.madr, false);
        if (!p) { LOGW("dmac", "ch%d bad MADR %08x", c, ch.madr); ch.qwc = 0; return true; }
        u32 accepted = 1;
        switch (c) {
            case VIF0: accepted = vif0_.write(p, 1); break;
            case VIF1: accepted = vif1_.write(p, 1); break;
            case GIF: gif_.write_qw(3, *p); break;
            case SIF1: for (int i = 0; i < 4; i++) sif_.sif1.push_back(p->w[i]); break;
            case SPR_TO: {
                std::memcpy(bus_.scratchpad() + (ch.sadr & 0x3FF0), p, 16);
                ch.sadr = (ch.sadr + 16) & 0x3FF0;
                break;
            }
            default: break;
        }
        if (!accepted) return false;  // peripheral stalled
        ch.madr += 16;
        ch.qwc--;
        count++;
    }
    return true;
}

void Dmac::transfer(int c) {
    Chan& ch = ch_[c];
    if (!((ch.chcr >> 8) & 1)) return;
    if (!(ctrl_ & 1) || (enable_ & 0x10000)) return;  // DMAC disabled / held
    u32 mode = (ch.chcr >> 2) & 3;
    bool to_mem = !(ch.chcr & 1);
    u32 moved = 0;

    // Destination-style channels: SIF0 (from IOP) and SPR_FROM / VIF1 read-back.
    if (c == SIF0) {
        for (;;) {
            if (ch.qwc == 0) {
                if (ch.tag_end) { finish(c); return; }
                if (sif_.sif0.size() < 4) return;  // wait for IOP
                u32 w[4];
                for (int i = 0; i < 4; i++) { w[i] = sif_.sif0.front(); sif_.sif0.pop_front(); }
                u64 t = w[0] | ((u64)w[1] << 32);
                ch.qwc = t & 0xFFFF;
                ch.madr = (u32)(t >> 32) & 0x7FFFFFF0;
                ch.chcr = (ch.chcr & 0xFFFF) | ((u32)(t >> 16) & 0xFFFF0000);
                u32 id = (t >> 28) & 7;
                if (id == 7 || (((t >> 31) & 1) && (ch.chcr & 0x80))) ch.tag_end = true;
                ch.tadr += 16;
            }
            while (ch.qwc > 0) {
                if (sif_.sif0.size() < 4) return;
                bus_.dma_write_notify(ch.madr, 16);
                u128* p = qw_ptr(ch.madr, false);
                for (int i = 0; i < 4; i++) {
                    u32 w = sif_.sif0.front();
                    sif_.sif0.pop_front();
                    if (p) p->w[i] = w;
                }
                ch.madr += 16;
                ch.qwc--;
            }
        }
    }
    if (c == SPR_FROM) {
        auto copy_block = [&]() {
            while (ch.qwc > 0) {
                bus_.dma_write_notify(ch.madr, 16);
                u128* p = qw_ptr(ch.madr, false);
                if (p) std::memcpy(p, bus_.scratchpad() + (ch.sadr & 0x3FF0), 16);
                ch.sadr = (ch.sadr + 16) & 0x3FF0;
                ch.madr += 16;
                ch.qwc--;
            }
        };
        if (mode == 1) {
            for (;;) {
                copy_block();
                if (ch.tag_end) break;
                u128 tag;
                std::memcpy(&tag, bus_.scratchpad() + (ch.sadr & 0x3FF0), 16);
                ch.sadr = (ch.sadr + 16) & 0x3FF0;
                u64 t = tag.d[0];
                ch.qwc = t & 0xFFFF;
                ch.madr = (u32)(t >> 32) & 0x7FFFFFF0;
                u32 id = (t >> 28) & 7;
                if (id == 7 || (((t >> 31) & 1) && (ch.chcr & 0x80))) ch.tag_end = true;
            }
        } else {
            copy_block();
        }
        finish(c);
        return;
    }
    if (c == IPU_FROM || c == IPU_TO || c == SIF2 || (to_mem && c == VIF1)) {
        // Not implemented yet: complete immediately so software doesn't hang.
        ch.qwc = 0;
        finish(c);
        return;
    }

    if (mode == 0 || mode == 2) {  // normal / interleave (treated as normal)
        if (!send_qwords(c, moved)) return;
        finish(c);
        return;
    }
    // Source chain
    for (int guard = 0; guard < 100000; guard++) {
        if (!send_qwords(c, moved)) return;
        if (ch.tag_end) { finish(c); return; }
        if (!read_source_tag(c)) { finish(c); return; }
    }
    LOGW("dmac", "ch%d chain did not terminate", c);
    finish(c);
}

void Dmac::run() {
    for (int c = 0; c < 10; c++)
        if ((ch_[c].chcr >> 8) & 1) transfer(c);
}
