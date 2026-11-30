#include "game_library.h"
#include "disc_image.h"
#include "fs_util.h"
#include "http.h"
#include "common/log.h"
#include <algorithm>
#include <cctype>
#include <set>

static const char* kCoverUrl = "https://raw.githubusercontent.com/xlenore/ps2-covers/main/covers/default/";
static const char* kGameIndexUrl = "https://raw.githubusercontent.com/PCSX2/pcsx2/master/bin/resources/GameIndex.yaml";

AppPaths AppPaths::from_root(const std::string& root) {
    AppPaths p;
    p.root = root;
    p.bios = fs::join(root, "bios");
    p.isos = fs::join(root, "isos");
    p.covers = fs::join(root, "covers");
    p.config = fs::join(root, "config");
    return p;
}

void AppPaths::create_all() const {
    for (auto* d : {&root, &bios, &isos, &covers, &config}) fs::make_dirs(*d);
}

static bool detect_serial_in(DiscImage* disc, std::string& serial, bool& is_ps1, std::string& boot_elf);

bool detect_disc_serial(const std::string& image_path, std::string& serial, bool& is_ps1, std::string& boot_elf) {
    auto disc = DiscImage::open(image_path);
    return disc && detect_serial_in(disc.get(), serial, is_ps1, boot_elf);
}

bool detect_disc_serial_device(const std::string& device, std::string& serial, bool& is_ps1, std::string& boot_elf) {
    auto disc = DiscImage::open_device(device);
    return disc && detect_serial_in(disc.get(), serial, is_ps1, boot_elf);
}

static bool detect_serial_in(DiscImage* disc, std::string& serial, bool& is_ps1, std::string& boot_elf) {
    Iso9660 iso(*disc);
    if (!iso.mount()) return false;
    Iso9660::Entry e;
    if (!iso.find("SYSTEM.CNF", e)) return false;
    std::vector<u8> data;
    if (!iso.read_file(e, data, 4096)) return false;
    std::string cnf(data.begin(), data.end());

    is_ps1 = false;
    size_t pos = cnf.find("BOOT2");
    if (pos == std::string::npos) {
        pos = cnf.find("BOOT");
        if (pos == std::string::npos) return false;
        is_ps1 = true;
    }
    size_t eq = cnf.find('=', pos);
    if (eq == std::string::npos) return false;
    size_t end = cnf.find_first_of("\r\n", eq);
    std::string val = cnf.substr(eq + 1, end == std::string::npos ? std::string::npos : end - eq - 1);
    while (!val.empty() && std::isspace((unsigned char)val.front())) val.erase(0, 1);
    while (!val.empty() && std::isspace((unsigned char)val.back())) val.pop_back();
    boot_elf = val;  // "cdrom0:\SLUS_200.62;1"

    // Take the file name after the last separator, strip version suffix.
    size_t sep = val.find_last_of("\\/:");
    std::string name = sep == std::string::npos ? val : val.substr(sep + 1);
    size_t semi = name.find(';');
    if (semi != std::string::npos) name.resize(semi);
    // "SLUS_200.62" -> "SLUS-20062"
    std::string s;
    for (char c : name) {
        if (c == '_') s += '-';
        else if (c != '.') s += (char)std::toupper((unsigned char)c);
    }
    if (s.size() < 8) return false;
    serial = s;
    return true;
}

GameLibrary::GameLibrary(const AppPaths& paths) : paths_(paths) {
    paths_.create_all();
    worker_ = std::thread([this] { worker(); });
}

GameLibrary::~GameLibrary() {
    quit_ = true;
    q_cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

// Only PS2 game ISOs are accepted.
static bool is_disc_ext(const std::string& ext) { return ext == "iso"; }

void GameLibrary::rescan() {
    auto bios = scan_bios_dir(paths_.bios);
    std::vector<std::unique_ptr<GameEntry>> games;
    std::vector<std::string> files = fs::list_files(paths_.isos);
    for (auto& dir : paths_.extra_isos)
        for (auto& f : fs::list_files(dir)) files.push_back(f);
    for (auto& f : files) {
        if (!is_disc_ext(fs::extension_lower(f))) continue;
        auto g = std::make_unique<GameEntry>();
        g->path = f;
        g->file_name = fs::filename(f);
        g->title = fs::stem(f);
        std::string boot;
        g->valid_disc = detect_disc_serial(f, g->serial, g->is_ps1, boot);
        if (!g->valid_disc || g->is_ps1) {
            LOGW("library", "skipping %s: not a PS2 game ISO", g->file_name.c_str());
            continue;
        }
        games.push_back(std::move(g));
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        for (auto& g : games) {
            auto it = title_db_.find(g->serial);
            if (it != title_db_.end()) {
                g->title = it->second.first;
                g->region = it->second.second;
            }
        }
        std::sort(games.begin(), games.end(), [](auto& a, auto& b) { return a->title < b->title; });
        bios_ = std::move(bios);
        games_ = std::move(games);
        if (selected_bios >= (int)bios_.size()) selected_bios = 0;
    }
    LOGI("library", "found %zu BIOS file(s), %zu game(s)", bios_.size(), games_.size());
    for (auto* g : this->games()) request_cover(g);
}

std::vector<GameEntry*> GameLibrary::games() {
    std::lock_guard<std::mutex> l(mu_);
    std::vector<GameEntry*> out;
    for (auto& g : games_) out.push_back(g.get());
    return out;
}

void GameLibrary::request_cover(GameEntry* g) {
    if (g->serial.empty()) {
        g->cover_state = CoverState::Missing;
        return;
    }
    std::string dest = fs::join(paths_.covers, g->serial + ".jpg");
    g->cover_path = dest;
    if (fs::exists(dest)) {
        g->cover_state = CoverState::Ready;
        return;
    }
    if (fs::exists(dest + ".missing") || !auto_download_) {
        g->cover_state = CoverState::Missing;
        return;
    }
    g->cover_state = CoverState::Downloading;
    std::lock_guard<std::mutex> l(q_mu_);
    queue_.push_back({g->serial, dest});
    q_cv_.notify_one();
}

void GameLibrary::worker() {
    while (!quit_) {
        std::pair<std::string, std::string> job;
        {
            std::unique_lock<std::mutex> l(q_mu_);
            q_cv_.wait(l, [this] { return quit_ || !queue_.empty(); });
            if (quit_) return;
            job = queue_.front();
            queue_.pop_front();
        }
        std::string serial = job.first;
        std::string url = std::string(kCoverUrl) + serial + ".jpg";
        std::vector<unsigned char> body;
        int status = 0;
        bool ok = http_get(url, body, &status) && body.size() > 100;
        if (ok) {
            fs::write_file(job.second, body.data(), body.size());
            LOGI("covers", "downloaded cover for %s", serial.c_str());
        } else if (status == 404) {
            fs::write_file(job.second + ".missing", "", 0);  // don't retry every launch
            LOGW("covers", "no cover available for %s", serial.c_str());
        } else {
            LOGW("covers", "cover download failed for %s (status %d)", serial.c_str(), status);
        }
        std::lock_guard<std::mutex> l(mu_);
        for (auto& g : games_) {
            if (g->serial == serial) g->cover_state = ok ? CoverState::Ready : CoverState::Missing;
        }
        covers_version++;
    }
}

void GameLibrary::load_title_db() {
    std::string path = fs::join(paths_.config, "GameIndex.yaml");
    std::vector<unsigned char> data;
    if (!fs::read_file(path, data)) {
        int status = 0;
        if (!auto_download_ || !http_get(kGameIndexUrl, data, &status)) {
            LOGW("library", "game title database unavailable (status %d)", status);
            return;
        }
        fs::write_file(path, data.data(), data.size());
    }
    // Tiny line-based parser for the subset we need:
    // SERIAL:\n  name: "Title"\n  region: "NTSC-U"
    std::unordered_map<std::string, std::pair<std::string, std::string>> db;
    std::string cur;
    size_t i = 0, n = data.size();
    auto unquote = [](std::string s) {
        while (!s.empty() && (s.back() == '\r' || s.back() == ' ')) s.pop_back();
        if (s.size() >= 2 && s.front() == '"' && s.back() == '"') s = s.substr(1, s.size() - 2);
        return s;
    };
    while (i < n) {
        size_t j = i;
        while (j < n && data[j] != '\n') j++;
        std::string line((const char*)&data[i], j - i);
        i = j + 1;
        if (line.empty() || line[0] == '#') continue;
        if (line[0] != ' ') {
            auto c = line.find(':');
            cur = c == std::string::npos ? "" : line.substr(0, c);
        } else if (!cur.empty()) {
            if (line.rfind("  name:", 0) == 0) db[cur].first = unquote(line.substr(8));
            else if (line.rfind("  region:", 0) == 0) db[cur].second = unquote(line.substr(10));
        }
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        title_db_ = std::move(db);
        for (auto& g : games_) {
            auto it = title_db_.find(g->serial);
            if (it != title_db_.end()) {
                g->title = it->second.first;
                g->region = it->second.second;
            }
        }
    }
    LOGI("library", "title database: %zu entries", title_db_.size());
}

std::string GameLibrary::title_for(const std::string& serial) {
    std::lock_guard<std::mutex> l(mu_);
    auto it = title_db_.find(serial);
    return it == title_db_.end() ? "" : it->second.first;
}

std::string GameLibrary::region_for(const std::string& serial) {
    std::lock_guard<std::mutex> l(mu_);
    auto it = title_db_.find(serial);
    return it == title_db_.end() ? "" : it->second.second;
}

std::string GameLibrary::cover_for_serial(const std::string& serial, bool& ready) {
    std::string dest = fs::join(paths_.covers, serial + ".jpg");
    ready = fs::exists(dest);
    if (!ready && !serial.empty() && auto_download_ && !fs::exists(dest + ".missing")) {
        std::lock_guard<std::mutex> l(q_mu_);
        bool queued = false;
        for (auto& j : queue_) queued |= j.first == serial;
        if (!queued && !pending_.count(serial)) {
            pending_.insert(serial);
            queue_.push_back({serial, dest});
            q_cv_.notify_one();
        }
    }
    return dest;
}
