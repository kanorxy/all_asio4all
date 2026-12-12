// AsioDebug.h - opt-in call tracing for diagnosing host behaviour.
//
// Compiled in only when ASIO_DEBUG_LOG is defined, so the shipped DLL stays
// free of file I/O. Every ASIO entry point writes one line; the log is opened
// append-only and flushed per line so it survives a host crash.
#pragma once

#ifdef ASIO_DEBUG_LOG

#include <windows.h>
#include <cstdio>
#include <cstdarg>

namespace new_asio {
namespace dbg {

inline const char* LogPath() {
    static char path[MAX_PATH] = {0};
    if (path[0] == 0) {
        char base[MAX_PATH] = {0};
        DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", base, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            std::snprintf(path, MAX_PATH, "%s\\new_ASIO\\debug.log", base);
            char dir[MAX_PATH] = {0};
            std::snprintf(dir, MAX_PATH, "%s\\new_ASIO", base);
            CreateDirectoryA(dir, nullptr);
        } else {
            std::snprintf(path, MAX_PATH, "C:\\Users\\Public\\new_asio_debug.log");
        }
    }
    return path;
}

inline void Log(const char* fmt, ...) {
    FILE* f = std::fopen(LogPath(), "a");
    if (!f) return;

    SYSTEMTIME st;
    GetLocalTime(&st);
    std::fprintf(f, "%02d:%02d:%02d.%03d ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);

    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(f, fmt, ap);
    va_end(ap);

    std::fprintf(f, "\n");
    std::fclose(f);
}

} // namespace dbg
} // namespace new_asio

#define ASIO_LOG(...) ::new_asio::dbg::Log(__VA_ARGS__)

#else

#define ASIO_LOG(...) ((void)0)

#endif
// hook smoke test
