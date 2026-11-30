#include "log.h"

namespace plog {
static Level g_level = Level::Info;
void set_level(Level l) { g_level = l; }
void write(Level l, const char* tag, const char* fmt, ...) {
    if (l < g_level) return;
    static const char* names[] = {"D", "I", "W", "E"};
    std::fprintf(stderr, "[%s][%s] ", names[(int)l], tag);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
}
}
