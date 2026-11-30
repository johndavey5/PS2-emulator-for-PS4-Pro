#pragma once
#include "common/types.h"
#include <deque>
#include <vector>

struct PadState;

// SIO2 serial controller + DualShock 2 pads (memory cards report "not present" for now).
class Sio2 {
public:
    void reset();
    void attach_pads(PadState* pads) { pads_ = pads; }
    u32 read(u32 addr);
    void write(u32 addr, u32 value);
    void write_fifo(u8 b) { fifo_in_.push_back(b); }
    u8 read_fifo() {
        if (fifo_out_.empty()) return 0;
        u8 b = fifo_out_.front();
        fifo_out_.pop_front();
        return b;
    }
    bool irq_pending = false;

private:
    void run_transfer();
    std::vector<u8> pad_command(int port, const std::vector<u8>& cmd);

    u32 send3_[16] = {}, send1_[4] = {}, send2_[4] = {};
    u32 ctrl_ = 0, recv1_ = 0x1D100, recv2_ = 0xF, recv3_ = 0, istat_ = 0;
    std::deque<u8> fifo_in_, fifo_out_;
    PadState* pads_ = nullptr;
    struct Pad {
        bool analog = false, config = false, locked = false;
        u8 vib[6] = {0x5A, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    } pad_[2];
};
