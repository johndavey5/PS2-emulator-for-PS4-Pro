#pragma once
#include "canvas.h"
#include "scaler.h"
#include "input.h"
#include "library/game_library.h"
#include "library/file_copier.h"
#include "library/fs_util.h"
#include <map>
#include <memory>
#include <string>

class System;

// The main application: game library browser + emulator host.
class App {
public:
    // browse_roots: places the file manager offers (e.g. USB mount points). Missing ones are hidden.
    App(const std::string& data_root, const std::vector<std::string>& extra_iso_dirs = {},
        const std::vector<std::string>& browse_roots = {});
    ~App();
    // Advances one display frame: handles input, runs emulation, draws into the canvas.
    void frame(const InputState& in, Canvas& canvas);
    bool quit_requested() const { return quit_; }
    // Short platform status shown in the library header (e.g. "PS4 Pro mode").
    void set_platform_info(const std::string& s, bool warn) { platform_info_ = s; platform_warn_ = warn; }
    bool in_game() const { return screen_ == Screen::Game || screen_ == Screen::Paused; }
    // Fast path for consoles: while a game runs (not paused), frame() skips the UI canvas and
    // present_direct() scales the emulator image straight into the window surface.
    void set_direct_present(bool on) { direct_present_ = on; }
    bool present_direct(u32* dst, int w, int h, int pitch, bool swap_rb);

private:
    enum class Screen { Library, BiosSelect, Game, Paused, Message, Files };
    void handle_library(u32 pressed);
    void handle_bios(u32 pressed);
    void handle_paused(u32 pressed);
    void handle_files(u32 pressed);
    void draw_files(Canvas& c);
    void draw_copy_progress(Canvas& c, int x, int y, int w);
    void open_dir(const std::string& dir);
    struct FileInfo { FileKind kind = FileKind::Other; std::string detail; };
    const FileInfo& info_for(const fs::DirEntry& e);
    std::string dest_for(const fs::DirEntry& e, const FileInfo& fi);
    void copy_entries(const std::vector<fs::DirEntry>& entries);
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
    std::string platform_info_;
    bool platform_warn_ = false;
    // File manager
    std::vector<std::string> browse_roots_;
    std::string cur_dir_;  // empty = list of drives
    std::vector<fs::DirEntry> dir_entries_;
    int file_sel_ = 0, file_scroll_ = 0;
    std::map<std::string, FileInfo> file_info_;
    FileCopier copier_;
    FrameScaler scaler_;
    bool direct_present_ = false;
    double fps_ = 0;
    u64 fps_frames_ = 0;
    u64 fps_t0_ = 0;
};
