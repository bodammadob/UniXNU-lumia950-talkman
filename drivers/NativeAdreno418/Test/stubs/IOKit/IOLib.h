// Host-test stubs for the IOKit surface RpmWire.cpp uses. Only ever included
// by the host test through -I Test/stubs; the kernel build takes the real
// headers. IOLog records into a global buffer the test asserts against.
#pragma once
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

inline std::string &g_testLog()
{
    static std::string log;
    return log;
}

inline void IOLog(const char *format, ...) __attribute__((format(printf, 1, 2)));
inline void IOLog(const char *format, ...)
{
    char line[512];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    g_testLog() += line;
}

inline void IODelay(unsigned) {}
inline void IOSleep(unsigned) {}

#define kIODirectionInOut 3u
#define kIOMapInhibitCache 8u
#define kIOMemoryMapperNone 0u
