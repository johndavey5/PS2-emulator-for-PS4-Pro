#pragma once
#include "common/types.h"
#include <deque>
#include <vector>

class DiscImage;

// CD/DVD drive controller ("mechacon") as seen from the IOP at 0x1F402000.
class Cdvd {
public:
    void reset();
    void set_disc(DiscImage* disc) { disc_ = disc; }
    u8 read(u32 addr);
    void write(u32 addr, u8 value);
    // Called by the IOP DMA (channel 3): copies up to 'bytes' of read data.
    u32 dma_read(u8* dst, u32 bytes);
    // Advance time; returns true when an interrupt should be raised.
    bool tick(u32 iop_cycles);
    bool irq_pending = false;

private:
    void n_command(u8 cmd);
    void s_command(u8 cmd);
    void s_result(std::initializer_list<u8> bytes);
    u8 disc_type() const;

    DiscImage* disc_ = nullptr;
    u8 n_cmd_ = 0, s_cmd_ = 0, intr_ = 0, status_ = 0, error_ = 0;
    std::vector<u8> n_params_, s_params_;
    std::deque<u8> s_results_;
    bool n_busy_ = false;
    s32 n_delay_ = 0;
    std::vector<u8> read_buf_;
    size_t read_pos_ = 0;
    u32 sector_ = 0;
    u8 nvm_[1024] = {};
    bool config_open_ = false;
    u32 config_area_ = 0, config_blocks_ = 0;
};
