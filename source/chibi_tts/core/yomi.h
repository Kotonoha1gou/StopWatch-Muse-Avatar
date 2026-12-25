#pragma once
#include <cstdint>
namespace chibi::yomi {
struct Reading {
    char phones[200]{};
    char tokens[512]{};
    int64_t us = 0;
};
using ReadAt = bool (*)(int offset, void *dst, int bytes);
#ifdef CHIBI_MAPPED
bool initMapped(const int8_t *data, int bytes);
#else
bool init(ReadAt read);
#endif
bool read(const char *utf8, Reading &out, bool compactReading = false);
} // namespace chibi::yomi
