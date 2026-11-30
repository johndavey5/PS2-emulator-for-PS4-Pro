// Desktop front end (Linux/Windows/macOS) using SDL2. Used for development and testing;
// the PS4 front end (src/platform/ps4) shares all of the UI and emulation code.
#include "ui/app.h"
#include "common/log.h"
#include <SDL.h>
#include <cstdio>
#include <string>
#include <thread>
#include <chrono>

static u32 key_to_button(SDL_Keycode k) {
    switch (k) {
        case SDLK_UP: return BTN_UP;
        case SDLK_DOWN: return BTN_DOWN;
        case SDLK_LEFT: return BTN_LEFT;
        case SDLK_RIGHT: return BTN_RIGHT;
        case SDLK_x: case SDLK_RETURN: return BTN_CROSS;
        case SDLK_z: case SDLK_BACKSPACE: return BTN_CIRCLE;
        case SDLK_a: return BTN_SQUARE;
        case SDLK_s: return BTN_TRIANGLE;
        case SDLK_q: return BTN_L1;
        case SDLK_w: case SDLK_f: return BTN_R1;
        case SDLK_1: return BTN_L2;
        case SDLK_2: return BTN_R2;
        case SDLK_SPACE: return BTN_START;
        case SDLK_TAB: return BTN_SELECT;
        case SDLK_ESCAPE: return BTN_MENU;
        default: return 0;
    }
}

static u32 pad_to_button(Uint8 b) {
    switch (b) {
        case SDL_CONTROLLER_BUTTON_DPAD_UP: return BTN_UP;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return BTN_DOWN;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return BTN_LEFT;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return BTN_RIGHT;
        case SDL_CONTROLLER_BUTTON_A: return BTN_CROSS;
        case SDL_CONTROLLER_BUTTON_B: return BTN_CIRCLE;
        case SDL_CONTROLLER_BUTTON_X: return BTN_SQUARE;
        case SDL_CONTROLLER_BUTTON_Y: return BTN_TRIANGLE;
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return BTN_L1;
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return BTN_R1;
        case SDL_CONTROLLER_BUTTON_START: return BTN_START;
        case SDL_CONTROLLER_BUTTON_BACK: return BTN_SELECT;
        case SDL_CONTROLLER_BUTTON_LEFTSTICK: return BTN_L3;
        case SDL_CONTROLLER_BUTTON_RIGHTSTICK: return BTN_R3;
        case SDL_CONTROLLER_BUTTON_GUIDE: case SDL_CONTROLLER_BUTTON_TOUCHPAD: return BTN_MENU;
        default: return 0;
    }
}

static bool save_screenshot(const Canvas& c, const char* path) {
    SDL_Surface* s = SDL_CreateRGBSurfaceWithFormatFrom((void*)c.px.data(), c.w, c.h, 32, c.w * 4, SDL_PIXELFORMAT_RGBA32);
    if (!s) return false;
    bool ok = SDL_SaveBMP(s, path) == 0;
    SDL_FreeSurface(s);
    return ok;
}

int main(int argc, char** argv) {
    std::string root = "ps2emu_data";
    std::vector<std::string> browse;  // --browse DIR (repeatable): folders offered by the file manager
    std::vector<std::string> drives;  // --drive DEV (repeatable): optical drives to watch
    int cw = 1280, ch = 720;          // --size WxH: UI resolution
    const char* screenshot = nullptr;
    int screenshot_frames = 30;
    std::vector<u32> scripted;  // buttons to press in screenshot mode, one per frame
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--screenshot" && i + 1 < argc) screenshot = argv[++i];
        else if (a == "--browse" && i + 1 < argc) browse.push_back(argv[++i]);
        else if (a == "--drive" && i + 1 < argc) drives.push_back(argv[++i]);
        else if (a == "--size" && i + 1 < argc) std::sscanf(argv[++i], "%dx%d", &cw, &ch);
        else if (a == "--frames" && i + 1 < argc) screenshot_frames = std::atoi(argv[++i]);
        else if (a == "--press" && i + 1 < argc) {
            std::string k = argv[++i];
            u32 b = k == "cross" ? (u32)BTN_CROSS : k == "square" ? (u32)BTN_SQUARE : k == "right" ? (u32)BTN_RIGHT
                  : k == "down" ? (u32)BTN_DOWN : k == "menu" ? (u32)BTN_MENU : k == "r1" ? (u32)BTN_R1
                  : k == "triangle" ? (u32)BTN_TRIANGLE : k == "circle" ? (u32)BTN_CIRCLE : k == "l1" ? (u32)BTN_L1
                  : k == "left" ? (u32)BTN_LEFT : k == "up" ? (u32)BTN_UP : 0u;
            scripted.push_back(b);
            scripted.push_back(0);
        } else root = a;
    }

    Canvas canvas(cw, ch);
    if (drives.empty()) drives = {"/dev/sr0", "/dev/sr1", "/dev/cdrom"};
    if (browse.empty()) {
        const char* home = std::getenv("HOME");
        browse = {home ? home : "/", "/media", "/mnt"};
    }
    App app(root, {}, browse, drives);

    if (screenshot) {
        // Headless: run some frames (letting cover downloads finish) and save the canvas.
        for (int f = 0; f < screenshot_frames; f++) {
            InputState in;
            if ((size_t)f < scripted.size()) in.buttons = scripted[f];
            if (std::getenv("PS2EMU_WAIT_MS") && f == (int)scripted.size()) std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(std::getenv("PS2EMU_WAIT_MS"))));
            app.frame(in, canvas);
            std::this_thread::sleep_for(std::chrono::milliseconds(33));
        }
        if (std::getenv("PS2EMU_DIRECT") && app.in_game()) {  // test the console fast path
            Canvas big(1920, 1080);
            if (app.present_direct(big.px.data(), 1920, 1080, 1920, false)) {
                bool ok2 = save_screenshot(big, screenshot);
                std::printf("screenshot %s (direct 1080p): %s\n", screenshot, ok2 ? "ok" : SDL_GetError());
                return ok2 ? 0 : 1;
            }
        }
        bool ok = save_screenshot(canvas, screenshot);
        std::printf("screenshot %s: %s\n", screenshot, ok ? "ok" : SDL_GetError());
        return ok ? 0 : 1;
    }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Window* win = SDL_CreateWindow("PS2EMU", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720,
                                       SDL_WINDOW_RESIZABLE);
    SDL_Renderer* ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) ren = SDL_CreateRenderer(win, -1, 0);
    SDL_RenderSetLogicalSize(ren, canvas.w, canvas.h);
    SDL_Texture* tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, canvas.w, canvas.h);

    SDL_GameController* pad = nullptr;
    InputState in;
    u32 key_buttons = 0, pad_buttons = 0;
    bool running = true;
    while (running && !app.quit_requested()) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            switch (e.type) {
                case SDL_QUIT: running = false; break;
                case SDL_KEYDOWN: key_buttons |= key_to_button(e.key.keysym.sym); break;
                case SDL_KEYUP: key_buttons &= ~key_to_button(e.key.keysym.sym); break;
                case SDL_CONTROLLERDEVICEADDED: if (!pad) pad = SDL_GameControllerOpen(e.cdevice.which); break;
                case SDL_CONTROLLERBUTTONDOWN: pad_buttons |= pad_to_button(e.cbutton.button); break;
                case SDL_CONTROLLERBUTTONUP: pad_buttons &= ~pad_to_button(e.cbutton.button); break;
            }
        }
        in.buttons = key_buttons | pad_buttons;
        if (pad) {
            auto axis = [&](SDL_GameControllerAxis a) { return (u8)((SDL_GameControllerGetAxis(pad, a) + 32768) >> 8); };
            in.lx = axis(SDL_CONTROLLER_AXIS_LEFTX); in.ly = axis(SDL_CONTROLLER_AXIS_LEFTY);
            in.rx = axis(SDL_CONTROLLER_AXIS_RIGHTX); in.ry = axis(SDL_CONTROLLER_AXIS_RIGHTY);
            if (SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 16000) in.buttons |= BTN_L2;
            if (SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 16000) in.buttons |= BTN_R2;
        }
        app.frame(in, canvas);
        SDL_UpdateTexture(tex, nullptr, canvas.px.data(), canvas.w * 4);
        SDL_RenderClear(ren);
        SDL_RenderCopy(ren, tex, nullptr, nullptr);
        SDL_RenderPresent(ren);
    }
    SDL_Quit();
    return 0;
}
