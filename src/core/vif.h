#pragma once
#include "common/types.h"
#include <functional>
class VU;
class Gif;
struct Intc;

// VU Interface: decodes VIFcodes from DMA and unpacks data into VU memory,
// uploads microprograms, starts VU programs and (VIF1) forwards to GIF PATH2.
class Vif {
public:
    Vif(int index, VU& vu, Gif* gif, Intc& intc) : index_(index), vu_(vu), gif_(gif), intc_(intc) {}
    void reset();
    // Consumes qwords; returns how many were accepted (fewer if the VIF stalled).
    u32 write(const u128* data, u32 qwc);
    void write_fifo(const u128& qw) { write(&qw, 1); }
    void write_words(const u32* w, u32 n) { for (u32 i = 0; i < n; i++) process_word(w[i]); }
    bool stalled() const { return stall_; }
    bool idle() const { return remaining_ == 0 && !stall_; }
    u32 read(u32 addr);
    void write_reg(u32 addr, u32 value);
    // Runs VU work queued by MSCAL until done (synchronous VU execution).
    std::function<void(VU&)> run_vu;

private:
    void process_word(u32 w);
    void begin_command(u32 code);
    void unpack_word(u32 w);
    void write_unpacked(const u32 vals[4]);
    void start_vu(u32 addr);

    int index_;
    VU& vu_;
    Gif* gif_;
    Intc& intc_;

    // Registers
    u32 stat_ = 0, err_ = 0, mark_ = 0, cycle_ = 0, mode_ = 0, num_ = 0, mask_ = 0, code_ = 0;
    u32 itops_ = 0, base_ = 0, ofst_ = 0, tops_ = 0, itop_ = 0, top_ = 0;
    u32 row_[4] = {}, col_[4] = {};
    bool dbf_ = false;
    bool stall_ = false;

    // Command state
    u32 cmd_ = 0;
    u32 remaining_ = 0;  // words still expected for the current command
    u32 sub_index_ = 0;
    u32 mpg_addr_ = 0;
    u32 direct_words_[4] = {};
    // UNPACK state
    u32 up_addr_ = 0, up_count_ = 0, up_bits_ = 0, up_comp_ = 0;
    u64 up_acc_ = 0;
    u32 up_acc_bits_ = 0;
    u32 up_cycle_ = 0;
    bool up_usn_ = false, up_mask_ = false;
    u32 up_vn_ = 0, up_vl_ = 0;
};
