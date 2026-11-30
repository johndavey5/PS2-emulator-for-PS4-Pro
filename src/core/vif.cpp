#include "vif.h"
#include "gif.h"
#include "intc.h"
#include "vu/vu.h"
#include "common/log.h"
#include <algorithm>

void Vif::reset() {
    stat_ = err_ = mark_ = cycle_ = mode_ = num_ = mask_ = code_ = 0;
    itops_ = base_ = ofst_ = tops_ = itop_ = top_ = 0;
    std::memset(row_, 0, sizeof(row_));
    std::memset(col_, 0, sizeof(col_));
    dbf_ = false;
    stall_ = false;
    remaining_ = 0;
    cmd_ = 0;
}

u32 Vif::write(const u128* data, u32 qwc) {
    u32 done = 0;
    for (; done < qwc; done++) {
        if (stall_) break;
        for (int i = 0; i < 4; i++) process_word(data[done].w[i]);
    }
    return done;
}

void Vif::process_word(u32 w) {
    if (remaining_ == 0) {
        begin_command(w);
        return;
    }
    u32 cmd = cmd_ & 0x7F;
    switch (cmd) {
        case 0x20: mask_ = w; break;
        case 0x30: row_[sub_index_++] = w; break;
        case 0x31: col_[sub_index_++] = w; break;
        case 0x4A: {  // MPG
            u32 byte = (mpg_addr_ * 4) & (vu_.code_size() - 1);
            if (std::memcmp(vu_.code() + byte, &w, 4) != 0) {
                std::memcpy(vu_.code() + byte, &w, 4);
                vu_.code_written(byte, 4);
            }
            mpg_addr_++;
            break;
        }
        case 0x50: case 0x51:  // DIRECT / DIRECTHL
            direct_words_[sub_index_++] = w;
            if (sub_index_ == 4) {
                u128 qw;
                std::memcpy(&qw, direct_words_, 16);
                if (gif_) gif_->write_qw(2, qw);
                sub_index_ = 0;
            }
            break;
        default:
            if ((cmd & 0x60) == 0x60) unpack_word(w);
            break;
    }
    remaining_--;
    if (remaining_ == 0 && (cmd_ & 0x60) == 0x60) {
        // Trailing fill writes (WL > CL) after the last data element.
        u32 cl = cycle_ & 0xFF, wl = (cycle_ >> 8) & 0xFF;
        while (wl > cl && up_cycle_ < up_count_) {
            u32 fill[4] = {row_[0], row_[1], row_[2], row_[3]};
            write_unpacked(fill);
        }
    }
    if (remaining_ == 0 && (cmd_ & 0x80) && !(err_ & 1)) {
        stat_ |= 0xC00;  // VIS + INT
        stall_ = true;
        intc_.raise(index_ == 0 ? Intc::VIF0 : Intc::VIF1);
    }
}

void Vif::start_vu(u32 addr) {
    if (run_vu && vu_.running()) run_vu(vu_);  // wait for previous program
    if (index_ == 1) {
        top_ = tops_;
        dbf_ = !dbf_;
        tops_ = base_ + (dbf_ ? ofst_ : 0);
        vu_.top = top_;
        vu_.itop = itop_ = itops_;
    } else {
        vu_.itop = itop_ = itops_;
    }
    vu_.start(addr);
    if (run_vu) run_vu(vu_);
}

void Vif::begin_command(u32 code) {
    code_ = code;
    cmd_ = code >> 24;
    u32 imm = code & 0xFFFF;
    u32 num = (code >> 16) & 0xFF;
    sub_index_ = 0;
    u32 cmd = cmd_ & 0x7F;
    switch (cmd) {
        case 0x00: break;
        case 0x01: cycle_ = imm; break;
        case 0x02: if (index_ == 1) { ofst_ = imm & 0x3FF; dbf_ = false; stat_ &= ~0x80u; tops_ = base_; } break;
        case 0x03: if (index_ == 1) base_ = imm & 0x3FF; break;
        case 0x04: itops_ = imm & 0x3FF; break;
        case 0x05: mode_ = imm & 3; break;
        case 0x06: if (gif_) gif_->path3_masked = (imm >> 15) & 1; break;
        case 0x07: mark_ = imm; stat_ |= 0x40; break;
        case 0x10: case 0x11: case 0x13:  // FLUSHE / FLUSH / FLUSHA
            if (run_vu && vu_.running()) run_vu(vu_);
            break;
        case 0x14: case 0x15: start_vu(imm); break;  // MSCAL / MSCALF
        case 0x17: start_vu(vu_.tpc); break;          // MSCNT
        case 0x20: remaining_ = 1; break;
        case 0x30: case 0x31: remaining_ = 4; break;
        case 0x4A:
            if (run_vu && vu_.running()) run_vu(vu_);
            mpg_addr_ = imm * 2;
            remaining_ = (num ? num : 256) * 2;
            break;
        case 0x50: case 0x51:
            if (index_ == 1) remaining_ = (imm ? imm : 65536) * 4;
            break;
        default:
            if ((cmd & 0x60) == 0x60) {
                up_vn_ = (cmd >> 2) & 3;
                up_vl_ = cmd & 3;
                up_mask_ = (cmd >> 4) & 1;
                up_usn_ = (imm >> 14) & 1;
                up_addr_ = imm & 0x3FF;
                if (index_ == 1 && (imm & 0x8000)) up_addr_ += tops_;
                up_count_ = num ? num : 256;
                up_cycle_ = 0;
                up_acc_ = 0;
                up_acc_bits_ = 0;
                up_comp_ = 0;
                u32 bits = (up_vn_ == 3 && up_vl_ == 3) ? 16 : (up_vn_ + 1) * (32 >> up_vl_);
                u32 cl = cycle_ & 0xFF, wl = (cycle_ >> 8) & 0xFF;
                u32 elems = up_count_;
                if (wl > cl && wl) elems = (up_count_ / wl) * cl + std::min(up_count_ % wl, cl);
                up_bits_ = bits;
                remaining_ = (elems * bits + 31) / 32;
                if (remaining_ == 0) {
                    while (up_cycle_ < up_count_) {
                        u32 fill[4] = {row_[0], row_[1], row_[2], row_[3]};
                        write_unpacked(fill);
                    }
                }
            } else {
                LOGW("vif", "VIF%d unknown command %08x", index_, code);
            }
            break;
    }
    if (remaining_ == 0 && (code & 0x80000000) && !(err_ & 1)) {
        stat_ |= 0xC00;
        stall_ = true;
        intc_.raise(index_ == 0 ? Intc::VIF0 : Intc::VIF1);
    }
}

void Vif::unpack_word(u32 w) {
    up_acc_ |= (u64)w << up_acc_bits_;
    up_acc_bits_ += 32;
    u32 cl = cycle_ & 0xFF, wl = (cycle_ >> 8) & 0xFF;
    while (up_acc_bits_ >= up_bits_ && up_cycle_ < up_count_) {
        // Filling write positions don't consume data.
        while (wl > cl && (up_cycle_ % wl) >= cl && up_cycle_ < up_count_) {
            u32 fill[4] = {row_[0], row_[1], row_[2], row_[3]};
            write_unpacked(fill);
        }
        if (up_cycle_ >= up_count_) break;
        u64 elem = up_acc_ & (up_bits_ >= 64 ? ~0ull : ((1ull << up_bits_) - 1));
        up_acc_ >>= up_bits_;
        up_acc_bits_ -= up_bits_;

        u32 v[4];
        if (up_vn_ == 3 && up_vl_ == 3) {  // V4-5
            u32 x = (u32)elem;
            v[0] = (x & 0x1F) << 3;
            v[1] = ((x >> 5) & 0x1F) << 3;
            v[2] = ((x >> 10) & 0x1F) << 3;
            v[3] = ((x >> 15) & 1) << 7;
        } else {
            u32 cbits = 32 >> up_vl_;
            u32 comps = up_vn_ + 1;
            u32 c[4] = {};
            for (u32 i = 0; i < comps; i++) {
                u32 raw = (u32)(elem >> (i * cbits)) & (cbits == 32 ? 0xFFFFFFFF : ((1u << cbits) - 1));
                if (!up_usn_ && cbits < 32 && (raw & (1u << (cbits - 1)))) raw |= ~((1u << cbits) - 1);
                c[i] = raw;
            }
            switch (up_vn_) {
                case 0: v[0] = v[1] = v[2] = v[3] = c[0]; break;
                case 1: v[0] = c[0]; v[1] = c[1]; v[2] = c[0]; v[3] = c[1]; break;
                case 2: v[0] = c[0]; v[1] = c[1]; v[2] = c[2]; v[3] = 0; break;
                default: v[0] = c[0]; v[1] = c[1]; v[2] = c[2]; v[3] = c[3]; break;
            }
        }
        write_unpacked(v);
    }
}

void Vif::write_unpacked(const u32 vals[4]) {
    u32 cl = cycle_ & 0xFF, wl = (cycle_ >> 8) & 0xFF;
    if (wl == 0) wl = 1;
    u32 c = up_cycle_;
    u32 addr;
    u32 pos = c % wl;
    if (cl >= wl) addr = up_addr_ + (c / wl) * cl + pos;
    else addr = up_addr_ + c;
    u32 mem_qw = vu_.data_size() / 16;
    u8* dst = vu_.data() + ((addr % mem_qw) * 16);
    u32 row = std::min<u32>(pos, 3);
    bool v3 = up_vn_ == 2 && !(up_vn_ == 3 && up_vl_ == 3);
    for (int i = 0; i < 4; i++) {
        u32 m = up_mask_ ? (mask_ >> (row * 8 + i * 2)) & 3 : 0;
        u32 out;
        switch (m) {
            case 0: {
                if (v3 && i == 3 && !up_mask_) continue;  // V3 leaves W untouched
                u32 d = vals[i];
                if (mode_ == 1) d += row_[i];
                else if (mode_ == 2) { row_[i] += d; d = row_[i]; }
                out = d;
                break;
            }
            case 1: out = row_[i]; break;
            case 2: out = col_[row]; break;
            default: continue;
        }
        std::memcpy(dst + i * 4, &out, 4);
    }
    up_cycle_++;
}

u32 Vif::read(u32 addr) {
    switch (addr & 0x1F0) {
        case 0x000: {
            u32 s = stat_;
            if (remaining_) s |= 2;
            if (vu_.running()) s |= 4;
            if (dbf_) s |= 0x80;
            return s;
        }
        case 0x020: return err_;
        case 0x030: return mark_;
        case 0x040: return cycle_;
        case 0x050: return mode_;
        case 0x060: return num_;
        case 0x070: return mask_;
        case 0x080: return code_;
        case 0x090: return itops_;
        case 0x0A0: return base_;
        case 0x0B0: return ofst_;
        case 0x0C0: return tops_;
        case 0x0D0: return itop_;
        case 0x0E0: return top_;
        case 0x100: case 0x110: case 0x120: case 0x130: return row_[(addr >> 4) & 3];
        case 0x140: case 0x150: case 0x160: case 0x170: return col_[(addr >> 4) & 3];
        default: return 0;
    }
}

void Vif::write_reg(u32 addr, u32 value) {
    switch (addr & 0x1F0) {
        case 0x000: if (index_ == 1) stat_ = (stat_ & ~0x800000u) | (value & 0x800000); break;  // FDR
        case 0x010:  // FBRST
            if (value & 1) { reset(); }
            if (value & 2) { stat_ |= 0x200; stall_ = true; }
            if (value & 4) { stat_ |= 0x100; stall_ = true; }
            if (value & 8) { stat_ &= ~0x3F00u; stall_ = false; }
            break;
        case 0x020: err_ = value & 7; break;
        case 0x030: mark_ = value & 0xFFFF; stat_ &= ~0x40u; break;
        case 0x100: case 0x110: case 0x120: case 0x130: row_[(addr >> 4) & 3] = value; break;
        case 0x140: case 0x150: case 0x160: case 0x170: col_[(addr >> 4) & 3] = value; break;
        default: break;
    }
}
