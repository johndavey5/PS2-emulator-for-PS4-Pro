#pragma once
#include "bios_scanner.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <set>
#include <unordered_map>
#include <vector>

struct AppPaths {
    std::string root;    // e.g. /data/ps2emu on PS4, ./ps2emu_data on desktop
    std::string bios;    // <root>/bios   - put PS2 BIOS dumps here
    std::string isos;    // <root>/isos   - put PS2 game ISOs (.iso) here
    std::string covers;  // <root>/covers - downloaded cover art cache
    std::string config;  // <root>/config
    std::vector<std::string> extra_isos;  // additional ISO folders (e.g. USB drives), scanned if present
    static AppPaths from_root(const std::string& root);
    void create_all() const;
};

enum class CoverState { Unknown, Downloading, Ready, Missing };

struct GameEntry {
    std::string path;
    std::string file_name;
    std::string serial;   // "SLUS-20062"; empty if not detected
    std::string title;    // from game index, else file name
    std::string region;   // "NTSC-U", "PAL", "NTSC-J" ...
    bool is_ps1 = false;
    bool valid_disc = false;
    std::string cover_path;
    std::atomic<CoverState> cover_state{CoverState::Unknown};
    GameEntry() = default;
    GameEntry(const GameEntry& o) { *this = o; }
    GameEntry& operator=(const GameEntry& o) {
        path = o.path; file_name = o.file_name; serial = o.serial; title = o.title;
        region = o.region; is_ps1 = o.is_ps1; valid_disc = o.valid_disc; cover_path = o.cover_path;
        cover_state = o.cover_state.load();
        return *this;
    }
};

// Reads the boot serial out of SYSTEM.CNF ("BOOT2 = cdrom0:\SLUS_200.62;1" -> "SLUS-20062").
bool detect_disc_serial(const std::string& image_path, std::string& serial, bool& is_ps1, std::string& boot_elf);
// Same, for an optical drive device.
bool detect_disc_serial_device(const std::string& device, std::string& serial, bool& is_ps1, std::string& boot_elf);

class GameLibrary {
public:
    explicit GameLibrary(const AppPaths& paths);
    ~GameLibrary();

    void rescan();  // rescans BIOS + ISO folders; safe to call any time from the UI thread
    std::vector<BiosInfo> bios() { std::lock_guard<std::mutex> l(mu_); return bios_; }
    std::vector<GameEntry*> games();  // pointers stay valid until next rescan()
    int selected_bios = 0;

    // Cover art: downloads happen on a background worker.
    void set_auto_download(bool on) { auto_download_ = on; }
    void request_cover(GameEntry* g);
    std::atomic<int> covers_version{0};  // bumps when a cover finishes, so the UI can reload

    void load_title_db();  // loads <config>/GameIndex.yaml (downloads it if missing)
    // Title / region from the game database ("" if unknown).
    std::string title_for(const std::string& serial);
    std::string region_for(const std::string& serial);
    // Cover for any serial (e.g. a disc in the drive); queues a download when missing.
    // Returns the expected path and whether it's on disk.
    std::string cover_for_serial(const std::string& serial, bool& ready);
    const AppPaths& paths() const { return paths_; }

private:
    void worker();
    AppPaths paths_;
    std::mutex mu_;
    std::vector<BiosInfo> bios_;
    std::vector<std::unique_ptr<GameEntry>> games_;
    std::unordered_map<std::string, std::pair<std::string, std::string>> title_db_;  // serial -> (name, region)

    std::atomic<bool> auto_download_{true};
    std::mutex q_mu_;
    std::condition_variable q_cv_;
    std::deque<std::pair<std::string, std::string>> queue_;  // (serial, dest path)
    std::atomic<bool> quit_{false};
    std::thread worker_;
    std::atomic<bool> title_db_loading_{false};
    std::set<std::string> pending_;  // serials queued via cover_for_serial
};
