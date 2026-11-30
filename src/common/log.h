#pragma once
#include <cstdio>
#include <cstdarg>

namespace plog {
enum class Level { Debug, Info, Warn, Error };
void set_level(Level l);
void write(Level l, const char* tag, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
}

#define LOGD(tag, ...) ::plog::write(::plog::Level::Debug, tag, __VA_ARGS__)
#define LOGI(tag, ...) ::plog::write(::plog::Level::Info, tag, __VA_ARGS__)
#define LOGW(tag, ...) ::plog::write(::plog::Level::Warn, tag, __VA_ARGS__)
#define LOGE(tag, ...) ::plog::write(::plog::Level::Error, tag, __VA_ARGS__)
