// settings_watch_test.cpp - does the driver tell the host about a settings
// change it did not make itself?
//
// This stands in for a DAW: it loads the driver, starts it, then changes
// RecordOffsetMs in HKCU the way the tray app does (a different process, no
// channel to the driver) and checks two things:
//   1. the host receives kAsioLatenciesChanged
//   2. ASIOGetLatencies() reports the new value without a stop/start cycle
//
// Build (same toolchain as build.ps1):
//   g++ -std=c++17 -O2 -o settings_watch_test.exe src\settings_watch_test.cpp
//
// Run:
//   settings_watch_test.exe new_ASIO64.dll
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>

using ASIOBool = long;
using ASIOError = long;
using ASIOSampleRate = double;

struct ASIOBufferInfo {
    ASIOBool isInput;
    long channelNum;
    void* buffers[2];
};

struct ASIOTime;
using ASIOTimeStamp = long long;
using ASIOSamples = long long;

struct ASIOCallbacks {
    void (*bufferSwitch)(long, ASIOBool);
    void (*sampleRateDidChange)(ASIOSampleRate);
    long (*asioMessage)(long, long, void*, double*);
    ASIOTime* (*bufferSwitchTimeInfo)(ASIOTime*, long, ASIOBool);
};

enum {
    kAsioSelectorSupported = 1,
    kAsioResetRequest = 3,
    kAsioLatenciesChanged = 6,
};

static volatile long g_latencyEvents = 0;
static volatile long g_resetEvents = 0;
static volatile long g_switches = 0;

// Set by the reentrant mode: the host reloads the driver from inside the
// asioMessage callback, which is what a DAW does on kAsioResetRequest. If the
// driver held its callback lock across asioMessage(), this re-entry would
// deadlock on that same lock.
static volatile long g_reentered = 0;
static void (*g_stop)() = nullptr;
static long (*g_dispose)() = nullptr;
static long (*g_create)(ASIOBufferInfo*, long, long, ASIOCallbacks*) = nullptr;
static long (*g_start)() = nullptr;
static ASIOBufferInfo* g_bi = nullptr;
static long g_nbi = 0;
static long g_bufSize = 0;
static ASIOCallbacks* g_cb = nullptr;

static void cbSwitch(long, ASIOBool) { ++g_switches; }
static void cbRate(ASIOSampleRate) {}
static ASIOTime* cbTime(ASIOTime*, long, ASIOBool) { return nullptr; }

static long cbMsg(long selector, long value, void*, double*) {
    switch (selector) {
    case kAsioSelectorSupported:
        // Claim support for the two selectors under test.
        return (value == kAsioResetRequest || value == kAsioLatenciesChanged) ? 1 : 0;
    case kAsioLatenciesChanged:
        ++g_latencyEvents;
        std::printf("  host: kAsioLatenciesChanged #%ld\n", g_latencyEvents);
        return 0;
    case kAsioResetRequest:
        ++g_resetEvents;
        std::printf("  host: kAsioResetRequest #%ld\n", g_resetEvents);
        if (g_stop && g_dispose && g_create && g_start && g_bi && g_cb) {
            // Reload the driver from inside the callback, exactly as a host
            // would. This must not deadlock.
            std::printf("  host: reloading the driver from inside the callback...\n");
            g_stop();
            g_dispose();
            g_create(g_bi, g_nbi, g_bufSize, g_cb);
            g_start();
            ++g_reentered;
            std::printf("  host: reloaded, no deadlock\n");
        }
        return 0;
    default:
        return 0;
    }
}

static bool setOffset(int ms) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"SOFTWARE\\new_ASIO", 0, nullptr, 0,
                        KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    const DWORD v = static_cast<DWORD>(ms);
    const LONG r = RegSetValueExW(key, L"RecordOffsetMs", 0, REG_DWORD,
                                  reinterpret_cast<const BYTE*>(&v), sizeof(v));
    RegCloseKey(key);
    return r == ERROR_SUCCESS;
}

static bool setLoopback(int on) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"SOFTWARE\\new_ASIO", 0, nullptr, 0,
                        KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    const DWORD v = static_cast<DWORD>(on);
    const LONG r = RegSetValueExW(key, L"CaptureLoopback", 0, REG_DWORD,
                                  reinterpret_cast<const BYTE*>(&v), sizeof(v));
    RegCloseKey(key);
    return r == ERROR_SUCCESS;
}

static int getLoopback() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"SOFTWARE\\new_ASIO", 0, KEY_READ, &key)
        != ERROR_SUCCESS)
        return 0;
    DWORD v = 0, size = sizeof(v), type = 0;
    RegQueryValueExW(key, L"CaptureLoopback", nullptr, &type,
                     reinterpret_cast<LPBYTE>(&v), &size);
    RegCloseKey(key);
    return static_cast<int>(v);
}

static int getOffset() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"SOFTWARE\\new_ASIO", 0, KEY_READ, &key)
        != ERROR_SUCCESS)
        return 0;
    DWORD v = 0, size = sizeof(v), type = 0;
    RegQueryValueExW(key, L"RecordOffsetMs", nullptr, &type,
                     reinterpret_cast<LPBYTE>(&v), &size);
    RegCloseKey(key);
    return static_cast<int>(v);
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: settings_watch_test <dll> [wait-seconds] [offset|engine]\n");
        return 2;
    }
    const int waitSec = (argc > 2) ? atoi(argv[2]) : 4;
    const bool engineMode = (argc > 3) && std::strcmp(argv[3], "engine") == 0;

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    HMODULE h = LoadLibraryA(argv[1]);
    if (!h) { std::printf("LoadLibrary err=%lu\n", GetLastError()); return 1; }

    auto pInit = (ASIOBool(*)(void*))GetProcAddress(h, "ASIOInit");
    auto pStart = (ASIOError(*)(void))GetProcAddress(h, "ASIOStart");
    auto pStop = (ASIOError(*)(void))GetProcAddress(h, "ASIOStop");
    auto pCh = (ASIOError(*)(long*, long*))GetProcAddress(h, "ASIOGetChannels");
    auto pBuf = (ASIOError(*)(long*, long*, long*, long*))GetProcAddress(h, "ASIOGetBufferSize");
    auto pCreate = (ASIOError(*)(ASIOBufferInfo*, long, long, ASIOCallbacks*))
        GetProcAddress(h, "ASIOCreateBuffers");
    auto pLat = (ASIOError(*)(long*, long*))GetProcAddress(h, "ASIOGetLatencies");
    if (!pInit || !pStart || !pCreate || !pLat) {
        std::printf("missing exports\n");
        return 1;
    }

    struct DI { long a, d; char name[32]; char err[124]; void* sys; } info;
    std::memset(&info, 0, sizeof(info));
    if (!pInit(&info)) { std::printf("ASIOInit failed\n"); return 1; }

    long nin = 0, nout = 0;
    pCh(&nin, &nout);
    long mn, mx, pref, gran;
    pBuf(&mn, &mx, &pref, &gran);

    static ASIOBufferInfo bi[8];
    std::memset(bi, 0, sizeof(bi));
    long n = 0;
    if (nin > 0) { bi[n].isInput = 1; bi[n].channelNum = 0; ++n; }
    for (long i = 0; i < nout && i < 2; ++i) { bi[n].isInput = 0; bi[n].channelNum = i; ++n; }

    ASIOCallbacks cb;
    cb.bufferSwitch = cbSwitch;
    cb.sampleRateDidChange = cbRate;
    cb.asioMessage = cbMsg;
    cb.bufferSwitchTimeInfo = cbTime;

    if (pCreate(bi, n, pref, &cb) != 0) { std::printf("CreateBuffers failed\n"); return 1; }
    if (pStart() != 0) { std::printf("Start failed (no audio device?)\n"); return 1; }

    long latIn = 0, latOut = 0;
    pLat(&latIn, &latOut);
    std::printf("started. latency in=%ld out=%ld  (offset %d ms, loopback %d)\n",
                latIn, latOut, getOffset(), getLoopback());

    if (engineMode) {
        // A device-level change: the host owns the buffer layout, so it has to
        // reload the driver. The driver should answer with kAsioResetRequest,
        // and the reload happens from inside that callback.
        g_stop = (void(*)())pStop;
        g_dispose = (long(*)())GetProcAddress(h, "ASIODisposeBuffers");
        g_create = pCreate;
        g_start = (long(*)())pStart;
        g_bi = bi;
        g_nbi = n;
        g_bufSize = pref;
        g_cb = &cb;

        const int newLoopback = getLoopback() ? 0 : 1;
        std::printf("writing CaptureLoopback=%d from outside the driver...\n", newLoopback);
        if (!setLoopback(newLoopback)) { std::printf("FAIL: cannot write HKCU\n"); return 1; }

        for (int i = 0; i < waitSec * 10; ++i) {
            Sleep(100);
            if (g_reentered > 0) break;
        }

        std::printf("\n--- result ---\n");
        std::printf("kAsioResetRequest received   : %ld\n", g_resetEvents);
        std::printf("kAsioLatenciesChanged        : %ld\n", g_latencyEvents);
        std::printf("driver reloaded from callback: %ld\n", g_reentered);

        pStop();
        FreeLibrary(h);

        const bool ok = g_resetEvents > 0 && g_reentered > 0;
        std::printf("\n%s\n", ok
            ? "PASS: host was asked to reload and did so without deadlock"
            : (g_resetEvents > 0 ? "FAIL: notified, but the reload deadlocked or failed"
                                 : "FAIL: host was never asked to reload"));
        return ok ? 0 : 1;
    }

    // Change the offset the way the tray app does: straight into HKCU, from
    // this process, with no call into the driver.
    const int newOffset = (getOffset() >= 0) ? -40 : 40;
    std::printf("writing RecordOffsetMs=%d from outside the driver...\n", newOffset);
    if (!setOffset(newOffset)) { std::printf("FAIL: cannot write HKCU\n"); return 1; }

    // The watcher polls every 500 ms; give it room.
    for (int i = 0; i < waitSec * 10; ++i) {
        Sleep(100);
        if (g_latencyEvents > 0) break;
    }

    long latIn2 = 0, latOut2 = 0;
    pLat(&latIn2, &latOut2);

    std::printf("\n--- result ---\n");
    std::printf("kAsioLatenciesChanged received : %ld\n", g_latencyEvents);
    std::printf("latency before                 : in=%ld out=%ld\n", latIn, latOut);
    std::printf("latency after                  : in=%ld out=%ld\n", latIn2, latOut2);
    std::printf("buffer switches                : %ld\n", g_switches);

    pStop();
    FreeLibrary(h);

    const bool notified = g_latencyEvents > 0;
    const bool changed = (latIn2 != latIn);
    std::printf("\n%s\n", notified && changed
        ? "PASS: host was notified and sees the new latency"
        : (notified ? "PARTIAL: notified, but latency did not change"
                    : "FAIL: host was never notified"));
    return (notified && changed) ? 0 : 1;
}
