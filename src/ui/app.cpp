#include "app.h"
#include "core/system.h"
#include "library/fs_util.h"
#include "common/log.h"
#include <algorithm>
#include <chrono>
#include <thread>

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

App::App(const std::string& root, const std::vector<std::string>& extra, const std::vector<std::string>& browse)
    : lib_(make_paths(root, extra)), browse_roots_(browse) {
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
    if (!sys_->enable_jit(true)) LOGW("app", "JIT unavailable, using the interpreter");
    sys_->set_gs_threaded(true);
    // Rasterize on the remaining cores: the EE and GS threads take two; a PS4 Pro gives a game 6.
    unsigned hc = std::thread::hardware_concurrency();
    int raster = hc >= 3 ? (int)std::min(4u, hc - 2) : 4;
    sys_->set_raster_threads(raster);
    LOGI("app", "raster threads: %d", raster);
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

    std::string copy_msg;
    if (copier_.take_finished(copy_msg)) {
        lib_.rescan();
        games_ = lib_.games();
        bios_ = lib_.bios();
        sel_ = std::min(sel_, std::max(0, (int)games_.size() - 1));
        if (screen_ != Screen::Game && screen_ != Screen::Paused) show_message("File copy", copy_msg);
    }

    switch (screen_) {
        case Screen::Library: handle_library(pressed); break;
        case Screen::BiosSelect: handle_bios(pressed); break;
        case Screen::Paused: handle_paused(pressed); break;
        case Screen::Files: handle_files(pressed); break;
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
        case Screen::Game: if (!direct_present_) draw_game(c); break;
        case Screen::Paused: draw_game(c); draw_paused(c); break;
        case Screen::Files: draw_files(c); break;
        case Screen::Message:
            if (msg_return_ == Screen::Game || msg_return_ == Screen::Paused) draw_game(c);
            else if (msg_return_ == Screen::Files) draw_files(c);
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
    if (p & BTN_R1) { open_dir(""); screen_ = Screen::Files; return; }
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
    if (!platform_info_.empty()) c.text(200, 28, platform_info_, 1, platform_warn_ ? kWarn : rgb(110, 220, 120));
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
    std::string hint = "X: Play   SQUARE: BIOS   TRIANGLE: Rescan   R1: Copy from USB   " + std::to_string(games_.size()) + " game(s)";
    c.text(32, c.h - 32, hint, 2, kDim);
    if (copier_.busy()) draw_copy_progress(c, c.w - 360, 8, 340);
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
        scaler_.scale(frame_px_.data(), frame_w_, frame_h_, c.px.data(), c.w, (c.w - dw) / 2, 0, dw, dh, false);
    } else {
        c.text(40, 40, "Booting...", 3, kDim);
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.1f FPS  %s", fps_, sys_ && sys_->ee().jit_enabled() ? "JIT" : "INTERP");
    c.text(8, 8, buf, 1, rgb(120, 255, 120));
}

bool App::present_direct(u32* dst, int w, int h, int pitch, bool swap_rb) {
    if (screen_ != Screen::Game) return false;
    int dh = h, dw = std::min(w, h * 4 / 3), dx = (w - dw) / 2;
    for (int y = 0; y < h; y++) {  // black bars
        std::fill(dst + (size_t)y * pitch, dst + (size_t)y * pitch + dx, 0xFF000000u);
        std::fill(dst + (size_t)y * pitch + dx + dw, dst + (size_t)y * pitch + w, 0xFF000000u);
    }
    if (frame_w_ > 0 && frame_h_ > 0) {
        scaler_.scale(frame_px_.data(), frame_w_, frame_h_, dst, pitch, dx, 0, dw, dh, swap_rb);
    } else {
        for (int y = 0; y < h; y++) std::fill(dst + (size_t)y * pitch + dx, dst + (size_t)y * pitch + dx + dw, 0xFF000000u);
        Canvas::text_raw(dst, pitch, w, h, dx + 40, 40, "Booting...", 4, 0xFF8C91AAu);
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.1f FPS  %s", fps_, sys_ && sys_->ee().jit_enabled() ? "JIT" : "INTERP");
    Canvas::text_raw(dst, pitch, w, h, 12, 12, buf, 2, 0xFF78FF78u);  // green in RGBA and BGRA alike
    return true;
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

// ---------------- File manager (copy BIOS / ISOs from USB) ----------------
void App::open_dir(const std::string& dir) {
    cur_dir_ = dir;
    dir_entries_.clear();
    if (dir.empty()) {
        for (auto& r : browse_roots_) {
            if (!fs::is_dir(r)) continue;
            fs::DirEntry e;
            e.name = r;
            e.path = r;
            e.is_dir = true;
            e.size = fs::free_space(r);
            dir_entries_.push_back(e);
        }
    } else {
        dir_entries_ = fs::list_dir(dir);
    }
    file_sel_ = 0;
    file_scroll_ = 0;
}

const App::FileInfo& App::info_for(const fs::DirEntry& e) {
    auto it = file_info_.find(e.path);
    if (it != file_info_.end()) return it->second;
    FileInfo fi;
    if (!e.is_dir) fi.kind = classify_file(e.path, &fi.detail);
    return file_info_[e.path] = fi;
}

std::string App::dest_for(const fs::DirEntry& e, const FileInfo& fi) {
    if (fi.kind == FileKind::Ps2Iso) return fs::join(lib_.paths().isos, e.name);
    if (fi.kind == FileKind::Bios) return fs::join(lib_.paths().bios, e.name);
    return "";
}

void App::copy_entries(const std::vector<fs::DirEntry>& entries) {
    std::vector<FileCopier::Job> jobs;
    int skipped = 0;
    for (auto& e : entries) {
        if (e.is_dir) continue;
        const FileInfo& fi = info_for(e);
        std::string dst = dest_for(e, fi);
        if (dst.empty()) continue;
        if (fs::exists(dst)) { skipped++; continue; }
        jobs.push_back({e.path, dst});
    }
    if (jobs.empty()) {
        show_message("Nothing to copy", skipped ? "Those files are already in the app's folders."
                                                : "No PS2 game ISOs or PS2 BIOS files here.");
        return;
    }
    std::string err;
    if (!copier_.start(jobs, err)) show_message("Can't copy", err);
}

void App::handle_files(u32 p) {
    if (copier_.busy()) {  // while copying, only allow cancel
        if (p & BTN_CIRCLE) copier_.cancel();
        return;
    }
    int n = (int)dir_entries_.size();
    if (p & BTN_CIRCLE) {
        if (cur_dir_.empty()) { screen_ = Screen::Library; return; }
        bool at_root = false;
        for (auto& r : browse_roots_) if (cur_dir_ == r) at_root = true;
        std::string prev = cur_dir_;
        open_dir(at_root ? "" : fs::parent(cur_dir_));
        for (int i = 0; i < (int)dir_entries_.size(); i++) if (dir_entries_[i].path == prev) file_sel_ = i;
        return;
    }
    if (p & BTN_L1) { screen_ = Screen::Library; return; }
    if (n == 0) return;
    if (p & BTN_DOWN) file_sel_ = std::min(n - 1, file_sel_ + 1);
    if (p & BTN_UP) file_sel_ = std::max(0, file_sel_ - 1);
    if (p & BTN_RIGHT) file_sel_ = std::min(n - 1, file_sel_ + 10);
    if (p & BTN_LEFT) file_sel_ = std::max(0, file_sel_ - 10);
    if (p & BTN_TRIANGLE && !cur_dir_.empty()) { copy_entries(dir_entries_); return; }
    if (p & BTN_CROSS) {
        const fs::DirEntry e = dir_entries_[file_sel_];
        if (e.is_dir) { open_dir(e.path); return; }
        const FileInfo& fi = info_for(e);
        if (fi.kind == FileKind::Other) {
            show_message("Not a PS2 file", e.name + " is not a PS2 game ISO or a PS2 BIOS dump.");
            return;
        }
        std::string dst = dest_for(e, fi);
        if (fs::exists(dst)) {
            show_message("Already copied", e.name + " is already in the " +
                                               (fi.kind == FileKind::Bios ? "BIOS" : "games") + " folder.");
            return;
        }
        copy_entries({e});
    }
}

void App::draw_copy_progress(Canvas& c, int x, int y, int w) {
    unsigned long long done = copier_.bytes_done, total = copier_.bytes_total;
    int pct = total ? (int)(done * 100 / total) : 0;
    c.fill_rect(x, y, w, 48, rgb(40, 46, 72));
    c.text(x + 10, y + 8, "Copying " + std::to_string(copier_.file_index.load()) + "/" +
                              std::to_string(copier_.file_count.load()) + "  " + std::to_string(pct) + "%", 1, kText);
    c.fill_rect(x + 10, y + 26, w - 20, 12, rgb(20, 22, 36));
    c.fill_rect(x + 10, y + 26, (w - 20) * pct / 100, 12, kAccent);
}

void App::draw_files(Canvas& c) {
    c.clear(kBg);
    c.fill_rect(0, 0, c.w, 64, kPanel);
    c.text(32, 20, "COPY FROM USB", 3, kAccent);
    std::string where = cur_dir_.empty() ? "Choose a drive" : cur_dir_;
    if ((int)where.size() > 48) where = ".." + where.substr(where.size() - 46);
    c.text(c.w - 32 - Canvas::text_width(where, 2), 24, where, 2, kDim);

    const int x0 = 40, y0 = 84, row_h = 34, rows = (c.h - y0 - 120) / row_h;
    if (dir_entries_.empty()) {
        if (cur_dir_.empty()) {
            c.text(x0, y0 + 20, "No USB drive found.", 3, kText);
            c.text(x0, y0 + 80, "Plug in a USB drive (exFAT or FAT32) with your PS2 ISOs", 2, kDim);
            c.text(x0, y0 + 110, "and BIOS file, then press O and R1 again.", 2, kDim);
        } else {
            c.text(x0, y0 + 20, "This folder is empty.", 2, kDim);
        }
    }
    if (file_sel_ < file_scroll_) file_scroll_ = file_sel_;
    if (file_sel_ >= file_scroll_ + rows) file_scroll_ = file_sel_ - rows + 1;
    for (int i = file_scroll_; i < (int)dir_entries_.size() && i < file_scroll_ + rows; i++) {
        const fs::DirEntry& e = dir_entries_[i];
        int y = y0 + (i - file_scroll_) * row_h;
        if (i == file_sel_) c.fill_rect(x0 - 10, y - 6, c.w - 2 * x0 + 20, row_h - 2, rgb(50, 60, 100));
        std::string name = e.name;
        if ((int)name.size() > 52) name = name.substr(0, 50) + "..";
        if (e.is_dir) {
            c.text(x0, y, "[DIR]", 2, kAccent);
            c.text(x0 + 100, y, name, 2, kText);
            if (cur_dir_.empty() && e.size) c.text(c.w - 360, y, fs::human_size(e.size) + " free", 2, kDim);
            continue;
        }
        const FileInfo& fi = info_for(e);
        c.text(x0 + 100, y, name, 2, fi.kind == FileKind::Other ? kDim : kText);
        c.text(c.w - 560, y, fs::human_size(e.size), 2, kDim);
        if (fi.kind == FileKind::Ps2Iso) {
            bool have = fs::exists(dest_for(e, fi));
            c.text(c.w - 380, y, have ? "IN LIBRARY" : "PS2 GAME " + fi.detail, 2, have ? kDim : rgb(110, 220, 120));
        } else if (fi.kind == FileKind::Bios) {
            bool have = fs::exists(dest_for(e, fi));
            c.text(c.w - 380, y, have ? "IN LIBRARY" : "BIOS", 2, have ? kDim : kWarn);
        }
    }

    c.fill_rect(0, c.h - 48, c.w, 48, kPanel);
    std::string hint = cur_dir_.empty() ? "X: Open drive    O: Back to library"
                                        : "X: Open/copy   TRIANGLE: Copy all PS2 files here   O: Up   L1: Library";
    c.text(32, c.h - 32, hint, 2, kDim);
    c.text(32, c.h - 100, "Games go to " + lib_.paths().isos + "   BIOS goes to " + lib_.paths().bios, 1, rgb(100, 105, 130));

    if (copier_.busy()) {
        c.blend_rect(0, 0, c.w, c.h, rgb(0, 0, 0), 150);
        int w = 760, h = 190, x = (c.w - w) / 2, y = (c.h - h) / 2;
        c.fill_rect(x, y, w, h, kPanel);
        c.rect_outline(x, y, w, h, 2, kAccent);
        c.text(x + 24, y + 20, "Copying...", 3, kText);
        std::string nm = copier_.current_name();
        if ((int)nm.size() > 44) nm = nm.substr(0, 42) + "..";
        c.text(x + 24, y + 64, nm, 2, kDim);
        unsigned long long done = copier_.bytes_done, total = copier_.bytes_total;
        int pct = total ? (int)(done * 100 / total) : 0;
        c.fill_rect(x + 24, y + 100, w - 48, 24, rgb(20, 22, 36));
        c.fill_rect(x + 24, y + 100, (w - 48) * pct / 100, 24, kAccent);
        c.text(x + 24, y + 140, fs::human_size(done) + " / " + fs::human_size(total) + "  (" + std::to_string(pct) +
                                    "%)   file " + std::to_string(copier_.file_index.load()) + "/" +
                                    std::to_string(copier_.file_count.load()), 2, kText);
        c.text(x + 24, y + h - 22, "O: Cancel", 1, kDim);
    }
}
