#include "app.h"
#include "core/system.h"
#include "library/fs_util.h"
#include "common/log.h"
#include <algorithm>
#include <chrono>

static const u32 kBg = rgb(18, 20, 32), kPanel = rgb(32, 36, 56), kAccent = rgb(70, 130, 255);
static const u32 kText = rgb(235, 235, 245), kDim = rgb(140, 145, 170), kWarn = rgb(255, 190, 70);
static const int kCols = 7, kCoverW = 150, kCoverH = 212, kGapX = 24, kGapY = 62;

static u64 now_ms() {
    return (u64)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

static AppPaths make_paths(const std::string& root, const std::vector<std::string>& extra) {
    AppPaths p = AppPaths::from_root(root);
    p.extra_isos = extra;
    return p;
}

App::App(const std::string& root, const std::vector<std::string>& extra) : lib_(make_paths(root, extra)) {
    load_settings();
    lib_.load_title_db();
    lib_.rescan();
    games_ = lib_.games();
    bios_ = lib_.bios();
    for (size_t i = 0; i < bios_.size(); i++)
        if (bios_[i].file_name == bios_file_) bios_sel_ = (int)i;
}

App::~App() { stop_game(); }

void App::load_settings() {
    std::vector<u8> data;
    if (!fs::read_file(fs::join(lib_.paths().config, "settings.ini"), data)) return;
    std::string s(data.begin(), data.end());
    size_t p = s.find("bios=");
    if (p != std::string::npos) {
        size_t e = s.find('\n', p);
        bios_file_ = s.substr(p + 5, e == std::string::npos ? std::string::npos : e - p - 5);
    }
}

void App::save_settings() {
    std::string s = "bios=" + bios_file_ + "\n";
    fs::write_file(fs::join(lib_.paths().config, "settings.ini"), s.data(), s.size());
}

const Image* App::cover_for(GameEntry* g) {
    if (g->cover_state != CoverState::Ready) return nullptr;
    auto it = cover_cache_.find(g->cover_path);
    if (it != cover_cache_.end()) return it->second.empty() ? nullptr : &it->second;
    Image img;
    load_image(g->cover_path, img, kCoverW, kCoverH);
    auto& slot = cover_cache_[g->cover_path] = std::move(img);
    return slot.empty() ? nullptr : &slot;
}

void App::show_message(const std::string& title, const std::string& body) {
    msg_title_ = title;
    msg_body_ = body;
    msg_return_ = screen_ == Screen::Message ? Screen::Library : screen_;
    screen_ = Screen::Message;
}

void App::launch(GameEntry* g) {
    if (bios_.empty()) {
        show_message("No BIOS found", "Copy a PS2 BIOS dump into:\n" + lib_.paths().bios);
        return;
    }
    const BiosInfo& b = bios_[std::clamp(bios_sel_, 0, (int)bios_.size() - 1)];
    std::vector<u8> rom;
    if (!load_bios(b.path, rom)) {
        show_message("BIOS error", "Could not read " + b.file_name);
        return;
    }
    sys_ = std::make_unique<System>();
    if (!sys_->ee().enable_jit(true)) LOGW("app", "JIT unavailable, using the interpreter");
    sys_->load_bios(rom);
    if (!sys_->insert_disc(g->path)) {
        sys_.reset();
        show_message("Disc error", "Could not open " + g->file_name);
        return;
    }
    sys_->reset(true);
    running_ = g;
    screen_ = Screen::Game;
    frame_w_ = frame_h_ = 0;
    fps_t0_ = now_ms();
    fps_frames_ = 0;
    LOGI("app", "launching %s (%s) with BIOS %s", g->title.c_str(), g->serial.c_str(), b.file_name.c_str());
}

void App::stop_game() {
    sys_.reset();
    running_ = nullptr;
}

void App::frame(const InputState& in, Canvas& c) {
    u32 pressed = in.buttons & ~prev_buttons_;
    // Auto-repeat for held d-pad directions in menus.
    u32 dirs = in.buttons & (BTN_UP | BTN_DOWN | BTN_LEFT | BTN_RIGHT);
    if (dirs && dirs == (prev_buttons_ & dirs)) {
        if (++repeat_frames_ > 18 && repeat_frames_ % 5 == 0) pressed |= dirs;
    } else {
        repeat_frames_ = 0;
    }
    prev_buttons_ = in.buttons;

    switch (screen_) {
        case Screen::Library: handle_library(pressed); break;
        case Screen::BiosSelect: handle_bios(pressed); break;
        case Screen::Paused: handle_paused(pressed); break;
        case Screen::Message:
            if (pressed & (BTN_CROSS | BTN_CIRCLE)) screen_ = msg_return_;
            break;
        case Screen::Game: {
            if (pressed & BTN_MENU) { screen_ = Screen::Paused; pause_sel_ = 0; break; }
            // Map to PS2 pad (active-low): SELECT L3 R3 START UP RIGHT DOWN LEFT L2 R2 L1 R1 TRI CIR CRO SQU
            static const u32 order[16] = {BTN_SELECT, BTN_L3, BTN_R3, BTN_START, BTN_UP, BTN_RIGHT, BTN_DOWN, BTN_LEFT,
                                          BTN_L2, BTN_R2, BTN_L1, BTN_R1, BTN_TRIANGLE, BTN_CIRCLE, BTN_CROSS, BTN_SQUARE};
            u16 pad = 0xFFFF;
            for (int i = 0; i < 16; i++) if (in.buttons & order[i]) pad &= ~(1u << i);
            sys_->pads[0].buttons = pad;
            sys_->pads[0].lx = in.lx; sys_->pads[0].ly = in.ly;
            sys_->pads[0].rx = in.rx; sys_->pads[0].ry = in.ry;
            sys_->run_frame();
            int w, h;
            if (sys_->gs().get_display(frame_px_, w, h)) { frame_w_ = w; frame_h_ = h; }
            fps_frames_++;
            u64 t = now_ms();
            if (t - fps_t0_ >= 1000) { fps_ = fps_frames_ * 1000.0 / (t - fps_t0_); fps_frames_ = 0; fps_t0_ = t; }
            break;
        }
    }

    switch (screen_) {
        case Screen::Library: draw_library(c); break;
        case Screen::BiosSelect: draw_bios(c); break;
        case Screen::Game: draw_game(c); break;
        case Screen::Paused: draw_game(c); draw_paused(c); break;
        case Screen::Message:
            if (msg_return_ == Screen::Game || msg_return_ == Screen::Paused) draw_game(c);
            else draw_library(c);
            draw_message(c);
            break;
    }
}

void App::handle_library(u32 p) {
    int n = (int)games_.size();
    if (p & BTN_TRIANGLE) {  // rescan folders
        lib_.rescan();
        games_ = lib_.games();
        bios_ = lib_.bios();
        cover_cache_.clear();
        sel_ = std::min(sel_, std::max(0, (int)games_.size() - 1));
        return;
    }
    if (p & BTN_SQUARE) { screen_ = Screen::BiosSelect; return; }
    if (n == 0) return;
    if (p & BTN_RIGHT) sel_ = std::min(n - 1, sel_ + 1);
    if (p & BTN_LEFT) sel_ = std::max(0, sel_ - 1);
    if (p & BTN_DOWN) sel_ = std::min(n - 1, sel_ + kCols);
    if (p & BTN_UP) sel_ = std::max(0, sel_ - kCols);
    if (p & (BTN_CROSS | BTN_START)) launch(games_[sel_]);
}

void App::handle_bios(u32 p) {
    int n = (int)bios_.size();
    if (p & (BTN_CIRCLE | BTN_SQUARE)) { screen_ = Screen::Library; return; }
    if (n == 0) return;
    if (p & BTN_DOWN) bios_sel_ = std::min(n - 1, bios_sel_ + 1);
    if (p & BTN_UP) bios_sel_ = std::max(0, bios_sel_ - 1);
    if (p & BTN_CROSS) {
        bios_file_ = bios_[bios_sel_].file_name;
        save_settings();
        screen_ = Screen::Library;
    }
}

void App::handle_paused(u32 p) {
    if (p & (BTN_MENU | BTN_CIRCLE)) { screen_ = Screen::Game; return; }
    if (p & BTN_DOWN) pause_sel_ = std::min(2, pause_sel_ + 1);
    if (p & BTN_UP) pause_sel_ = std::max(0, pause_sel_ - 1);
    if (p & BTN_CROSS) {
        switch (pause_sel_) {
            case 0: screen_ = Screen::Game; break;
            case 1: sys_->reset(true); screen_ = Screen::Game; break;
            case 2: stop_game(); screen_ = Screen::Library; break;
        }
    }
}

// ---------------- Drawing ----------------
static void wrap_text(Canvas& c, int x, int y, int max_w, const std::string& s, int scale, u32 col, int max_lines) {
    int chars = std::max(1, max_w / (8 * scale));
    int line = 0;
    size_t i = 0;
    while (i < s.size() && line < max_lines) {
        size_t n = std::min<size_t>(chars, s.size() - i);
        if (i + n < s.size()) {
            size_t sp = s.rfind(' ', i + n);
            if (sp != std::string::npos && sp > i) n = sp - i;
        }
        std::string part = s.substr(i, n);
        if (line == max_lines - 1 && i + n < s.size() && part.size() > 2) part = part.substr(0, part.size() - 2) + "..";
        c.text(x, y + line * (8 * scale + 4), part, scale, col);
        i += n;
        while (i < s.size() && s[i] == ' ') i++;
        line++;
    }
}

void App::draw_library(Canvas& c) {
    int v = lib_.covers_version.load();
    if (v != covers_seen_) {  // a download finished: drop "missing" cache entries
        covers_seen_ = v;
        for (auto it = cover_cache_.begin(); it != cover_cache_.end();)
            it = it->second.empty() ? cover_cache_.erase(it) : std::next(it);
    }
    c.clear(kBg);
    c.fill_rect(0, 0, c.w, 64, kPanel);
    c.text(32, 20, "PS2EMU", 3, kAccent);
    std::string bios_label = bios_.empty() ? "BIOS: none" : "BIOS: " + bios_[std::clamp(bios_sel_, 0, (int)bios_.size() - 1)].description;
    c.text(c.w - 32 - Canvas::text_width(bios_label, 2), 24, bios_label, 2, bios_.empty() ? kWarn : kDim);

    int grid_w = kCols * kCoverW + (kCols - 1) * kGapX;
    int gx = (c.w - grid_w) / 2, gy = 96;
    if (games_.empty()) {
        c.text(gx, gy + 40, "No PS2 games found.", 3, kText);
        wrap_text(c, gx, gy + 100, grid_w, "Copy your PS2 game ISOs (.iso) into: " + lib_.paths().isos, 2, kDim, 3);
        wrap_text(c, gx, gy + 170, grid_w, "then press TRIANGLE to rescan.", 2, kDim, 1);
    }
    int row_h = kCoverH + kGapY;
    int banner_h = bios_.empty() ? 76 : 0;
    int visible_rows = std::max(1, (c.h - gy - 48 - banner_h + kGapY - 30) / row_h);
    int sel_row = sel_ / kCols;
    if (sel_row < scroll_row_) scroll_row_ = sel_row;
    if (sel_row >= scroll_row_ + visible_rows) scroll_row_ = sel_row - visible_rows + 1;

    for (int i = scroll_row_ * kCols; i < (int)games_.size() && i < (scroll_row_ + visible_rows) * kCols; i++) {
        GameEntry* g = games_[i];
        int col = i % kCols, row = i / kCols - scroll_row_;
        int x = gx + col * (kCoverW + kGapX), y = gy + row * row_h;
        if (row >= visible_rows) break;
        const Image* img = cover_for(g);
        if (img) {
            c.blit_scaled(*img, x, y, kCoverW, kCoverH);
        } else {
            c.fill_rect(x, y, kCoverW, kCoverH, kPanel);
            const char* st = g->cover_state == CoverState::Downloading ? "loading..." : "no cover";
            c.text(x + (kCoverW - Canvas::text_width(st, 1)) / 2, y + kCoverH / 2 - 30, st, 1, kDim);
            wrap_text(c, x + 10, y + kCoverH / 2, kCoverW - 20, g->title, 1, kText, 4);
        }
        if (i == sel_) c.rect_outline(x - 5, y - 5, kCoverW + 10, kCoverH + 10, 4, kAccent);
        wrap_text(c, x, y + kCoverH + 8, kCoverW, g->title, 1, i == sel_ ? kText : kDim, 2);
        c.text(x, y + kCoverH + 34, g->serial, 1, rgb(100, 105, 130));
    }

    if (bios_.empty()) {
        c.fill_rect(0, c.h - 48 - banner_h, c.w, banner_h, rgb(70, 40, 20));
        wrap_text(c, 32, c.h - 48 - banner_h + 14, c.w - 64,
                  "No BIOS detected. Copy your PS2 BIOS dump (.bin) into: " + lib_.paths().bios, 2, kWarn, 2);
    }
    c.fill_rect(0, c.h - 48, c.w, 48, kPanel);
    std::string hint = "X: Play    SQUARE: Choose BIOS    TRIANGLE: Rescan    " + std::to_string(games_.size()) + " game(s)";
    c.text(32, c.h - 32, hint, 2, kDim);
}

void App::draw_bios(Canvas& c) {
    draw_library(c);
    c.blend_rect(0, 0, c.w, c.h, rgb(0, 0, 0), 170);
    int w = 900, h = 120 + (int)std::max<size_t>(1, bios_.size()) * 48, x = (c.w - w) / 2, y = (c.h - h) / 2;
    c.fill_rect(x, y, w, h, kPanel);
    c.rect_outline(x, y, w, h, 2, kAccent);
    c.text(x + 24, y + 24, "Select BIOS", 3, kText);
    if (bios_.empty()) {
        wrap_text(c, x + 24, y + 80, w - 48, "No BIOS files found in " + lib_.paths().bios, 2, kWarn, 2);
    }
    for (size_t i = 0; i < bios_.size(); i++) {
        int ry = y + 80 + (int)i * 48;
        if ((int)i == bios_sel_) c.fill_rect(x + 12, ry - 8, w - 24, 40, rgb(50, 60, 100));
        c.text(x + 24, ry, bios_[i].file_name, 2, kText);
        c.text(x + 420, ry, bios_[i].description, 2, kDim);
    }
    c.text(x + 24, y + h - 28, "X: Select   O: Back", 1, kDim);
}

void App::draw_game(Canvas& c) {
    c.clear(rgb(0, 0, 0));
    if (frame_w_ > 0 && frame_h_ > 0) {
        // 4:3 presentation, centered.
        int dh = c.h, dw = dh * 4 / 3;
        c.blit_scaled(frame_px_.data(), frame_w_, frame_h_, (c.w - dw) / 2, 0, dw, dh, true);
    } else {
        c.text(40, 40, "Booting...", 3, kDim);
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.1f FPS  %s", fps_, sys_ && sys_->ee().jit_enabled() ? "JIT" : "INTERP");
    c.text(8, 8, buf, 1, rgb(120, 255, 120));
}

void App::draw_paused(Canvas& c) {
    c.blend_rect(0, 0, c.w, c.h, rgb(0, 0, 0), 160);
    int w = 520, h = 260, x = (c.w - w) / 2, y = (c.h - h) / 2;
    c.fill_rect(x, y, w, h, kPanel);
    c.rect_outline(x, y, w, h, 2, kAccent);
    c.text(x + 24, y + 20, running_ ? running_->title.substr(0, 28) : "Paused", 2, kText);
    static const char* items[3] = {"Resume", "Reset", "Quit to library"};
    for (int i = 0; i < 3; i++) {
        int ry = y + 80 + i * 50;
        if (i == pause_sel_) c.fill_rect(x + 12, ry - 10, w - 24, 40, rgb(50, 60, 100));
        c.text(x + 32, ry, items[i], 2, kText);
    }
}

void App::draw_message(Canvas& c) {
    c.blend_rect(0, 0, c.w, c.h, rgb(0, 0, 0), 170);
    int w = 900, h = 220, x = (c.w - w) / 2, y = (c.h - h) / 2;
    c.fill_rect(x, y, w, h, kPanel);
    c.rect_outline(x, y, w, h, 2, kWarn);
    c.text(x + 24, y + 24, msg_title_, 3, kWarn);
    size_t nl = msg_body_.find('\n');
    wrap_text(c, x + 24, y + 80, w - 48, msg_body_.substr(0, nl), 2, kText, 1);
    if (nl != std::string::npos) wrap_text(c, x + 24, y + 110, w - 48, msg_body_.substr(nl + 1), 2, kDim, 2);
    c.text(x + 24, y + h - 30, "X: OK", 1, kDim);
}
