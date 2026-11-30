#include "disc_drive.h"
#include "disc_image.h"
#include "fs_util.h"
#include "game_library.h"
#include "common/log.h"
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <fcntl.h>
#include <memory>
#include <unistd.h>

DriveInfo probe_drive(const std::string& device) {
    DriveInfo info;
    info.device = device;
    auto disc = DiscImage::open_device(device);
    if (!disc) return info;
    info.disc = true;
    info.sectors = disc->sector_count();
    info.dvd = disc->is_dvd();
    Iso9660 iso(*disc);
    if (!iso.mount()) return info;
    info.volume_id = iso.volume_id();
    disc.reset();
    std::string serial, boot;
    bool ps1 = false;
    if (detect_disc_serial_device(device, serial, ps1, boot) && !ps1) {
        info.ps2 = true;
        info.serial = serial;
    }
    return info;
}

std::string iso_name_for(const std::string& title, const std::string& serial) {
    std::string t;
    for (char c : title) {
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') t += ' ';
        else t += c;
    }
    while (!t.empty() && (t.back() == ' ' || t.back() == '.')) t.pop_back();
    if (t.empty()) t = "PS2 Game";
    if (t.size() > 80) t.resize(80);
    return serial.empty() ? t + ".iso" : t + " [" + serial + "].iso";
}

// ---------------- DriveMonitor ----------------
DriveMonitor::DriveMonitor(std::vector<std::string> devices) : devices_(std::move(devices)) {
    thread_ = std::thread([this] { loop(); });
}

DriveMonitor::~DriveMonitor() {
    quit_ = true;
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

std::vector<std::string> DriveMonitor::present_devices() {
    std::lock_guard<std::mutex> l(mu_);
    return present_;
}

DriveInfo DriveMonitor::current() {
    std::lock_guard<std::mutex> l(mu_);
    return current_;
}

void DriveMonitor::loop() {
    while (!quit_) {
        if (!paused_) {
            std::vector<std::string> present;
            DriveInfo best;
            for (auto& d : devices_) {
                if (!fs::exists(d)) continue;
                present.push_back(d);
                DriveInfo info = probe_drive(d);
                if (info.ps2 || (!best.disc && info.disc) || best.device.empty()) {
                    if (!best.ps2) best = info;
                }
            }
            bool changed;
            {
                std::lock_guard<std::mutex> l(mu_);
                changed = best.device != current_.device || best.disc != current_.disc || best.serial != current_.serial ||
                          best.sectors != current_.sectors;
                current_ = best;
                present_ = present;
            }
            if (changed) {
                version++;
                if (best.ps2) LOGI("drive", "PS2 disc in %s: %s (%u sectors)", best.device.c_str(), best.serial.c_str(), best.sectors);
            }
        }
        std::unique_lock<std::mutex> l(cv_mu_);
        cv_.wait_for(l, std::chrono::milliseconds(2000), [this] { return quit_.load(); });
    }
}

// ---------------- DiscRipper ----------------
DiscRipper::~DiscRipper() {
    cancel_ = true;
    if (thread_.joinable()) thread_.join();
}

bool DiscRipper::start(const DriveInfo& disc, const std::string& dest, std::string& error) {
    if (busy_) { error = "A disc is already being copied."; return false; }
    if (!disc.ps2 || disc.sectors == 0) { error = "No PS2 disc to copy."; return false; }
    if (fs::exists(dest)) { error = "This game is already in your library."; return false; }
    unsigned long long free = fs::free_space(fs::parent(dest));
    if (free && disc.bytes() > free) {
        error = "Not enough free space: the disc needs " + fs::human_size(disc.bytes()) + ", " + fs::human_size(free) + " is free.";
        return false;
    }
    if (thread_.joinable()) thread_.join();
    bytes_done = 0;
    bytes_total = disc.bytes();
    cancel_ = false;
    finished_ = false;
    busy_ = true;
    thread_ = std::thread([this, disc, dest] { worker(disc, dest); });
    return true;
}

bool DiscRipper::take_finished(std::string& message, bool& ok) {
    if (!finished_) return false;
    finished_ = false;
    std::lock_guard<std::mutex> l(mu_);
    message = message_;
    ok = ok_;
    return true;
}

void DiscRipper::worker(DriveInfo disc, std::string dest) {
    const unsigned kChunk = 64;  // sectors per read (128 KiB)
    std::string part = dest + ".part";
    std::string error;
    int fd = ::open(disc.device.c_str(), O_RDONLY);
    FILE* out = fd >= 0 ? std::fopen(part.c_str(), "wb") : nullptr;
    if (fd < 0) error = "Could not open the disc drive.";
    else if (!out) error = "Could not create " + fs::filename(part) + ".";
    std::unique_ptr<u8[]> buf(new u8[kChunk * 2048]);
    for (unsigned lba = 0; error.empty() && lba < disc.sectors && !cancel_;) {
        unsigned n = std::min(kChunk, disc.sectors - lba);
        ssize_t got = pread(fd, buf.get(), (size_t)n * 2048, (off_t)lba * 2048);
        if (got != (ssize_t)n * 2048) {
            // Retry sector by sector (scratched discs often fail on just a few sectors).
            for (unsigned i = 0; i < n && error.empty(); i++) {
                bool ok = false;
                for (int attempt = 0; attempt < 3 && !ok; attempt++)
                    ok = pread(fd, buf.get() + i * 2048, 2048, (off_t)(lba + i) * 2048) == 2048;
                if (!ok) error = "Read error at sector " + std::to_string(lba + i) + ". Clean the disc and try again.";
            }
            if (!error.empty()) break;
        }
        if (std::fwrite(buf.get(), 1, (size_t)n * 2048, out) != (size_t)n * 2048) {
            error = "Write error (is the storage full?).";
            break;
        }
        lba += n;
        bytes_done = (unsigned long long)lba * 2048;
    }
    if (fd >= 0) ::close(fd);
    if (out && std::fclose(out) != 0 && error.empty()) error = "Write error (is the storage full?).";
    bool ok = false;
    if (error.empty() && !cancel_) {
        // Verify: the image must mount and carry the same PS2 serial as the disc.
        std::string serial, boot;
        bool ps1 = false;
        if (detect_disc_serial(part, serial, ps1, boot) && serial == disc.serial && std::rename(part.c_str(), dest.c_str()) == 0) ok = true;
        else error = "The copied image failed verification.";
    }
    if (!ok) std::remove(part.c_str());
    std::lock_guard<std::mutex> l(mu_);
    if (ok) message_ = "Added " + fs::filename(dest) + " to your library.";
    else if (cancel_) message_ = "Disc copy cancelled.";
    else message_ = error;
    ok_ = ok;
    busy_ = false;
    finished_ = true;
}
