#pragma once
#include "common/types.h"

// Abstract controller state shared by every platform front end.
enum Button : u32 {
    BTN_UP = 1 << 0, BTN_DOWN = 1 << 1, BTN_LEFT = 1 << 2, BTN_RIGHT = 1 << 3,
    BTN_CROSS = 1 << 4, BTN_CIRCLE = 1 << 5, BTN_SQUARE = 1 << 6, BTN_TRIANGLE = 1 << 7,
    BTN_L1 = 1 << 8, BTN_R1 = 1 << 9, BTN_L2 = 1 << 10, BTN_R2 = 1 << 11,
    BTN_START = 1 << 12, BTN_SELECT = 1 << 13, BTN_L3 = 1 << 14, BTN_R3 = 1 << 15,
    BTN_MENU = 1 << 16,  // platform "home"/touchpad: opens the emulator pause menu
};

struct InputState {
    u32 buttons = 0;
    u8 lx = 0x80, ly = 0x80, rx = 0x80, ry = 0x80;
};
