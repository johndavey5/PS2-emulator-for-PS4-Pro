#include "sio2.h"
#include "core/system.h"

void Sio2::reset() {
    std::memset(send3_, 0, sizeof(send3_));
    ctrl_ = 0;
    recv1_ = 0x1D100;
    fifo_in_.clear();
    fifo_out_.clear();
    pad_[0] = pad_[1] = Pad();
}

u32 Sio2::read(u32 addr) {
    u32 off = addr & 0xFF;
    if (off < 0x40) return send3_[off >> 2];
    if (off < 0x60) return (off & 4) ? send2_[(off - 0x40) >> 3] : send1_[(off - 0x40) >> 3];
    switch (off) {
        case 0x64: return read_fifo();
        case 0x68: return ctrl_;
        case 0x6C: return recv1_;
        case 0x70: return recv2_;
        case 0x74: return recv3_;
        case 0x80: return istat_;
    }
    return 0;
}

void Sio2::write(u32 addr, u32 v) {
    u32 off = addr & 0xFF;
    if (off < 0x40) { send3_[off >> 2] = v; return; }
    if (off < 0x60) {
        if (off & 4) send2_[(off - 0x40) >> 3] = v;
        else send1_[(off - 0x40) >> 3] = v;
        return;
    }
    switch (off) {
        case 0x60: write_fifo((u8)v); break;
        case 0x68:
            ctrl_ = v & ~1u;
            if (v & 0xC) { fifo_in_.clear(); fifo_out_.clear(); }  // reset
            if (v & 1) run_transfer();
            break;
        case 0x80: istat_ &= ~v; break;
    }
}

void Sio2::run_transfer() {
    recv1_ = 0x1D100;  // no device unless a pad answers
    for (int i = 0; i < 16; i++) {
        u32 s3 = send3_[i];
        if (s3 == 0) break;
        int port = s3 & 3;
        u32 len = (s3 >> 18) & 0x1FF;
        std::vector<u8> cmd;
        for (u32 k = 0; k < len && !fifo_in_.empty(); k++) {
            cmd.push_back(fifo_in_.front());
            fifo_in_.pop_front();
        }
        std::vector<u8> resp;
        if (!cmd.empty() && cmd[0] == 0x01 && port < 2) {
            resp = pad_command(port, cmd);
            recv1_ = 0x1100;
        } else {
            resp.assign(cmd.size(), 0xFF);  // memory card / multitap / IR: absent
        }
        resp.resize(cmd.size(), 0x00);
        for (u8 b : resp) fifo_out_.push_back(b);
    }
    istat_ |= 1;
    irq_pending = true;
}

std::vector<u8> Sio2::pad_command(int port, const std::vector<u8>& c) {
    Pad& p = pad_[port];
    const PadState& st = pads_ ? pads_[port] : PadState();
    std::vector<u8> r(c.size(), 0x00);
    if (c.size() < 2) return r;
    u8 mode = p.config ? 0xF3 : (p.analog ? 0x73 : 0x41);
    r[0] = 0xFF;
    r[1] = mode;
    if (c.size() > 2) r[2] = 0x5A;
    auto set = [&](size_t i, u8 v) { if (i < r.size()) r[i] = v; };
    switch (c[1]) {
        case 0x40: case 0x41:  // set VREF / query mask
            set(3, 0xFF); set(4, 0xFF); set(5, 0x03); set(6, 0x00); set(7, 0x00); set(8, 0x5A);
            if (!p.config) { r[1] = mode; }
            break;
        case 0x42: case 0x43:  // read data (0x43 also enters/exits config mode)
            set(3, (u8)st.buttons);
            set(4, (u8)(st.buttons >> 8));
            if (p.analog || p.config) {
                set(5, st.rx); set(6, st.ry); set(7, st.lx); set(8, st.ly);
            }
            if (c[1] == 0x43 && c.size() > 3) {
                if (p.config) for (size_t i = 3; i < r.size(); i++) r[i] = 0;
                p.config = c[3] == 1;
            }
            break;
        case 0x44:  // set mode (analog on/off) - config mode only
            if (c.size() > 4) { p.analog = c[3] == 1; p.locked = c[4] == 3; }
            break;
        case 0x45:  // query model: DualShock 2
            set(3, 0x03); set(4, 0x02); set(5, p.analog ? 1 : 0); set(6, 0x02); set(7, 0x01); set(8, 0x00);
            break;
        case 0x46:
            if (c.size() > 3 && c[3] == 0) { set(5, 0x01); set(6, 0x02); set(7, 0x00); set(8, 0x0A); }
            else { set(5, 0x01); set(6, 0x01); set(7, 0x01); set(8, 0x14); }
            break;
        case 0x47: set(5, 0x02); set(6, 0x00); set(7, 0x01); set(8, 0x00); break;
        case 0x4C:
            if (c.size() > 3 && c[3] == 0) set(6, 0x04);
            else set(6, 0x07);
            break;
        case 0x4D:  // vibration mapping
            for (int i = 0; i < 6; i++) { set(3 + i, p.vib[i]); if ((size_t)(3 + i) < c.size()) p.vib[i] = c[3 + i]; }
            break;
        case 0x4F:  // DS2 native mode
            p.analog = true;
            set(8, 0x5A);
            break;
        default: break;
    }
    return r;
}
