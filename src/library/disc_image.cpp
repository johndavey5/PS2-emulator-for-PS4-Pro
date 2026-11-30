#include "disc_image.h"
#include "common/log.h"
#include <algorithm>
#include <cctype>

static const u8 kSyncPattern[12] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};

std::unique_ptr<DiscImage> DiscImage::open(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return nullptr;
    std::unique_ptr<DiscImage> d(new DiscImage());
    d->f_ = f;
    d->path_ = path;
    fseeko(f, 0, SEEK_END);
    u64 size = (u64)ftello(f);

    // Detect raw 2352-byte sectors by the CD sync pattern.
    u8 head[16] = {};
    fseeko(f, 0, SEEK_SET);
    if (std::fread(head, 1, 16, f) == 16 && std::memcmp(head, kSyncPattern, 12) == 0 && size % 2352 == 0) {
        d->sector_size_ = 2352;
        u8 mode = head[15];
        d->data_offset_ = (mode == 2) ? 24 : 16;  // Mode 2 Form 1 has an 8-byte subheader
    } else {
        d->sector_size_ = 2048;
        d->data_offset_ = 0;
    }
    d->sectors_ = (u32)(size / d->sector_size_);
    return d;
}

std::unique_ptr<DiscImage> DiscImage::open_device(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return nullptr;
    std::unique_ptr<DiscImage> d(new DiscImage());
    d->f_ = f;
    d->path_ = path;
    d->sector_size_ = 2048;
    d->data_offset_ = 0;
    u8 pvd[2048];
    if (fseeko(f, 16 * 2048, SEEK_SET) != 0 || std::fread(pvd, 1, 2048, f) != 2048) return nullptr;
    if (pvd[0] != 1 || std::memcmp(pvd + 1, "CD001", 5) != 0) return nullptr;
    d->sectors_ = pvd[80] | (pvd[81] << 8) | (pvd[82] << 16) | ((u32)pvd[83] << 24);  // volume space size
    return d;
}

DiscImage::~DiscImage() {
    if (f_) std::fclose(f_);
}

bool DiscImage::read_sector(u32 lba, u8* out) {
    if (lba >= sectors_) return false;
    if (fseeko(f_, (off_t)lba * sector_size_ + data_offset_, SEEK_SET) != 0) return false;
    return std::fread(out, 1, 2048, f_) == 2048;
}

bool DiscImage::read_raw(u32 lba, u32 count, u8* out, u32 sz) {
    for (u32 i = 0; i < count; i++) {
        if (lba + i >= sectors_) return false;
        if (sz == sector_size_) {
            fseeko(f_, (off_t)(lba + i) * sector_size_, SEEK_SET);
            if (std::fread(out + i * sz, 1, sz, f_) != sz) return false;
        } else if (sz == 2048) {
            if (!read_sector(lba + i, out + i * sz)) return false;
        } else {
            // Synthesize a raw sector header around 2048 bytes of user data (best effort).
            std::memset(out + i * sz, 0, sz);
            u32 off = sz >= 2352 ? 24 : (sz >= 2340 ? 12 : 0);
            if (!read_sector(lba + i, out + i * sz + off)) return false;
        }
    }
    return true;
}

static u32 le32(const u8* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((u32)p[3] << 24); }

bool Iso9660::mount() {
    u8 sec[2048];
    for (u32 lba = 16; lba < 32; lba++) {
        if (!disc_.read_sector(lba, sec)) return false;
        if (std::memcmp(sec + 1, "CD001", 5) != 0) continue;
        if (sec[0] == 1) {  // Primary Volume Descriptor
            const u8* r = sec + 156;
            root_.lba = le32(r + 2);
            root_.size = le32(r + 10);
            root_.is_dir = true;
            volume_id_.assign((const char*)sec + 40, 32);
            while (!volume_id_.empty() && volume_id_.back() == ' ') volume_id_.pop_back();
            return true;
        }
        if (sec[0] == 255) break;
    }
    return false;
}

std::vector<Iso9660::Entry> Iso9660::list_dir(const Entry& dir) {
    std::vector<Entry> out;
    u8 sec[2048];
    u32 sectors = (dir.size + 2047) / 2048;
    for (u32 s = 0; s < sectors; s++) {
        if (!disc_.read_sector(dir.lba + s, sec)) break;
        u32 pos = 0;
        while (pos < 2048) {
            u8 len = sec[pos];
            if (len == 0) break;  // rest of sector is padding
            if (pos + len > 2048 || len < 34) break;
            const u8* r = sec + pos;
            u8 name_len = r[32];
            Entry e;
            e.lba = le32(r + 2);
            e.size = le32(r + 10);
            e.is_dir = (r[25] & 2) != 0;
            if (!(name_len == 1 && (r[33] == 0 || r[33] == 1))) {
                e.name.assign((const char*)r + 33, name_len);
                out.push_back(e);
            }
            pos += len;
        }
    }
    return out;
}

static std::string normalize(std::string s) {
    auto semi = s.find(';');
    if (semi != std::string::npos) s.resize(semi);
    if (!s.empty() && s.back() == '.') s.pop_back();
    for (auto& c : s) c = (char)std::toupper((unsigned char)c);
    return s;
}

bool Iso9660::find(const std::string& path, Entry& out) {
    Entry cur = root_;
    size_t i = 0;
    std::string p = path;
    std::replace(p.begin(), p.end(), '/', '\\');
    while (i < p.size()) {
        while (i < p.size() && p[i] == '\\') i++;
        if (i >= p.size()) break;
        size_t j = p.find('\\', i);
        std::string part = normalize(p.substr(i, j == std::string::npos ? std::string::npos : j - i));
        bool found = false;
        for (auto& e : list_dir(cur)) {
            if (normalize(e.name) == part) {
                cur = e;
                found = true;
                break;
            }
        }
        if (!found) return false;
        if (j == std::string::npos) break;
        i = j;
    }
    out = cur;
    return true;
}

bool Iso9660::read_file(const Entry& e, std::vector<u8>& out, u32 max_bytes) {
    u32 size = std::min(e.size, max_bytes);
    out.resize(size);
    u8 sec[2048];
    for (u32 off = 0; off < size; off += 2048) {
        if (!disc_.read_sector(e.lba + off / 2048, sec)) return false;
        std::memcpy(out.data() + off, sec, std::min<u32>(2048, size - off));
    }
    return true;
}
