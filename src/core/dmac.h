#pragma once
#include "common/types.h"

class EEBus;
class Vif;
class Gif;
struct Sif;
struct Intc;

// EE DMA controller (10 channels). Transfers are performed eagerly in bursts;
// channels that stall (VIF IRQ, empty SIF FIFO) are retried from run().
class Dmac {
public:
    enum Channel { VIF0 = 0, VIF1, GIF, IPU_FROM, IPU_TO, SIF0, SIF1, SIF2, SPR_FROM, SPR_TO };
    Dmac(EEBus& bus, Vif& vif0, Vif& vif1, Gif& gif, Sif& sif, Intc& intc)
        : bus_(bus), vif0_(vif0), vif1_(vif1), gif_(gif), sif_(sif), intc_(intc) {}
    void reset();
    void run();  // progress active channels
    u32 read(u32 addr);
    void write(u32 addr, u32 value);
    bool int1_pending() const;
    bool cpcond0() const;
    bool channel_active(int ch) const { return (ch_[ch].chcr >> 8) & 1; }

private:
    struct Chan {
        u32 chcr = 0, madr = 0, qwc = 0, tadr = 0, asr[2] = {}, sadr = 0;
        bool tag_end = false;  // the current tag ends the chain once its data is sent
    };
    static int channel_from_addr(u32 addr);
    void transfer(int ch);
    void finish(int ch);
    bool send_qwords(int ch, u32& count);  // normal/chain source transfers
    bool read_source_tag(int ch);
    u128* qw_ptr(u32 addr, bool spr);

    Chan ch_[10];
    u32 ctrl_ = 0, stat_ = 0, pcr_ = 0, sqwc_ = 0, rbsr_ = 0, rbor_ = 0, stadr_ = 0, enable_ = 0x1201;
    EEBus& bus_;
    Vif& vif0_;
    Vif& vif1_;
    Gif& gif_;
    Sif& sif_;
    Intc& intc_;
};
