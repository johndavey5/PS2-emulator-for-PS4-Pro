// Headless front end: lists detected BIOS/games, downloads covers, and can boot a BIOS.
#include "library/game_library.h"
#include "common/log.h"
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

int main(int argc, char** argv) {
    std::string root = argc > 1 ? argv[1] : "ps2emu_data";
    GameLibrary lib(AppPaths::from_root(root));
    lib.load_title_db();
    lib.rescan();
    std::printf("BIOS files in %s:\n", lib.paths().bios.c_str());
    for (auto& b : lib.bios()) std::printf("  %-30s %s\n", b.file_name.c_str(), b.description.c_str());
    std::printf("Games in %s:\n", lib.paths().isos.c_str());
    for (auto* g : lib.games())
        std::printf("  %-12s %-40s %s\n", g->serial.c_str(), g->title.c_str(), g->file_name.c_str());
    // Wait for cover downloads.
    for (int i = 0; i < 300; i++) {
        bool busy = false;
        for (auto* g : lib.games()) busy |= g->cover_state == CoverState::Downloading;
        if (!busy) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    for (auto* g : lib.games())
        std::printf("  cover %-12s %s\n", g->serial.c_str(),
                    g->cover_state == CoverState::Ready ? "ready" : "missing");
    return 0;
}
