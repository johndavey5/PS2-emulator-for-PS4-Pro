// PS4 front end (jailbroken console, OpenOrbis toolchain). Video + DualShock 4 input via
// the OpenOrbis SDL2 port; all UI and emulation code is shared with the desktop build.
//
// Data folders (create with FTP or let the app create them on first run):
//   /data/ps2emu/bios    PS2 BIOS dumps
//   /data/ps2emu/isos    PS2 game ISOs
//   /data/ps2emu/covers  downloaded cover art (automatic)
// ISOs on a USB drive are also picked up from /mnt/usb0/ps2emu/isos and /mnt/usb1/ps2emu/isos.
#include "ui/app.h"
#include "common/log.h"
#include <SDL2/SDL.h>
#include <orbis/libkernel.h>
#include <cstdio>

// OpenOrbis SDL2 joystick button indices for the DualShock 4
enum Ds4 {
    DS4_CROSS = 0, DS4_CIRCLE, DS4_SQUARE, DS4_TRIANGLE, DS4_L1, DS4_R1,
    DS4_OPTIONS = 9, DS4_L3 = 11, DS4_R3, DS4_UP, DS4_DOWN, DS4_LEFT, DS4_RIGHT, DS4_TOUCHPAD, DS4_L2, DS4_R2,
};

static u32 map_button(int b) {
    switch (b) {
        case DS4_CROSS: return BTN_CROSS;
        case DS4_CIRCLE: return BTN_CIRCLE;
        case DS4_SQUARE: return BTN_SQUARE;
        case DS4_TRIANGLE: return BTN_TRIANGLE;
        case DS4_L1: return BTN_L1;
        case DS4_R1: return BTN_R1;
        case DS4_L2: return BTN_L2;
        case DS4_R2: return BTN_R2;
        case DS4_L3: return BTN_L3;
        case DS4_R3: return BTN_R3;
        case DS4_OPTIONS: return BTN_START;
        case DS4_TOUCHPAD: return BTN_SELECT;
        case DS4_UP: return BTN_UP;
        case DS4_DOWN: return BTN_DOWN;
        case DS4_LEFT: return BTN_LEFT;
        case DS4_RIGHT: return BTN_RIGHT;
        default: return 0;
    }
}

int main(int, char**) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK) != 0) {
        std::printf("SDL_Init failed: %s\n", SDL_GetError());
        for (;;) {}
    }
    const int W = 1920, H = 1080;
    SDL_Window* window = SDL_CreateWindow("PS2EMU", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, W, H, 0);
    SDL_Surface* surface = SDL_GetWindowSurface(window);
    SDL_Joystick* joy = SDL_NumJoysticks() > 0 ? SDL_JoystickOpen(0) : nullptr;

    Canvas canvas(W, H);  // menus render at native 1080p
    // PS4 Pro: the package declares NEO-mode support (see Makefile), so a Pro runs us at full
    // clocks. Report what we actually got so a misconfiguration is visible.
    bool pro_console = sceKernelHasNeoMode() != 0;
    bool pro_mode = sceKernelIsNeoMode() != 0;
    std::printf("PS4 Pro console: %d, Pro (NEO) mode active: %d\n", pro_console, pro_mode);
    App app("/data/ps2emu", {"/mnt/usb0/ps2emu/isos", "/mnt/usb1/ps2emu/isos"},
            {"/mnt/usb0", "/mnt/usb1", "/mnt/usb2", "/mnt/usb3", "/mnt/usb4", "/mnt/usb5", "/mnt/usb6", "/mnt/usb7"},
            {"/dev/cd0", "/dev/cd1", "/dev/cd2"});  // optical drives (FreeBSD cd(4) nodes)
    if (pro_mode) app.set_platform_info("PS4 Pro mode: ON (CPU 2.1 GHz)", false);
    else if (pro_console) app.set_platform_info("PS4 Pro mode: OFF - enable Settings > System > Boost Mode", true);
    else app.set_platform_info("Standard PS4 (no Pro boost available)", true);
    app.set_direct_present(true);
    InputState in;
    u32 buttons = 0;
    std::vector<u32> scaled((size_t)W * H);

    while (!app.quit_requested()) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_JOYBUTTONDOWN) buttons |= map_button(e.jbutton.button);
            else if (e.type == SDL_JOYBUTTONUP) buttons &= ~map_button(e.jbutton.button);
            else if (e.type == SDL_JOYAXISMOTION) {
                u8 v = (u8)((e.jaxis.value + 32768) >> 8);
                switch (e.jaxis.axis) { case 0: in.lx = v; break; case 1: in.ly = v; break; case 2: in.rx = v; break; case 3: in.ry = v; break; }
            }
        }
        // Controls: OPTIONS = START, touchpad click = SELECT (SHARE is reserved by the system),
        // L3 + R3 together = emulator menu (pause / reset / quit to library).
        in.buttons = buttons;
        if ((buttons & BTN_L3) && (buttons & BTN_R3)) in.buttons = (buttons & ~(BTN_L3 | BTN_R3)) | BTN_MENU;
        app.frame(in, canvas);

        SDL_LockSurface(surface);
        u8* dst = (u8*)surface->pixels;
        // In game: the emulator image goes straight to the 1080p surface (fast path).
        if (app.present_direct((u32*)dst, W, H, surface->pitch / 4, true)) {
            SDL_UnlockSurface(surface);
            SDL_UpdateWindowSurface(window);
            continue;
        }
        // Menus: the canvas is already 1920x1080; convert RGBA -> the surface's BGRA order.
        for (int y = 0; y < H; y++) {
            const u32* srow = &canvas.px[(size_t)y * canvas.w];
            u32* drow = (u32*)(dst + (size_t)y * surface->pitch);
            for (int x = 0; x < W; x++) {
                u32 c = srow[x];
                drow[x] = 0xFF000000u | ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF);
            }
        }
        SDL_UnlockSurface(surface);
        SDL_UpdateWindowSurface(window);
    }
    (void)joy;
    SDL_Quit();
    return 0;
}
