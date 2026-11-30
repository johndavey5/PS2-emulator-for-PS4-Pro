#pragma once
#include "common/types.h"
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

// Random-access reader for a PS2 disc image. Exposes 2048-byte user-data sectors
// regardless of the on-disk format (.iso = 2048 bytes/sector, .bin = 2352 raw).
class DiscImage {
public:
    static std::unique_ptr<DiscImage> open(const std::string& path);
    // Opens an optical drive / block device (2048-byte sectors). The size comes from the
    // ISO9660 volume descriptor because device nodes often don't report a file size.
    static std::unique_ptr<DiscImage> open_device(const std::string& path);
    ~DiscImage();

    bool read_sector(u32 lba, u8* out2048);
    // Reads 'count' raw sectors at the image's native sector size (for CDVD raw reads).
    bool read_raw(u32 lba, u32 count, u8* out, u32 sector_size);
    u32 sector_count() const { return sectors_; }
    u32 native_sector_size() const { return sector_size_; }
    bool is_dvd() const { return sectors_ > 360000; }  // > ~700MB => DVD media
    const std::string& path() const { return path_; }

private:
    DiscImage() = default;
    FILE* f_ = nullptr;
    std::string path_;
    u32 sector_size_ = 2048;
    u32 data_offset_ = 0;  // offset of user data within a raw sector
    u32 sectors_ = 0;
};

// Minimal ISO9660 file system reader on top of DiscImage.
class Iso9660 {
public:
    struct Entry {
        std::string name;
        u32 lba = 0;
        u32 size = 0;
        bool is_dir = false;
    };

    explicit Iso9660(DiscImage& disc) : disc_(disc) {}
    bool mount();
    // Path like "SYSTEM.CNF" or "\\DATA\\FILE.BIN;1". Case-insensitive, version suffix optional.
    bool find(const std::string& path, Entry& out);
    bool read_file(const Entry& e, std::vector<u8>& out, u32 max_bytes = 0xFFFFFFFF);
    std::vector<Entry> list_dir(const Entry& dir);
    const std::string& volume_id() const { return volume_id_; }

private:
    DiscImage& disc_;
    Entry root_;
    std::string volume_id_;
};
