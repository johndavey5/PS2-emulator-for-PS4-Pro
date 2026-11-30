#include "cdvd.h"
#include "library/disc_image.h"
#include "common/log.h"
#include <ctime>

static u8 bcd(int v) { return (u8)(((v / 10) << 4) | (v % 10)); }

void Cdvd::reset() {
    n_cmd_ = s_cmd_ = intr_ = error_ = 0;
    status_ = disc_ ? 0x0A : 0x00;  // paused + spinning
    n_params_.clear();
    s_params_.clear();
    s_results_.clear();
    n_busy_ = false;
    read_buf_.clear();
    read_pos_ = 0;
    config_open_ = false;
}

u8 Cdvd::disc_type() const {
    if (!disc_) return 0x00;
    return disc_->is_dvd() ? 0x14 : 0x12;  // PS2 DVD / PS2 CD
}

u8 Cdvd::read(u32 addr) {
    switch (addr & 0xFF) {
        case 0x04: return n_cmd_;
        case 0x05: return n_busy_ ? 0x80 : 0x40;  // N status: busy / ready
        case 0x06: return error_;
        case 0x08: return intr_;
        case 0x0A: return status_;
        case 0x0B: return 0;
        case 0x0C: return (u8)sector_;
        case 0x0D: return (u8)(sector_ >> 8);
        case 0x0E: return (u8)(sector_ >> 16);
        case 0x0F: return disc_type();
        case 0x13: return 0;
        case 0x16: return s_cmd_;
        case 0x17: return s_results_.empty() ? 0x40 : 0x00;  // 0x40: no result data
        case 0x18: {
            if (s_results_.empty()) return 0;
            u8 v = s_results_.front();
            s_results_.pop_front();
            return v;
        }
        default: return 0;
    }
}

void Cdvd::write(u32 addr, u8 v) {
    switch (addr & 0xFF) {
        case 0x04: n_command(v); break;
        case 0x05: n_params_.push_back(v); break;
        case 0x06: break;
        case 0x07: n_busy_ = false; break;  // break
        case 0x08: intr_ &= ~v; break;
        case 0x16: s_command(v); break;
        case 0x17: s_params_.push_back(v); break;
        default: break;
    }
}

void Cdvd::s_result(std::initializer_list<u8> bytes) {
    s_results_.clear();
    for (u8 b : bytes) s_results_.push_back(b);
}

void Cdvd::n_command(u8 cmd) {
    n_cmd_ = cmd;
    auto p32 = [&](int i) -> u32 {
        u32 v = 0;
        for (int k = 0; k < 4; k++) v |= (u32)((size_t)(i + k) < n_params_.size() ? n_params_[i + k] : 0) << (k * 8);
        return v;
    };
    n_busy_ = true;
    n_delay_ = 2000;
    switch (cmd) {
        case 0x00: case 0x01: break;               // NOP / NOP sync
        case 0x02: status_ = 0x02; break;          // standby
        case 0x03: status_ = 0x00; break;          // stop
        case 0x04: status_ = 0x08; break;          // pause
        case 0x05: sector_ = p32(0); status_ = 0x02; break;  // seek
        case 0x06: case 0x08: {                    // ReadCd / ReadDVD
            u32 lba = p32(0), count = p32(4);
            u32 size = 2048;
            if (cmd == 0x06 && n_params_.size() > 10) {
                switch (n_params_[10]) { case 1: size = 2328; break; case 2: size = 2340; break; default: size = 2048; }
            }
            if (cmd == 0x08) size = 2064;
            read_buf_.assign((size_t)count * size, 0);
            read_pos_ = 0;
            for (u32 i = 0; i < count && disc_; i++) {
                u8* dst = &read_buf_[(size_t)i * size];
                if (cmd == 0x08) {
                    u32 l = lba + i;
                    // ID: layer-0 data sector number; IED/CPR_MAI zero; EDC zero.
                    dst[0] = 0x20; dst[1] = (u8)((l + 0x30000) >> 16); dst[2] = (u8)((l + 0x30000) >> 8); dst[3] = (u8)(l + 0x30000);
                    disc_->read_sector(l, dst + 12);
                } else if (size == 2048) {
                    disc_->read_sector(lba + i, dst);
                } else {
                    disc_->read_raw(lba + i, 1, dst, size);
                }
            }
            sector_ = lba + count;
            status_ = 0x06;  // reading + spinning
            n_delay_ = 20000 + count * 4000;
            break;
        }
        case 0x09: {  // GetToc
            read_buf_.assign(disc_ && disc_->is_dvd() ? 2064 : 1024, 0);
            read_pos_ = 0;
            if (disc_ && disc_->is_dvd()) {
                read_buf_[0] = 0x04; read_buf_[1] = 0x02; read_buf_[2] = 0xF2; read_buf_[4] = 0x86; read_buf_[5] = 0x72;
                u32 end = disc_->sector_count() + 0x30000 - 1;
                read_buf_[17] = 0x03;
                read_buf_[20] = (u8)(end >> 24); read_buf_[21] = (u8)(end >> 16); read_buf_[22] = (u8)(end >> 8); read_buf_[23] = (u8)end;
            } else {
                read_buf_[0] = 0x41; read_buf_[1] = 0x00; read_buf_[2] = 0xA0; read_buf_[7] = 0x01;
                read_buf_[12] = 0xA1; read_buf_[17] = 0x01;
            }
            break;
        }
        case 0x0C: break;  // ReadKey: no copy protection keys
        default: LOGW("cdvd", "unhandled N command %02x", cmd); break;
    }
    n_params_.clear();
}

void Cdvd::s_command(u8 cmd) {
    s_cmd_ = cmd;
    auto p = [&](size_t i) -> u8 { return i < s_params_.size() ? s_params_[i] : 0; };
    switch (cmd) {
        case 0x02: s_result({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}); break;  // ReadSubQ
        case 0x03:
            switch (p(0)) {
                case 0x00: s_result({0x03, 0x06, 0x02, 0x00}); break;       // mechacon version
                case 0x44: case 0x45: s_result({0, 0, 0, 0, 0, 0, 0, 0, 0}); break;
                case 0xFD: s_result({0, 0, 0, 0}); break;
                default: s_result({0}); break;
            }
            break;
        case 0x05: s_result({0}); break;                                    // tray request
        case 0x06: s_result({0}); break;                                    // tray control
        case 0x08: {                                                        // read RTC
            std::time_t t = std::time(nullptr);
            std::tm tm = *std::gmtime(&t);
            // PS2 RTC is JST (UTC+9)
            t += 9 * 3600;
            tm = *std::gmtime(&t);
            s_result({0, bcd(tm.tm_sec), bcd(tm.tm_min), bcd(tm.tm_hour), 0, bcd(tm.tm_mday), bcd(tm.tm_mon + 1),
                      bcd(tm.tm_year % 100)});
            break;
        }
        case 0x09: s_result({0}); break;                                    // write RTC
        case 0x0A: {                                                        // read NVM
            u32 a = (p(0) | (p(1) << 8)) * 2;
            s_result({0, nvm_[a & 1023], nvm_[(a + 1) & 1023]});
            break;
        }
        case 0x0B: {
            u32 a = (p(0) | (p(1) << 8)) * 2;
            nvm_[a & 1023] = p(2);
            nvm_[(a + 1) & 1023] = p(3);
            s_result({0});
            break;
        }
        case 0x12: s_result({0, 0x6C, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00}); break;  // iLink ID
        case 0x15: s_result({5}); break;                                    // forbid DVD: allowed
        case 0x17: s_result({0, 'S', 'C', 'P', 'H', '-', '3', '9', '0'}); break;          // model number
        case 0x1A: s_result({1}); break;                                    // boot certify
        case 0x1B: case 0x1C: case 0x1D: s_result({0}); break;
        case 0x22: s_result({0, 0, 0, 0, 0, 0, 0, 0, 0, 0}); break;
        case 0x24: s_result({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}); break;
        case 0x27: s_result({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}); break;
        case 0x36: s_result({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}); break;
        case 0x40:  // open config
            config_open_ = true;
            config_area_ = p(1);
            config_blocks_ = p(2);
            s_result({0});
            break;
        case 0x41: s_result({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}); break;   // read config block
        case 0x42: s_result({0}); break;
        case 0x43: config_open_ = false; s_result({0}); break;
        default:
            if (cmd >= 0x80 && cmd <= 0x8F) s_result({0});
            else { LOGW("cdvd", "unhandled S command %02x", cmd); s_result({0}); }
            break;
    }
    s_params_.clear();
}

u32 Cdvd::dma_read(u8* dst, u32 bytes) {
    u32 n = (u32)std::min<size_t>(bytes, read_buf_.size() - read_pos_);
    std::memcpy(dst, read_buf_.data() + read_pos_, n);
    read_pos_ += n;
    return n;
}

bool Cdvd::tick(u32 cycles) {
    if (!n_busy_) return false;
    n_delay_ -= (s32)cycles;
    if (n_delay_ > 0) return false;
    n_busy_ = false;
    intr_ |= 1;  // command complete
    if (status_ & 0x04) status_ = 0x0A;
    irq_pending = true;
    return true;
}
