#pragma once
#include <string>
#include <vector>

namespace fs {
struct DirEntry {
    std::string name;
    std::string path;
    bool is_dir = false;
    unsigned long long size = 0;
};
// Directory listing: folders first, then files, each sorted case-insensitively. Hidden entries skipped.
std::vector<DirEntry> list_dir(const std::string& dir);
bool is_dir(const std::string& path);
unsigned long long file_size(const std::string& path);
// Free bytes on the file system holding 'path' (0 if unknown).
unsigned long long free_space(const std::string& path);
std::string parent(const std::string& path);
std::string human_size(unsigned long long bytes);
std::vector<std::string> list_files(const std::string& dir);  // full paths, non-recursive
bool exists(const std::string& path);
bool make_dirs(const std::string& path);
std::string filename(const std::string& path);
std::string stem(const std::string& path);
std::string extension_lower(const std::string& path);
std::string join(const std::string& a, const std::string& b);
bool write_file(const std::string& path, const void* data, size_t size);
bool read_file(const std::string& path, std::vector<unsigned char>& out);
}
