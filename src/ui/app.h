#pragma once
#include "canvas.h"
#include "input.h"
#include "library/game_library.h"
#include <map>
#include <memory>
#include <string>

class System;

// The main application: game library browser + emulator host.
class App {
public:
    explicit App(const std::string& data_root, const std::vector<std::string>& extra_iso_dirs = {});
    ~App();
    // Advances one display frame: handles input, runs emulation, draws into the canvas.
    void frame(const InputState& in, Canvas& canvas);
    bool quit_requested() const { return quit_; }
    bool in_game() const { return screen_ == Screen::Game || screen_ == Screen::Paused; }

private:
    enum class Screen { Library, BiosSelect, Game, Paused, Message };
    void handle_library(u32 pressed);
    void handle_bios(u32 pressed);
    void handle_paused(u32 pressed);
    void draw_library(Canvas& c);
    void draw_bios(Canvas& c);
    void draw_game(Canvas& c);
    void draw_paused(Canvas& c);
    void draw_message(Canvas& c);
    void launch(GameEntry* g);
    void stop_game();
    void load_settings();
    void save_settings();
    const Image* cover_for(GameEntry* g);
    void show_message(const std::string& title, const std::string& body);

    GameLibrary lib_;
    Screen screen_ = Screen::Library;
    std::vector<GameEntry*> games_;
    std::vector<BiosInfo> bios_;
    int sel_ = 0, scroll_row_ = 0, bios_sel_ = 0, pause_sel_ = 0;
    std::string bios_file_;  // chosen BIOS file name (persisted)
    u32 prev_buttons_ = 0;
    u32 repeat_frames_ = 0;
    int covers_seen_ = -1;
    std::map<std::string, Image> cover_cache_;
    std::unique_ptr<System> sys_;
    GameEntry* running_ = nullptr;
    std::vector<u32> frame_px_;
    int frame_w_ = 0, frame_h_ = 0;
    std::string msg_title_, msg_body_;
    Screen msg_return_ = Screen::Library;
    bool quit_ = false;
    double fps_ = 0;
    u64 fps_frames_ = 0;
    u64 fps_t0_ = 0;
};
