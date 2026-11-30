#pragma once
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// What a file on a USB drive is, from the emulator's point of view.
enum class FileKind { Ps2Iso, Bios, Other };
FileKind classify_file(const std::string& path, std::string* detail = nullptr);

// Copies files on a background thread with progress reporting and cancellation.
// Data goes to "<dest>.part" first and is renamed when complete, so a cancelled or
// failed copy never leaves a half-written ISO in the library.
class FileCopier {
public:
    struct Job {
        std::string src, dst;
    };
    ~FileCopier();
    // Returns false (with an error message) if a copy is running or there isn't enough space.
    bool start(std::vector<Job> jobs, std::string& error);
    void cancel() { cancel_ = true; }
    bool busy() const { return busy_; }
    // Set once when a batch finishes; consume with take_finished().
    bool take_finished(std::string& message);

    std::atomic<unsigned long long> bytes_done{0}, bytes_total{0};
    std::atomic<int> file_index{0}, file_count{0};
    std::string current_name() {
        std::lock_guard<std::mutex> l(mu_);
        return current_;
    }

private:
    void worker(std::vector<Job> jobs);
    std::thread thread_;
    std::atomic<bool> busy_{false}, cancel_{false}, finished_{false};
    std::mutex mu_;
    std::string current_, message_;
};
