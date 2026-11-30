#pragma once
#include "common/types.h"
#include <string>
#include <vector>

struct BiosInfo {
    std::string path;
    std::string file_name;
    std::string version;     // e.g. "2.00"
    std::string region;      // "Japan", "USA", "Europe", ...
    std::string date;        // YYYY-MM-DD
    std::string description; // human readable summary
};

// A PS2 BIOS is a 4 MiB ROM whose ROMDIR starts with a "RESET" entry and
// contains a ROMVER file such as "0200A20020207".
bool identify_bios(const std::string& path, BiosInfo& out);
std::vector<BiosInfo> scan_bios_dir(const std::string& dir);
bool load_bios(const std::string& path, std::vector<u8>& rom);
