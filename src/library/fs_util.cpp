#include "fs_util.h"
#include <dirent.h>
#include <sys/stat.h>
#include <cstdio>
#include <cctype>
#include <algorithm>

namespace fs {
std::vector<std::string> list_files(const std::string& dir) {
    std::vector<std::string> out;
    DIR* d = opendir(dir.c_str());
    if (!d) return out;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] == '.') continue;
        std::string p = join(dir, e->d_name);
        struct stat st;
        if (stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode)) out.push_back(p);
    }
    closedir(d);
    std::sort(out.begin(), out.end());
    return out;
}
bool exists(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}
bool make_dirs(const std::string& path) {
    std::string cur;
    for (size_t i = 0; i <= path.size(); i++) {
        if (i == path.size() || path[i] == '/') {
            if (!cur.empty() && !exists(cur)) mkdir(cur.c_str(), 0777);
        }
        if (i < path.size()) cur += path[i];
    }
    return exists(path);
}
std::string filename(const std::string& path) {
    auto p = path.find_last_of('/');
    return p == std::string::npos ? path : path.substr(p + 1);
}
std::string stem(const std::string& path) {
    std::string f = filename(path);
    auto p = f.find_last_of('.');
    return p == std::string::npos ? f : f.substr(0, p);
}
std::string extension_lower(const std::string& path) {
    std::string f = filename(path);
    auto p = f.find_last_of('.');
    if (p == std::string::npos) return "";
    std::string e = f.substr(p + 1);
    for (auto& c : e) c = (char)std::tolower((unsigned char)c);
    return e;
}
std::string join(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    return a.back() == '/' ? a + b : a + "/" + b;
}
bool write_file(const std::string& path, const void* data, size_t size) {
    std::string tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    bool ok = std::fwrite(data, 1, size, f) == size;
    std::fclose(f);
    if (!ok || std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}
bool read_file(const std::string& path, std::vector<unsigned char>& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    out.resize(n > 0 ? n : 0);
    bool ok = n <= 0 || std::fread(out.data(), 1, n, f) == (size_t)n;
    std::fclose(f);
    return ok;
}
}
