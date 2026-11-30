#include "bios_scanner.h"
#include "fs_util.h"
#include <cstdio>
#include <algorithm>

static constexpr u32 kBiosSize = 4 * 1024 * 1024;

bool load_bios(const std::string& path, std::vector<u8>& rom) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (size < (long)kBiosSize || size > (long)kBiosSize * 2) {  // some dumps include extra ROM1
        std::fclose(f);
        return false;
    }
    rom.resize(kBiosSize);
    bool ok = std::fread(rom.data(), 1, kBiosSize, f) == kBiosSize;
    std::fclose(f);
    return ok;
}

static const char* region_name(char c) {
    switch (c) {
        case 'J': return "Japan";
        case 'A': return "USA";
        case 'E': return "Europe";
        case 'H': return "Asia";
        case 'C': return "China";
        case 'T': return "T10K";
        case 'X': return "Test";
        case 'P': return "Free";
        default:  return "Unknown";
    }
}

bool identify_bios(const std::string& path, BiosInfo& out) {
    std::vector<u8> rom;
    if (!load_bios(path, rom)) return false;

    // Locate ROMDIR: 16-byte aligned entry named "RESET".
    u32 dir = 0xFFFFFFFF;
    for (u32 off = 0; off < 0x10000; off += 16) {
        if (std::memcmp(&rom[off], "RESET\0", 6) == 0) { dir = off; break; }
    }
    if (dir == 0xFFFFFFFF) return false;

    // Walk entries: name[10], ext_size u16, file_size u32. Files packed on 16-byte boundaries.
    u32 file_off = 0;
    std::string romver;
    for (u32 e = dir; e + 16 <= rom.size(); e += 16) {
        if (rom[e] == 0) break;
        char name[11] = {};
        std::memcpy(name, &rom[e], 10);
        u32 fsize;
        std::memcpy(&fsize, &rom[e + 12], 4);
        if (std::strcmp(name, "ROMVER") == 0 && file_off + 14 <= rom.size()) {
            romver.assign((const char*)&rom[file_off], 14);
            break;
        }
        file_off += (fsize + 15) & ~15u;
    }
    if (romver.size() < 14) return false;

    out.path = path;
    out.file_name = fs::filename(path);
    out.version = romver.substr(0, 2) + "." + romver.substr(2, 2);
    if (out.version[0] == '0') out.version.erase(0, 1);
    out.region = region_name(romver[4]);
    out.date = romver.substr(6, 4) + "-" + romver.substr(10, 2) + "-" + romver.substr(12, 2);
    out.description = out.region + " v" + out.version + " (" + out.date + ")";
    return true;
}

std::vector<BiosInfo> scan_bios_dir(const std::string& dir) {
    std::vector<BiosInfo> out;
    for (auto& f : fs::list_files(dir)) {
        BiosInfo info;
        if (identify_bios(f, info)) out.push_back(info);
    }
    std::sort(out.begin(), out.end(), [](auto& a, auto& b) { return a.file_name < b.file_name; });
    return out;
}
