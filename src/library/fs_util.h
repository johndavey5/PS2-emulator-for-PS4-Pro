#pragma once
#include <string>
#include <vector>

namespace fs {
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
