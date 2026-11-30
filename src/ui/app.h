#pragma once
#include "canvas.h"
#include "input.h"
#include "scaler.h"
#include "library/disc_drive.h"
#include "library/file_copier.h"
#include "library/fs_util.h"
#include "library/game_library.h"
#include <map>
#include <memory>
#include <string>

class System;

// The main application: game library, USB copy, disc ripping and the emulator host.
// Everything is drawn into a Canvas; the layout is designed at 1920x1080 and scaled.
class App {
public:
    // data_root: app folder. extra_iso_dirs: more ISO folders (USB). browse_roots: places the
    // file manager offers. drive_devices: optical drive device nodes to watch for PS2 discs.
    App(const std::string& data_root, const std::vector<std::string>& extra_iso_dirs = {},
        const std::vector<std::string>& browse_roots = {}, const std::vector<std::string>& drive_devices = {});
    ~App();
    // Advances one display frame: handles input, runs emulation, draws into the canvas.
    void frame(const InputState& in, Canvas& canvas);
    bool quit_requested() const { return quit_; }
    bool in_game() const { return screen_ == Screen::Game || screen_ == Screen::Paused; }
    // Short platform status shown in the top bar (e.g. "PS4 Pro mode").
    void set_platform_info(const std::string& s, bool warn) { platform_info_ = s; platform_warn_ = warn; }
    // Fast path for consoles: while a game runs (not paused), frame() skips the UI canvas and
    // present_direct() scales the emulator image straight into the window surface.
    void set_direct_present(bool on) { direct_present_ = on; }
    bool present_direct(u32* dst, int w, int h, int pitch, bool swap_rb);

private:
    enum class Screen { Library, BiosSelect, Files, Disc, Game, Paused, Message };

    // input
    void handle_library(u32 pressed);
    void handle_bios(u32 pressed);
    void handle_files(u32 pressed);
    void handle_disc(u32 pressed);
    void handle_paused(u32 pressed);
    // drawing
    void draw_background(Canvas& c);
    void draw_top_bar(Canvas& c, const std::string& title);
    void draw_hints(Canvas& c, const std::vector<std::pair<PadGlyph, std::string>>& hints);
    void draw_library(Canvas& c);
    void draw_bios(Canvas& c);
    void draw_files(Canvas& c);
    void draw_disc(Canvas& c);
    void draw_game(Canvas& c);
    void draw_paused(Canvas& c);
    void draw_message(Canvas& c);
    void draw_progress_card(Canvas& c, const std::string& title, const std::string& name, unsigned long long done,
                            unsigned long long total, double bytes_per_s);
    void draw_toast(Canvas& c);
    float S(float v) const { return v * scale_; }

    // actions
    void launch(GameEntry* g);
    void stop_game();
    void rescan();
    void load_settings();
    void save_settings();
    const Image* cover_for(GameEntry* g);
    const Image* cover_image(const std::string& path);
    // Cover pre-scaled to exactly w x h (cached), for fast drawing.
    const Image* cover_sized(const Image* src, const std::string& path, int w, int h);
    std::map<std::string, Image> sized_cache_;
    void show_message(const std::string& title, const std::string& body, bool error = false);
    void toast(const std::string& msg);

    // file manager
    void open_dir(const std::string& dir);
    struct FileInfo { FileKind kind = FileKind::Other; std::string detail; };
    const FileInfo& info_for(const fs::DirEntry& e);
    std::string dest_for(const fs::DirEntry& e, const FileInfo& fi);
    void copy_entries(const std::vector<fs::DirEntry>& entries);

    GameLibrary lib_;
    Screen screen_ = Screen::Library;
    std::vector<GameEntry*> games_;
    std::vector<BiosInfo> bios_;
    int sel_ = 0, bios_sel_ = 0, pause_sel_ = 0;
    float anim_sel_ = 0;  // animated carousel position
    std::string bios_file_;
    u32 prev_buttons_ = 0;
    u32 repeat_frames_ = 0;
    int covers_seen_ = -1;
    std::map<std::string, Image> cover_cache_;
    std::unique_ptr<System> sys_;
    GameEntry* running_ = nullptr;
    std::vector<u32> frame_px_;
    int frame_w_ = 0, frame_h_ = 0;
    std::string msg_title_, msg_body_;
    bool msg_error_ = false;
    Screen msg_return_ = Screen::Library;
    bool quit_ = false;
    double fps_ = 0;
    u64 fps_frames_ = 0, fps_t0_ = 0;
    std::string platform_info_;
    bool platform_warn_ = false;
    float scale_ = 1.0f;
    u64 frame_counter_ = 0;

    // background cache (gradient + blurred cover of the selection)
    std::vector<u32> bg_px_;
    std::string bg_key_;

    // toast
    std::string toast_msg_;
    u64 toast_until_ = 0;

    // file manager
    std::vector<std::string> browse_roots_;
    std::string cur_dir_;
    std::vector<fs::DirEntry> dir_entries_;
    int file_sel_ = 0, file_scroll_ = 0;
    std::map<std::string, FileInfo> file_info_;
    FileCopier copier_;

    // disc drive
    std::unique_ptr<DriveMonitor> drives_;
    DiscRipper ripper_;
    int drive_seen_ = 0;

    // transfer speed (shared by copy and rip progress)
    u64 speed_t0_ = 0;
    unsigned long long speed_b0_ = 0;
    double speed_ = 0;

    FrameScaler scaler_;
    bool direct_present_ = false;
};
