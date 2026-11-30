#include "app.h"
#include "core/system.h"
#include "library/fs_util.h"
#include "common/log.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

// ---------------- Theme ----------------
static const u32 kBgTop = rgb(9, 12, 24), kBgBottom = rgb(20, 27, 52);
static const u32 kPanel = rgba(28, 34, 58, 235), kPanelSolid = rgb(28, 34, 58), kPanelHi = rgb(42, 51, 86);
static const u32 kAccent = rgb(77, 141, 255), kAccent2 = rgb(126, 92, 255);
static const u32 kText = rgb(240, 243, 252), kDim = rgb(150, 158, 186), kFaint = rgb(98, 106, 134);
static const u32 kGood = rgb(72, 214, 140), kWarn = rgb(255, 190, 80), kBad = rgb(255, 104, 104);

static u64 now_ms() {
    return (u64)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

static AppPaths make_paths(const std::string& root, const std::vector<std::string>& extra) {
    AppPaths p = AppPaths::from_root(root);
    p.extra_isos = extra;
    return p;
}

App::App(const std::string& root, const std::vector<std::string>& extra, const std::vector<std::string>& browse,
         const std::vector<std::string>& drives)
    : lib_(make_paths(root, extra)), browse_roots_(browse) {
    load_settings();
    lib_.load_title_db();
    rescan();
    for (size_t i = 0; i < bios_.size(); i++)
        if (bios_[i].file_name == bios_file_) bios_sel_ = (int)i;
    if (!drives.empty()) drives_ = std::make_unique<DriveMonitor>(drives);
}

App::~App() { stop_game(); }

void App::rescan() {
    lib_.rescan();
    games_ = lib_.games();
    bios_ = lib_.bios();
    sel_ = std::min(sel_, std::max(0, (int)games_.size() - 1));
}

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

const Image* App::cover_image(const std::string& path) {
    auto it = cover_cache_.find(path);
    if (it != cover_cache_.end()) return it->second.empty() ? nullptr : &it->second;
    Image img;
    load_image(path, img, 300, 426);
    auto& slot = cover_cache_[path] = std::move(img);
    return slot.empty() ? nullptr : &slot;
}

const Image* App::cover_sized(const Image* src, const std::string& path, int w, int h) {
    if (!src) return nullptr;
    std::string key = path + "@" + std::to_string(w) + "x" + std::to_string(h);
    auto it = sized_cache_.find(key);
    if (it != sized_cache_.end()) return &it->second;
    if (sized_cache_.size() > 400) sized_cache_.clear();
    Image img;
    if (src->w >= w && src->h >= h) img = shrink_image(*src, w, h);
    else {  // upscale bilinear via a canvas
        Canvas tmp(w, h);
        tmp.blit_scaled(*src, 0, 0, w, h, true);
        img.w = w; img.h = h; img.px = tmp.px;
    }
    return &(sized_cache_[key] = std::move(img));
}

const Image* App::cover_for(GameEntry* g) {
    if (!g || g->cover_state != CoverState::Ready) return nullptr;
    return cover_image(g->cover_path);
}

void App::show_message(const std::string& title, const std::string& body, bool error) {
    msg_title_ = title;
    msg_body_ = body;
    msg_error_ = error;
    msg_return_ = screen_ == Screen::Message ? Screen::Library : screen_;
    screen_ = Screen::Message;
}

void App::toast(const std::string& msg) {
    toast_msg_ = msg;
    toast_until_ = now_ms() + 4500;
}

void App::launch(GameEntry* g) {
    if (bios_.empty()) {
        show_message("No BIOS found", "Copy a PS2 BIOS dump into " + lib_.paths().bios +
                                          ", or press R1 to copy it from a USB drive.", true);
        return;
    }
    const BiosInfo& b = bios_[std::clamp(bios_sel_, 0, (int)bios_.size() - 1)];
    std::vector<u8> rom;
    if (!load_bios(b.path, rom)) {
        show_message("BIOS error", "Could not read " + b.file_name + ".", true);
        return;
    }
    sys_ = std::make_unique<System>();
    if (!sys_->enable_jit(true)) LOGW("app", "JIT unavailable, using the interpreter");
    sys_->set_gs_threaded(true);
    // Rasterize on the remaining cores: the EE and GS threads take two; a PS4 Pro gives a game 6.
    unsigned hc = std::thread::hardware_concurrency();
    int raster = hc >= 3 ? (int)std::min(4u, hc - 2) : 4;
    sys_->set_raster_threads(raster);
    sys_->load_bios(rom);
    if (!sys_->insert_disc(g->path)) {
        sys_.reset();
        show_message("Disc error", "Could not open " + g->file_name + ".", true);
        return;
    }
    sys_->reset(true);
    running_ = g;
    screen_ = Screen::Game;
    frame_w_ = frame_h_ = 0;
    fps_t0_ = now_ms();
    fps_frames_ = 0;
    LOGI("app", "launching %s (%s) with BIOS %s, %d raster threads", g->title.c_str(), g->serial.c_str(),
         b.file_name.c_str(), raster);
}

void App::stop_game() {
    sys_.reset();
    running_ = nullptr;
}

// ---------------- Frame ----------------
void App::frame(const InputState& in, Canvas& c) {
    scale_ = c.h / 1080.0f;
    frame_counter_++;
    u32 pressed = in.buttons & ~prev_buttons_;
    u32 dirs = in.buttons & (BTN_UP | BTN_DOWN | BTN_LEFT | BTN_RIGHT);
    if (dirs && dirs == (prev_buttons_ & dirs)) {
        if (++repeat_frames_ > 18 && repeat_frames_ % 5 == 0) pressed |= dirs;
    } else {
        repeat_frames_ = 0;
    }
    prev_buttons_ = in.buttons;

    // Background work results
    std::string msg;
    if (copier_.take_finished(msg)) {
        rescan();
        if (screen_ != Screen::Game && screen_ != Screen::Paused) show_message("Copy from USB", msg);
    }
    bool rip_ok = false;
    if (ripper_.take_finished(msg, rip_ok)) {
        if (drives_) drives_->pause(false);
        rescan();
        if (screen_ != Screen::Game && screen_ != Screen::Paused) show_message(rip_ok ? "Disc copied" : "Disc copy", msg, !rip_ok);
    }
    if (drives_ && drives_->version != drive_seen_) {
        drive_seen_ = drives_->version;
        DriveInfo d = drives_->current();
        if (d.ps2 && !in_game()) {
            std::string t = lib_.title_for(d.serial);
            toast("PS2 disc detected: " + (t.empty() ? d.serial : t) + "  -  press L1 to copy it");
        }
    }

    switch (screen_) {
        case Screen::Library: handle_library(pressed); break;
        case Screen::BiosSelect: handle_bios(pressed); break;
        case Screen::Files: handle_files(pressed); break;
        case Screen::Disc: handle_disc(pressed); break;
        case Screen::Paused: handle_paused(pressed); break;
        case Screen::Message:
            if (pressed & (BTN_CROSS | BTN_CIRCLE)) screen_ = msg_return_;
            break;
        case Screen::Game: {
            if (pressed & BTN_MENU) { screen_ = Screen::Paused; pause_sel_ = 0; break; }
            // PS2 pad bit order (active-low): SELECT L3 R3 START UP RIGHT DOWN LEFT L2 R2 L1 R1 TRI CIR CRO SQU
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
        case Screen::BiosSelect: draw_library(c); draw_bios(c); break;
        case Screen::Files: draw_files(c); break;
        case Screen::Disc: draw_disc(c); break;
        case Screen::Game: if (!direct_present_) draw_game(c); break;
        case Screen::Paused: draw_game(c); draw_paused(c); break;
        case Screen::Message:
            if (msg_return_ == Screen::Game || msg_return_ == Screen::Paused) draw_game(c);
            else if (msg_return_ == Screen::Files) draw_files(c);
            else if (msg_return_ == Screen::Disc) draw_disc(c);
            else draw_library(c);
            draw_message(c);
            break;
    }
    if (screen_ != Screen::Game && screen_ != Screen::Disc) draw_toast(c);
}

// ---------------- Input ----------------
void App::handle_library(u32 p) {
    int n = (int)games_.size();
    if (p & BTN_TRIANGLE) { rescan(); cover_cache_.clear(); toast("Library updated: " + std::to_string(games_.size()) + " game(s)"); return; }
    if (p & BTN_SQUARE) { screen_ = Screen::BiosSelect; return; }
    if (p & BTN_R1) { open_dir(""); screen_ = Screen::Files; return; }
    if (p & BTN_L1) { screen_ = Screen::Disc; return; }
    if (n == 0) return;
    if (p & BTN_RIGHT) sel_ = std::min(n - 1, sel_ + 1);
    if (p & BTN_LEFT) sel_ = std::max(0, sel_ - 1);
    if (p & BTN_DOWN) sel_ = std::min(n - 1, sel_ + 5);
    if (p & BTN_UP) sel_ = std::max(0, sel_ - 5);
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
        toast("BIOS selected: " + bios_[bios_sel_].description);
    }
}

void App::handle_disc(u32 p) {
    if (ripper_.busy()) {
        if (p & BTN_CIRCLE) ripper_.cancel();
        return;
    }
    if (p & (BTN_CIRCLE | BTN_L1)) { screen_ = Screen::Library; return; }
    if (!(p & BTN_CROSS) || !drives_) return;
    DriveInfo d = drives_->current();
    if (!d.ps2) return;
    std::string title = lib_.title_for(d.serial);
    std::string dest = fs::join(lib_.paths().isos, iso_name_for(title.empty() ? d.volume_id : title, d.serial));
    for (GameEntry* g : games_)
        if (g->serial == d.serial) { show_message("Already in your library", (title.empty() ? d.serial : title) + " is already installed."); return; }
    std::string err;
    drives_->pause(true);  // don't probe the drive while reading it
    if (!ripper_.start(d, dest, err)) { drives_->pause(false); show_message("Can't copy the disc", err, true); return; }
    speed_t0_ = now_ms();
    speed_b0_ = 0;
    speed_ = 0;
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

// ---------------- Shared drawing ----------------
void App::draw_background(Canvas& c) {
    GameEntry* g = (screen_ == Screen::Library || screen_ == Screen::BiosSelect) && !games_.empty() ? games_[sel_] : nullptr;
    const Image* cover = cover_for(g);
    std::string key = std::to_string(c.w) + "x" + std::to_string(c.h) + ":" + (cover ? g->cover_path : std::string("-"));
    if (key != bg_key_ || bg_px_.size() != c.px.size()) {
        // Rebuilt only when the selection changes: gradient + heavily blurred cover art, rendered
        // at quarter resolution and upscaled (the blur hides the lower resolution).
        Canvas q(std::max(1, c.w / 4), std::max(1, c.h / 4));
        q.gradient_v(0, 0, q.w, q.h, kBgTop, kBgBottom);
        if (cover) {
            Image tiny = shrink_image(*cover, 12, 17);
            q.image(tiny, 0, -q.h * 0.4f, (float)q.w, q.w * 17.0f / 12.0f, 0, 90);
            q.fill_rrect(0, 0, (float)q.w, (float)q.h, 0, rgba(9, 12, 24, 120));
        }
        for (int y = 0; y < q.h; y++) {  // darken towards the bottom for legibility
            float t = (float)y / q.h;
            int a = (int)(std::max(0.0f, t - 0.35f) * 300);
            if (a > 0) q.blend_rect(0, y, q.w, 1, kBgTop, std::min(a, 200));
        }
        FrameScaler up;
        up.scale(q.px.data(), q.w, q.h, c.px.data(), c.w, 0, 0, c.w, c.h, false);
        bg_px_ = c.px;
        bg_key_ = key;
    } else {
        c.px = bg_px_;
    }
}

static float pill(Canvas& c, float right_x, float y, float h, const std::string& label, u32 dot, float s) {
    float size = 21 * s;
    float tw = Canvas::text_width(label, size, Font::SemiBold);
    float w = tw + 50 * s;
    float x = right_x - w;
    c.fill_rrect(x, y, w, h, h / 2, rgba(255, 255, 255, 22));
    c.stroke_rrect(x, y, w, h, h / 2, 1.5f * s, rgba(255, 255, 255, 30));
    c.circle(x + 20 * s, y + h / 2, 5 * s, dot);
    c.text(x + 34 * s, y + (h - Canvas::line_height(size)) / 2, label, size, kText, Font::SemiBold);
    return x - 14 * s;
}

void App::draw_top_bar(Canvas& c, const std::string& title) {
    float s = scale_;
    // Logo
    c.fill_rrect(S(80), S(46), S(52), S(52), S(14), kAccent);
    c.fill_rrect(S(80), S(46), S(52), S(26), S(14), rgba(255, 255, 255, 40));
    c.text(S(87), S(58), "PS2", S(20), rgb(255, 255, 255), Font::Bold);
    float x = S(150);
    x += c.text(x, S(52), "PS2EMU", S(34), kText, Font::Bold);
    if (!title.empty()) {
        c.text(x + S(18), S(56), "/", S(30), kFaint, Font::Regular);
        c.text(x + S(42), S(56), title, S(30), kDim, Font::SemiBold);
    }
    // Status pills (right to left)
    float px = c.w - S(80), py = S(52), ph = S(40);
    if (copier_.busy() || ripper_.busy()) {
        unsigned long long d = copier_.busy() ? copier_.bytes_done.load() : ripper_.bytes_done.load();
        unsigned long long t = copier_.busy() ? copier_.bytes_total.load() : ripper_.bytes_total.load();
        int pct = t ? (int)(d * 100 / t) : 0;
        px = pill(c, px, py, ph, (copier_.busy() ? "Copying " : "Ripping disc ") + std::to_string(pct) + "%", kAccent, s);
    }
    if (drives_) {
        DriveInfo d = drives_->current();
        if (d.ps2) {
            std::string t = lib_.title_for(d.serial);
            px = pill(c, px, py, ph, "Disc: " + Canvas::ellipsize(t.empty() ? d.serial : t, S(21), Font::SemiBold, S(260)), kAccent2, s);
        }
    }
    if (!platform_info_.empty())
        px = pill(c, px, py, ph, platform_warn_ ? "Standard speed" : "PS4 Pro mode", platform_warn_ ? kWarn : kGood, s);
    if (bios_.empty()) px = pill(c, px, py, ph, "No BIOS", kWarn, s);
    else px = pill(c, px, py, ph, "BIOS " + bios_[std::clamp(bios_sel_, 0, (int)bios_.size() - 1)].region + " " +
                                      bios_[std::clamp(bios_sel_, 0, (int)bios_.size() - 1)].version, kGood, s);
}

void App::draw_hints(Canvas& c, const std::vector<std::pair<PadGlyph, std::string>>& hints) {
    float s = scale_;
    float y = c.h - S(72), x = S(80);
    for (auto& h : hints) {
        bool pillg = h.first >= PadGlyph::L1;
        float gw = pillg ? std::max(S(40) * 1.3f, Canvas::text_width(h.first == PadGlyph::Options ? "OPTIONS" : "L1", S(40) * 0.42f, Font::Bold) + S(24)) : S(40);
        c.pad_glyph(x + gw / 2, y + S(20), S(40), h.first);
        x += gw + S(12);
        x += c.text(x, y + S(6), h.second, S(23), kDim, Font::SemiBold) + S(40);
    }
    (void)s;
}

void App::draw_toast(Canvas& c) {
    if (toast_msg_.empty() || now_ms() > toast_until_) return;
    float s = scale_;
    float size = S(24);
    float tw = Canvas::text_width(toast_msg_, size, Font::SemiBold);
    float w = tw + S(80), h = S(64);
    float x = (c.w - w) / 2, y = c.h - S(170);
    c.shadow(x, y, w, h, h / 2, S(18), 120);
    c.fill_rrect(x, y, w, h, h / 2, kPanelSolid);
    c.stroke_rrect(x, y, w, h, h / 2, S(1.5f), rgba(255, 255, 255, 40));
    c.circle(x + S(34), y + h / 2, S(7), kAccent);
    c.text(x + S(54), y + (h - Canvas::line_height(size)) / 2, toast_msg_, size, kText, Font::SemiBold);
    (void)s;
}

static std::string region_label(const std::string& r) { return r.empty() ? "" : r; }

// ---------------- Library ----------------
void App::draw_library(Canvas& c) {
    int v = lib_.covers_version.load();
    if (v != covers_seen_) {  // a download finished: retry covers that were missing
        covers_seen_ = v;
        for (auto it = cover_cache_.begin(); it != cover_cache_.end();) it = it->second.empty() ? cover_cache_.erase(it) : std::next(it);
        bg_key_.clear();
    }
    draw_background(c);
    draw_top_bar(c, "");

    if (games_.empty()) {
        float w = S(1100), h = S(470), x = (c.w - w) / 2, y = S(230);
        c.shadow(x, y, w, h, S(28), S(30), 120);
        c.fill_rrect(x, y, w, h, S(28), kPanel);
        // disc icon
        c.circle(x + S(130), y + S(150), S(70), rgba(77, 141, 255, 60));
        c.ring(x + S(130), y + S(150), S(70), S(4), kAccent);
        c.circle(x + S(130), y + S(150), S(14), kAccent);
        c.text(x + S(250), y + S(70), "Your library is empty", S(46), kText, Font::Bold);
        float ty = y + S(150);
        auto step = [&](const std::string& n, PadGlyph g, const std::string& t) {
            c.circle(x + S(270), ty + S(18), S(18), kPanelHi);
            c.text(x + S(262), ty + S(4), n, S(22), kText, Font::Bold);
            c.pad_glyph(x + S(330), ty + S(18), S(36), g);
            c.text(x + S(368), ty + S(2), t, S(26), kDim, Font::Regular);
            ty += S(64);
        };
        step("1", PadGlyph::R1, "Copy PS2 ISOs and your BIOS from a USB drive");
        step("2", PadGlyph::L1, "Or rip a PS2 disc from a disc drive");
        step("3", PadGlyph::Triangle, "Rescan after copying files with FTP");
        c.text_wrap(x + S(250), y + h - S(80), w - S(300), "Games folder: " + lib_.paths().isos, S(21), kFaint, Font::Regular, 1);
    } else {
        anim_sel_ += (sel_ - anim_sel_) * 0.3f;
        if (std::fabs(anim_sel_ - sel_) < 0.002f) anim_sel_ = (float)sel_;
        const float tw = S(200), th = S(284), bw = S(250), bh = S(355), gap = S(30), y0 = S(170);
        float base_x = S(80);
        c.text(base_x, S(128), "Games", S(24), kDim, Font::SemiBold);
        c.text(base_x + S(88), S(128), std::to_string(games_.size()), S(24), kFaint, Font::SemiBold);
        int first = std::max(0, (int)anim_sel_ - 2), last = std::min((int)games_.size() - 1, (int)anim_sel_ + 9);
        for (int i = first; i <= last; i++) {
            GameEntry* g = games_[i];
            bool selected = i == sel_;
            float x = base_x + (i - anim_sel_) * (tw + gap) + (i > sel_ ? bw - tw : 0);
            float w = selected ? bw : tw, h = selected ? bh : th;
            if (x > c.w || x + w < 0) continue;
            if (selected) {
                c.shadow(x, y0, w, h, S(18), S(28), 160);
                c.stroke_rrect(x - S(7), y0 - S(7), w + S(14), h + S(14), S(24), S(4), kAccent);
                c.stroke_rrect(x - S(12), y0 - S(12), w + S(24), h + S(24), S(28), S(3), rgba(77, 141, 255, 70));
            }
            const Image* img = cover_for(g);
            if (img) {
                x = std::floor(x);
                const Image* sized = cover_sized(img, g->cover_path, (int)w, (int)h);
                c.image(*sized, x, std::floor(y0), (float)(int)w, (float)(int)h, S(18), selected ? 255 : 215);
            } else {
                c.fill_rrect(x, y0, w, h, S(18), kPanelHi);
                c.ring(x + w / 2, y0 + h * 0.36f, w * 0.22f, S(3), rgba(255, 255, 255, 60));
                c.circle(x + w / 2, y0 + h * 0.36f, w * 0.05f, rgba(255, 255, 255, 60));
                c.text_wrap(x + S(16), y0 + h * 0.62f, w - S(32), g->title, S(20), kText, Font::SemiBold, 3);
                if (g->cover_state == CoverState::Downloading)
                    c.text(x + S(16), y0 + h - S(40), "Loading cover...", S(17), kFaint, Font::Regular);
            }
        }
        GameEntry* g = games_[sel_];
        float iy = y0 + bh + S(50);
        c.text(base_x, iy, Canvas::ellipsize(g->title, S(54), Font::Bold, c.w - S(160)), S(54), kText, Font::Bold);
        std::string meta = g->serial;
        if (!g->region.empty()) meta += "    " + region_label(g->region);
        meta += "    " + fs::human_size(fs::file_size(g->path));
        meta += fs::file_size(g->path) > 700ull * 1024 * 1024 ? "    DVD" : "    CD";
        c.text(base_x, iy + S(78), meta, S(24), kDim, Font::SemiBold);
        // Action buttons
        float bx = base_x, by = iy + S(136), bhgt = S(64);
        auto button = [&](PadGlyph gl, const std::string& label, bool primary) {
            float lw = Canvas::text_width(label, S(25), Font::SemiBold);
            float w = lw + S(100);
            if (primary) {
                c.fill_rrect(bx, by, w, bhgt, bhgt / 2, kAccent);
            } else {
                c.fill_rrect(bx, by, w, bhgt, bhgt / 2, rgba(255, 255, 255, 18));
                c.stroke_rrect(bx, by, w, bhgt, bhgt / 2, S(1.5f), rgba(255, 255, 255, 40));
            }
            c.pad_glyph(bx + S(40), by + bhgt / 2, S(36), gl);
            c.text(bx + S(70), by + (bhgt - Canvas::line_height(S(25))) / 2, label, S(25), kText, Font::SemiBold);
            bx += w + S(18);
        };
        button(PadGlyph::Cross, "Play", true);
        button(PadGlyph::Square, "BIOS", false);
        button(PadGlyph::R1, "Copy from USB", false);
        button(PadGlyph::L1, "Disc drive", false);
        button(PadGlyph::Triangle, "Rescan", false);
    }

    if (bios_.empty()) {  // warning card
        float w = c.w - S(160), h = S(76), x = S(80), y = c.h - S(190);
        c.fill_rrect(x, y, w, h, S(18), rgba(255, 190, 80, 34));
        c.stroke_rrect(x, y, w, h, S(18), S(1.5f), rgba(255, 190, 80, 120));
        c.circle(x + S(40), y + h / 2, S(14), kWarn);
        c.text(x + S(35), y + h / 2 - S(15), "!", S(22), rgb(40, 30, 10), Font::Bold);
        c.text(x + S(72), y + (h - Canvas::line_height(S(23))) / 2,
               Canvas::ellipsize("No BIOS found. Copy your PS2 BIOS dump into " + lib_.paths().bios + " or press R1 to copy it from USB.",
                                 S(23), Font::SemiBold, w - S(100)),
               S(23), kWarn, Font::SemiBold);
    }
    if (games_.empty())
        draw_hints(c, {{PadGlyph::R1, "Copy from USB"}, {PadGlyph::L1, "Disc drive"}, {PadGlyph::Square, "BIOS"}, {PadGlyph::Triangle, "Rescan"}});
}

// ---------------- Modal helpers ----------------
static void modal_card(Canvas& c, float x, float y, float w, float h, float s) {
    c.fill_rrect(0, 0, (float)c.w, (float)c.h, 0, rgba(4, 6, 14, 170));
    c.shadow(x, y, w, h, 28 * s, 34 * s, 170);
    c.fill_rrect(x, y, w, h, 28 * s, kPanelSolid);
    c.stroke_rrect(x, y, w, h, 28 * s, 1.5f * s, rgba(255, 255, 255, 28));
}

void App::draw_bios(Canvas& c) {
    float w = S(1000), row = S(86);
    float h = S(220) + std::max<size_t>(1, bios_.size()) * row, x = (c.w - w) / 2, y = (c.h - h) / 2;
    modal_card(c, x, y, w, h, scale_);
    c.text(x + S(50), y + S(40), "Choose BIOS", S(40), kText, Font::Bold);
    c.text(x + S(50), y + S(96), "Used to start games. Dump it from your own PS2.", S(22), kDim, Font::Regular);
    if (bios_.empty())
        c.text_wrap(x + S(50), y + S(150), w - S(100), "No BIOS files found in " + lib_.paths().bios, S(24), kWarn, Font::SemiBold, 2);
    for (size_t i = 0; i < bios_.size(); i++) {
        float ry = y + S(150) + i * row;
        bool sel = (int)i == bios_sel_;
        if (sel) c.fill_rrect(x + S(30), ry, w - S(60), row - S(12), S(16), rgba(77, 141, 255, 60));
        c.fill_rrect(x + S(50), ry + S(17), S(40), S(40), S(10), sel ? kAccent : kPanelHi);
        c.text(x + S(59), ry + S(24), "IC", S(18), kText, Font::Bold);
        c.text(x + S(110), ry + S(12), Canvas::ellipsize(bios_[i].file_name, S(26), Font::SemiBold, S(460)), S(26), kText, Font::SemiBold);
        c.text(x + S(110), ry + S(44), bios_[i].region + "  -  version " + bios_[i].version + "  -  " + bios_[i].date, S(20), kDim, Font::Regular);
        if ((int)i == bios_sel_ && bios_[i].file_name == bios_file_) c.text(x + w - S(190), ry + S(26), "In use", S(22), kGood, Font::SemiBold);
    }
    float hy = y + h - S(60);
    c.pad_glyph(x + S(70), hy + S(18), S(36), PadGlyph::Cross);
    c.text(x + S(98), hy + S(5), "Select", S(22), kDim, Font::SemiBold);
    c.pad_glyph(x + S(220), hy + S(18), S(36), PadGlyph::Circle);
    c.text(x + S(248), hy + S(5), "Back", S(22), kDim, Font::SemiBold);
}

void App::draw_message(Canvas& c) {
    float w = S(980), h = S(330), x = (c.w - w) / 2, y = (c.h - h) / 2;
    modal_card(c, x, y, w, h, scale_);
    u32 col = msg_error_ ? kWarn : kAccent;
    c.circle(x + S(84), y + S(92), S(34), with_alpha(col, 50));
    c.ring(x + S(84), y + S(92), S(34), S(3), col);
    c.text(x + S(76), y + S(70), msg_error_ ? "!" : "i", S(36), col, Font::Bold);
    c.text(x + S(150), y + S(54), Canvas::ellipsize(msg_title_, S(38), Font::Bold, w - S(200)), S(38), kText, Font::Bold);
    c.text_wrap(x + S(150), y + S(118), w - S(200), msg_body_, S(25), kDim, Font::Regular, 4);
    float bw = S(170), bh = S(60), bx = x + w - bw - S(44), by = y + h - bh - S(36);
    c.fill_rrect(bx, by, bw, bh, bh / 2, kAccent);
    c.pad_glyph(bx + S(38), by + bh / 2, S(34), PadGlyph::Cross);
    c.text(bx + S(68), by + (bh - Canvas::line_height(S(24))) / 2, "OK", S(24), kText, Font::Bold);
}

void App::draw_progress_card(Canvas& c, const std::string& title, const std::string& name, unsigned long long done,
                             unsigned long long total, double bps) {
    float w = S(1000), h = S(330), x = (c.w - w) / 2, y = (c.h - h) / 2;
    modal_card(c, x, y, w, h, scale_);
    c.text(x + S(50), y + S(42), title, S(38), kText, Font::Bold);
    c.text(x + S(50), y + S(100), Canvas::ellipsize(name, S(24), Font::SemiBold, w - S(100)), S(24), kDim, Font::SemiBold);
    float frac = total ? (float)((double)done / total) : 0;
    float bx = x + S(50), by = y + S(160), bw = w - S(100), bh = S(18);
    c.fill_rrect(bx, by, bw, bh, bh / 2, rgba(255, 255, 255, 25));
    if (frac > 0) {
        c.fill_rrect(bx, by, std::max(bh, bw * frac), bh, bh / 2, kAccent);
        c.fill_rrect(bx, by, std::max(bh, bw * frac), bh / 2, bh / 4, rgba(255, 255, 255, 40));
    }
    char line[160];
    std::string eta;
    if (bps > 1 && total > done) {
        int secs = (int)((total - done) / bps);
        char b[32];
        std::snprintf(b, sizeof(b), "%d:%02d left", secs / 60, secs % 60);
        eta = b;
    }
    std::snprintf(line, sizeof(line), "%s of %s", fs::human_size(done).c_str(), fs::human_size(total).c_str());
    c.text(bx, by + S(42), line, S(24), kText, Font::SemiBold);
    std::string right = (bps > 1 ? fs::human_size((unsigned long long)bps) + "/s" : std::string("")) + (eta.empty() ? "" : "    " + eta);
    c.text(bx + bw - Canvas::text_width(right, S(24), Font::Regular), by + S(42), right, S(24), kDim, Font::Regular);
    std::string pct = std::to_string((int)(frac * 100)) + "%";
    c.text(x + w - S(50) - Canvas::text_width(pct, S(38), Font::Bold), y + S(42), pct, S(38), kAccent, Font::Bold);
    c.pad_glyph(x + S(70), y + h - S(48), S(34), PadGlyph::Circle);
    c.text(x + S(98), y + h - S(62), "Cancel", S(22), kDim, Font::SemiBold);
}

static void update_speed(u64& t0, unsigned long long& b0, double& speed, unsigned long long done) {
    u64 t = now_ms();
    if (t0 == 0) { t0 = t; b0 = done; return; }
    if (t - t0 >= 700) {
        double inst = (done - b0) * 1000.0 / (t - t0);
        speed = speed <= 0 ? inst : speed * 0.6 + inst * 0.4;
        t0 = t;
        b0 = done;
    }
}

// ---------------- Disc drive ----------------
void App::draw_disc(Canvas& c) {
    draw_background(c);
    draw_top_bar(c, "Disc drive");
    float w = S(1300), h = S(560), x = (c.w - w) / 2, y = S(200);
    c.shadow(x, y, w, h, S(28), S(30), 120);
    c.fill_rrect(x, y, w, h, S(28), kPanel);
    std::vector<std::string> present = drives_ ? drives_->present_devices() : std::vector<std::string>{};
    DriveInfo d = drives_ ? drives_->current() : DriveInfo{};
    auto disc_icon = [&](float cx, float cy, float r, u32 col) {
        c.circle(cx, cy, r, with_alpha(col, 40));
        c.ring(cx, cy, r, S(4), col);
        c.ring(cx, cy, r * 0.62f, S(2), with_alpha(col, 120));
        c.circle(cx, cy, r * 0.16f, col);
    };
    if (present.empty()) {
        disc_icon(x + S(190), y + S(200), S(100), kFaint);
        c.text(x + S(360), y + S(90), "No disc drive found", S(44), kText, Font::Bold);
        c.text_wrap(x + S(360), y + S(160), w - S(420),
                    "Connect a USB DVD drive. It needs to appear as an optical drive device (for example /dev/cd0 on PS4). "
                    "Some PS4 firmwares don't expose USB optical drives to homebrew; if yours doesn't, rip the disc on a PC and "
                    "copy the ISO with R1 (Copy from USB).",
                    S(25), kDim, Font::Regular, 6);
    } else if (!d.disc) {
        disc_icon(x + S(190), y + S(200), S(100), kAccent);
        c.text(x + S(360), y + S(90), "Insert a PS2 disc", S(44), kText, Font::Bold);
        c.text_wrap(x + S(360), y + S(160), w - S(420), "Drive ready: " + present[0] + ". The disc is detected automatically.",
                    S(25), kDim, Font::Regular, 3);
    } else if (!d.ps2) {
        disc_icon(x + S(190), y + S(200), S(100), kWarn);
        c.text(x + S(360), y + S(90), "Not a PS2 game disc", S(44), kText, Font::Bold);
        c.text_wrap(x + S(360), y + S(160), w - S(420), "The disc in " + d.device + " (" + (d.volume_id.empty() ? "no label" : d.volume_id) +
                                                         ") doesn't contain a PS2 game.", S(25), kDim, Font::Regular, 3);
    } else {
        std::string title = lib_.title_for(d.serial);
        bool ready = false;
        std::string cpath = lib_.cover_for_serial(d.serial, ready);
        const Image* img = ready ? cover_image(cpath) : nullptr;
        float cw = S(300), ch = S(426);
        if (img) { c.shadow(x + S(60), y + S(67), cw, ch, S(16), S(20), 140); c.image(*img, x + S(60), y + S(67), cw, ch, S(16)); }
        else { c.fill_rrect(x + S(60), y + S(67), cw, ch, S(16), kPanelHi); disc_icon(x + S(60) + cw / 2, y + S(67) + ch / 2, S(90), kAccent); }
        float tx = x + S(420);
        c.text(tx, y + S(70), "PS2 DISC DETECTED", S(22), kAccent, Font::Bold);
        float th = c.text_wrap(tx, y + S(110), w - S(470), title.empty() ? d.volume_id : title, S(48), kText, Font::Bold, 2);
        std::string region = lib_.region_for(d.serial);
        float my = y + S(110) + th + S(16);
        c.text(tx, my, d.serial + (region.empty() ? "" : "    " + region) + "    " + fs::human_size(d.bytes()) +
                                   (d.dvd ? "    DVD" : "    CD"), S(25), kDim, Font::SemiBold);
        bool have = false;
        for (GameEntry* g : games_) have |= g->serial == d.serial;
        float bx = tx, by = my + S(80), bh = S(70);
        if (have) {
            c.fill_rrect(bx, by, S(420), bh, bh / 2, rgba(72, 214, 140, 40));
            c.text(bx + S(40), by + (bh - Canvas::line_height(S(26))) / 2, "Already in your library", S(26), kGood, Font::SemiBold);
        } else {
            float bw = S(420);
            c.fill_rrect(bx, by, bw, bh, bh / 2, kAccent);
            c.pad_glyph(bx + S(44), by + bh / 2, S(38), PadGlyph::Cross);
            c.text(bx + S(78), by + (bh - Canvas::line_height(S(27))) / 2, "Copy to library", S(27), kText, Font::Bold);
            c.text_wrap(tx, by + S(100), w - S(470), "Saves the disc as " + iso_name_for(title.empty() ? d.volume_id : title, d.serial) +
                                                        " in your games folder.", S(22), kFaint, Font::Regular, 2);
        }
    }
    if (ripper_.busy()) {
        update_speed(speed_t0_, speed_b0_, speed_, ripper_.bytes_done.load());
        std::string t = lib_.title_for(d.serial);
        draw_progress_card(c, "Copying disc", t.empty() ? d.serial : t, ripper_.bytes_done, ripper_.bytes_total, speed_);
    }
    draw_hints(c, {{PadGlyph::Cross, "Copy to library"}, {PadGlyph::Circle, "Back"}});
}

// ---------------- File manager ----------------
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
                                                : "There are no PS2 game ISOs or PS2 BIOS files here.");
        return;
    }
    std::string err;
    if (!copier_.start(jobs, err)) { show_message("Can't copy", err, true); return; }
    speed_t0_ = now_ms();
    speed_b0_ = 0;
    speed_ = 0;
}

void App::handle_files(u32 p) {
    if (copier_.busy()) {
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
    if ((p & BTN_TRIANGLE) && !cur_dir_.empty()) { copy_entries(dir_entries_); return; }
    if (p & BTN_CROSS) {
        const fs::DirEntry e = dir_entries_[file_sel_];
        if (e.is_dir) { open_dir(e.path); return; }
        const FileInfo& fi = info_for(e);
        if (fi.kind == FileKind::Other) {
            show_message("Not a PS2 file", e.name + " is not a PS2 game ISO or a PS2 BIOS dump.", true);
            return;
        }
        std::string dst = dest_for(e, fi);
        if (fs::exists(dst)) {
            show_message("Already copied", e.name + " is already in the " + (fi.kind == FileKind::Bios ? "BIOS" : "games") + " folder.");
            return;
        }
        copy_entries({e});
    }
}

void App::draw_files(Canvas& c) {
    draw_background(c);
    draw_top_bar(c, "Copy from USB");
    float x = S(80), y = S(140), w = c.w - S(160), h = c.h - S(140) - S(130);
    std::string where = cur_dir_.empty() ? "Choose a drive" : cur_dir_;
    c.text(x, y, Canvas::ellipsize(where, S(24), Font::SemiBold, w), S(24), kDim, Font::SemiBold);
    float ly = y + S(50), lh = h - S(50);
    c.fill_rrect(x, ly, w, lh, S(24), kPanel);
    const float row = S(76);
    int rows = std::max(1, (int)((lh - S(24)) / row));
    if (dir_entries_.empty()) {
        if (cur_dir_.empty()) {
            c.text(x + S(60), ly + S(60), "No USB drive found", S(40), kText, Font::Bold);
            c.text_wrap(x + S(60), ly + S(126), w - S(120),
                        "Plug in a USB drive (exFAT recommended: FAT32 can't hold ISOs over 4 GB) with your PS2 game ISOs and "
                        "BIOS dump, then press O and R1 again.", S(25), kDim, Font::Regular, 4);
        } else {
            c.text(x + S(60), ly + S(60), "This folder is empty", S(30), kDim, Font::SemiBold);
        }
    }
    if (file_sel_ < file_scroll_) file_scroll_ = file_sel_;
    if (file_sel_ >= file_scroll_ + rows) file_scroll_ = file_sel_ - rows + 1;
    for (int i = file_scroll_; i < (int)dir_entries_.size() && i < file_scroll_ + rows; i++) {
        const fs::DirEntry& e = dir_entries_[i];
        float ry = ly + S(12) + (i - file_scroll_) * row;
        bool sel = i == file_sel_;
        if (sel) c.fill_rrect(x + S(12), ry, w - S(24), row - S(8), S(16), rgba(77, 141, 255, 60));
        float ix = x + S(40), iy = ry + S(14);
        const FileInfo* fi = e.is_dir ? nullptr : &info_for(e);
        if (e.is_dir) {  // folder icon
            c.fill_rrect(ix, iy + S(6), S(44), S(34), S(6), rgb(255, 196, 92));
            c.fill_rrect(ix, iy, S(20), S(12), S(4), rgb(255, 196, 92));
        } else if (fi->kind == FileKind::Ps2Iso) {
            c.circle(ix + S(22), iy + S(22), S(21), with_alpha(kAccent, 60));
            c.ring(ix + S(22), iy + S(22), S(21), S(3), kAccent);
            c.circle(ix + S(22), iy + S(22), S(5), kAccent);
        } else if (fi->kind == FileKind::Bios) {
            c.fill_rrect(ix + S(4), iy + S(4), S(36), S(36), S(8), kGood);
            c.text(ix + S(12), iy + S(12), "IC", S(16), rgb(10, 40, 24), Font::Bold);
        } else {
            c.fill_rrect(ix + S(6), iy + S(2), S(32), S(40), S(6), rgba(255, 255, 255, 40));
        }
        float nx = x + S(110);
        c.text(nx, ry + S(18), Canvas::ellipsize(e.name, S(26), Font::SemiBold, w - S(760)), S(26),
               (e.is_dir || fi->kind != FileKind::Other) ? kText : kFaint, Font::SemiBold);
        if (e.is_dir) {
            if (cur_dir_.empty() && e.size) c.text(x + w - S(360), ry + S(20), fs::human_size(e.size) + " free", S(22), kDim, Font::Regular);
            continue;
        }
        c.text(x + w - S(560), ry + S(20), fs::human_size(e.size), S(22), kDim, Font::Regular);
        if (fi->kind != FileKind::Other) {
            bool have = fs::exists(dest_for(e, *fi));
            std::string tag = have ? "IN LIBRARY" : (fi->kind == FileKind::Bios ? "BIOS" : "PS2 GAME  " + fi->detail);
            u32 col = have ? kFaint : (fi->kind == FileKind::Bios ? kWarn : kGood);
            float tw = Canvas::text_width(tag, S(18), Font::Bold);
            float tx = x + w - S(380);
            c.fill_rrect(tx, ry + S(18), tw + S(28), S(34), S(17), with_alpha(col, 40));
            c.text(tx + S(14), ry + S(22), tag, S(18), col, Font::Bold);
        }
    }
    // scrollbar
    if ((int)dir_entries_.size() > rows) {
        float track = lh - S(40), frac = (float)rows / dir_entries_.size();
        float pos = (float)file_scroll_ / (dir_entries_.size() - rows) * (track - track * frac);
        c.fill_rrect(x + w - S(14), ly + S(20) + pos, S(6), std::max(S(30), track * frac), S(3), rgba(255, 255, 255, 70));
    }
    if (copier_.busy()) {
        update_speed(speed_t0_, speed_b0_, speed_, copier_.bytes_done.load());
        draw_progress_card(c, "Copying " + std::to_string(copier_.file_index.load()) + " of " + std::to_string(copier_.file_count.load()),
                           copier_.current_name(), copier_.bytes_done, copier_.bytes_total, speed_);
    }
    draw_hints(c, cur_dir_.empty() ? std::vector<std::pair<PadGlyph, std::string>>{{PadGlyph::Cross, "Open"}, {PadGlyph::Circle, "Back"}}
                                   : std::vector<std::pair<PadGlyph, std::string>>{{PadGlyph::Cross, "Open / copy"}, {PadGlyph::Triangle, "Copy all PS2 files"}, {PadGlyph::Circle, "Up"}, {PadGlyph::L1, "Library"}});
}

// ---------------- In game ----------------
void App::draw_game(Canvas& c) {
    c.clear(rgb(0, 0, 0));
    if (frame_w_ > 0 && frame_h_ > 0) {
        int dh = c.h, dw = dh * 4 / 3;
        scaler_.scale(frame_px_.data(), frame_w_, frame_h_, c.px.data(), c.w, (c.w - dw) / 2, 0, dw, dh, false);
    } else {
        c.text(S(80), S(80), "Starting " + (running_ ? running_->title : std::string("game")) + "...", S(34), kDim, Font::SemiBold);
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.0f FPS  %s", fps_, sys_ && sys_->ee().jit_enabled() ? "JIT" : "INTERP");
    float tw = Canvas::text_width(buf, S(20), Font::SemiBold);
    c.fill_rrect(S(20), S(20), tw + S(32), S(38), S(19), rgba(0, 0, 0, 150));
    c.text(S(36), S(25), buf, S(20), kGood, Font::SemiBold);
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
        Canvas::text_raw(dst, pitch, w, h, dx + 40, 40, "Starting...", 4, 0xFFAAAAAAu);
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.1f FPS  %s", fps_, sys_ && sys_->ee().jit_enabled() ? "JIT" : "INTERP");
    Canvas::text_raw(dst, pitch, w, h, 12, 12, buf, 2, 0xFF78FF78u);  // green in RGBA and BGRA alike
    return true;
}

void App::draw_paused(Canvas& c) {
    float w = S(760), h = S(470), x = (c.w - w) / 2, y = (c.h - h) / 2;
    modal_card(c, x, y, w, h, scale_);
    const Image* img = cover_for(running_);
    if (img) c.image(*img, x + S(44), y + S(40), S(84), S(119), S(10));
    c.text(x + S(150), y + S(52), "Paused", S(24), kAccent, Font::Bold);
    c.text(x + S(150), y + S(86), Canvas::ellipsize(running_ ? running_->title : "", S(34), Font::Bold, w - S(200)), S(34), kText, Font::Bold);
    static const char* items[3] = {"Resume", "Reset", "Quit to library"};
    for (int i = 0; i < 3; i++) {
        float ry = y + S(190) + i * S(76);
        bool sel = i == pause_sel_;
        if (sel) c.fill_rrect(x + S(30), ry, w - S(60), S(64), S(16), rgba(77, 141, 255, 70));
        float ix = x + S(70), iy = ry + S(32);
        u32 ic = sel ? kText : kDim;
        if (i == 0) {  // play triangle
            c.line(ix - S(8), iy - S(12), ix - S(8), iy + S(12), S(3), ic);
            c.line(ix - S(8), iy - S(12), ix + S(12), iy, S(3), ic);
            c.line(ix - S(8), iy + S(12), ix + S(12), iy, S(3), ic);
        } else if (i == 1) {
            c.ring(ix, iy, S(12), S(3), ic);
        } else {
            c.line(ix - S(10), iy - S(10), ix + S(10), iy + S(10), S(3), ic);
            c.line(ix - S(10), iy + S(10), ix + S(10), iy - S(10), S(3), ic);
        }
        c.text(x + S(110), ry + S(14), items[i], S(28), ic, Font::SemiBold);
    }
}
