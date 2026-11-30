#pragma once
#include "common/types.h"
class GS;

// GS Interface: unpacks GIF packets from PATH1 (VU1 XGKICK), PATH2 (VIF1 DIRECT)
// and PATH3 (GIF DMA) into GS register writes.
class Gif {
public:
    explicit Gif(GS& gs) : gs_(gs) {}
    void reset();
    // Feeds one qword to the given path (1..3). Returns true if the packet ended (EOP done).
    bool write_qw(int path, const u128& qw);
    bool path_idle(int path) const { return !p_[path - 1].active; }
    u32 read(u32 addr);
    void write(u32 addr, u32 value);
    bool path3_masked = false;

private:
    struct PathState {
        bool active = false;
        u64 regs = 0;
        u32 nloop = 0, nreg = 0, reg_index = 0, flg = 0;
        bool eop = false;
    };
    PathState p_[3];
    u32 ctrl_ = 0, mode_ = 0;
    GS& gs_;
};
