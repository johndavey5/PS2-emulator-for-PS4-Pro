#pragma once
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// What's in an optical drive.
struct DriveInfo {
    std::string device;      // e.g. /dev/cd0 (PS4/FreeBSD) or /dev/sr0 (Linux)
    bool disc = false;       // a readable data disc is inserted
    bool ps2 = false;        // ... and it's a PS2 game
    std::string serial;      // SLUS-20312
    std::string volume_id;
    unsigned sectors = 0;    // 2048-byte sectors
    bool dvd = false;
    unsigned long long bytes() const { return (unsigned long long)sectors * 2048; }
};

// Identifies the disc in a drive (or any file/device that holds a 2048-byte-sector image).
DriveInfo probe_drive(const std::string& device);

// Polls candidate drive devices in the background and reports the first PS2 disc it finds.
class DriveMonitor {
public:
    explicit DriveMonitor(std::vector<std::string> devices);
    ~DriveMonitor();
    // Devices that exist on this system (a drive is attached even if it's empty).
    std::vector<std::string> present_devices();
    DriveInfo current();               // best disc currently inserted (ps2 preferred)
    std::atomic<int> version{0};       // bumps when the inserted disc changes
    void pause(bool p) { paused_ = p; }

private:
    void loop();
    std::vector<std::string> devices_;
    std::mutex mu_;
    DriveInfo current_;
    std::vector<std::string> present_;
    std::atomic<bool> quit_{false}, paused_{false};
    std::condition_variable cv_;
    std::mutex cv_mu_;
    std::thread thread_;
};

// Rips a disc to an ISO file on a background thread.
class DiscRipper {
public:
    ~DiscRipper();
    bool start(const DriveInfo& disc, const std::string& dest_iso, std::string& error);
    void cancel() { cancel_ = true; }
    bool busy() const { return busy_; }
    bool take_finished(std::string& message, bool& ok);
    std::atomic<unsigned long long> bytes_done{0}, bytes_total{0};

private:
    void worker(DriveInfo disc, std::string dest);
    std::thread thread_;
    std::atomic<bool> busy_{false}, cancel_{false}, finished_{false};
    std::mutex mu_;
    std::string message_;
    bool ok_ = false;
};

// "Final Fantasy X" + "SLUS-20312" -> "Final Fantasy X [SLUS-20312].iso" (file-system safe)
std::string iso_name_for(const std::string& title, const std::string& serial);
