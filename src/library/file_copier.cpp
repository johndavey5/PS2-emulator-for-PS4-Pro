#include "file_copier.h"
#include "bios_scanner.h"
#include "fs_util.h"
#include "game_library.h"
#include "common/log.h"
#include <cstdio>
#include <memory>

FileKind classify_file(const std::string& path, std::string* detail) {
    std::string ext = fs::extension_lower(path);
    if (ext == "iso") {
        std::string serial, boot;
        bool ps1 = false;
        if (detect_disc_serial(path, serial, ps1, boot) && !ps1) {
            if (detail) *detail = serial;
            return FileKind::Ps2Iso;
        }
        return FileKind::Other;
    }
    unsigned long long size = fs::file_size(path);
    if (size >= 4 * 1024 * 1024 && size <= 8 * 1024 * 1024) {
        BiosInfo info;
        if (identify_bios(path, info)) {
            if (detail) *detail = info.description;
            return FileKind::Bios;
        }
    }
    return FileKind::Other;
}

FileCopier::~FileCopier() {
    cancel_ = true;
    if (thread_.joinable()) thread_.join();
}

bool FileCopier::start(std::vector<Job> jobs, std::string& error) {
    if (busy_) { error = "A copy is already in progress."; return false; }
    if (thread_.joinable()) thread_.join();
    unsigned long long total = 0;
    for (auto& j : jobs) total += fs::file_size(j.src);
    if (!jobs.empty()) {
        unsigned long long free = fs::free_space(fs::parent(jobs[0].dst));
        if (free && total > free) {
            error = "Not enough free space: need " + fs::human_size(total) + ", have " + fs::human_size(free) + ".";
            return false;
        }
    }
    bytes_done = 0;
    bytes_total = total;
    file_index = 0;
    file_count = (int)jobs.size();
    cancel_ = false;
    finished_ = false;
    busy_ = true;
    thread_ = std::thread([this, jobs]() mutable { worker(std::move(jobs)); });
    return true;
}

bool FileCopier::take_finished(std::string& message) {
    if (!finished_) return false;
    finished_ = false;
    std::lock_guard<std::mutex> l(mu_);
    message = message_;
    return true;
}

void FileCopier::worker(std::vector<Job> jobs) {
    int ok = 0;
    std::string failure;
    std::unique_ptr<char[]> buf(new char[4 * 1024 * 1024]);
    for (size_t i = 0; i < jobs.size() && !cancel_; i++) {
        const Job& j = jobs[i];
        file_index = (int)i + 1;
        {
            std::lock_guard<std::mutex> l(mu_);
            current_ = fs::filename(j.src);
        }
        std::string part = j.dst + ".part";
        FILE* in = std::fopen(j.src.c_str(), "rb");
        FILE* out = in ? std::fopen(part.c_str(), "wb") : nullptr;
        bool good = in && out;
        if (!good) failure = "Could not open " + fs::filename(in ? j.dst : j.src);
        while (good && !cancel_) {
            size_t n = std::fread(buf.get(), 1, 4 * 1024 * 1024, in);
            if (n == 0) { good = !std::ferror(in); if (!good) failure = "Read error on " + fs::filename(j.src); break; }
            if (std::fwrite(buf.get(), 1, n, out) != n) { good = false; failure = "Write error (disk full?)"; break; }
            bytes_done += n;
        }
        if (in) std::fclose(in);
        if (out && std::fclose(out) != 0) { good = false; failure = "Write error (disk full?)"; }
        if (good && !cancel_ && std::rename(part.c_str(), j.dst.c_str()) == 0) {
            ok++;
            LOGI("copy", "copied %s -> %s", j.src.c_str(), j.dst.c_str());
        } else {
            std::remove(part.c_str());
            if (!cancel_) break;
        }
    }
    std::lock_guard<std::mutex> l(mu_);
    if (cancel_) message_ = "Copy cancelled. " + std::to_string(ok) + " file(s) copied.";
    else if (!failure.empty()) message_ = failure + ". " + std::to_string(ok) + " file(s) copied.";
    else message_ = "Done: " + std::to_string(ok) + " file(s) copied.";
    current_.clear();
    busy_ = false;
    finished_ = true;
}
