// asio_capture_only_test.cpp - records the ASIO input and reports what is in it,
// WITHOUT playing anything itself.
//
// Used to prove the browser path: a page plays a tone, this tool only listens on
// the driver's inputs. If the tone shows up here, "record what the browser is
// playing" works end to end.
//
// Usage: asio_capture_only_test <dll> [seconds] [driver-rate] [freq]
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <vector>
#include <string>
#include <atomic>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef long ASIOBool;
typedef unsigned long ASIOError;
typedef double ASIOSampleRate;
struct ASIOSamples { unsigned long hi, lo; };
struct ASIOTimeStamp { unsigned long hi, lo; };
struct ASIOTimeCode { double speed; ASIOSamples timeCodeSamples; unsigned long flags; char future[64]; };
struct AsioTimeInfo {
    double speed; ASIOTimeStamp systemTime; ASIOSamples samplePosition;
    double sampleRate; unsigned long flags; char reserved;
};
struct ASIOTime { long reserved[4]; AsioTimeInfo timeInfo; ASIOTimeCode timeCode; };
struct ASIOBufferInfo { ASIOBool isInput; long channelNum; void* buffers[2]; };
struct ASIOCallbacks {
    void (*bufferSwitch)(long, ASIOBool);
    void (*sampleRateDidChange)(ASIOSampleRate);
    long (*asioMessage)(long, long, void*, double*);
    ASIOTime* (*bufferSwitchTimeInfo)(ASIOTime*, long, ASIOBool);
};

static ASIOBufferInfo* g_bufs = nullptr;
static long g_nbufs = 0;
static long g_bufSize = 0;
static std::vector<float> g_captured;
static std::atomic<bool> g_recording{false};
static std::atomic<long> g_callbacks{0};

static void captureInput(long index) {
    if (!g_recording.load()) return;
    for (long i = 0; i < g_nbufs; ++i) {
        if (!g_bufs[i].isInput) continue;
        const float* p = static_cast<const float*>(g_bufs[i].buffers[index]);
        if (!p) continue;
        if (i == 0) for (long f = 0; f < g_bufSize; ++f) g_captured.push_back(p[f]);
    }
}

static void cbSwitch(long index, ASIOBool) { captureInput(index); g_callbacks.fetch_add(1); }
static void cbRate(ASIOSampleRate) {}
static long cbMsg(long sel, long, void*, double*) { return (sel == 7 || sel == 1) ? 1 : 0; }
static ASIOTime* cbTime(ASIOTime* t, long index, ASIOBool) {
    captureInput(index); g_callbacks.fetch_add(1); return t;
}

static double goertzel(const std::vector<float>& x, double freq, double rate) {
    const size_t n = x.size();
    if (n == 0) return 0.0;
    const double w = 2.0 * M_PI * freq / rate;
    const double cw = std::cos(w), sw = std::sin(w);
    double s0 = 0, s1 = 0, s2 = 0;
    for (size_t i = 0; i < n; ++i) { s0 = x[i] + 2.0 * cw * s1 - s2; s2 = s1; s1 = s0; }
    const double re = s1 - s2 * cw, im = s2 * sw;
    return std::sqrt(re * re + im * im) / n;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: asio_capture_only_test <dll> [seconds] [driver-rate] [freq]\n");
        return 2;
    }
    const double seconds = (argc > 2) ? atof(argv[2]) : 3.0;
    const double driverRate = (argc > 3) ? atof(argv[3]) : 0.0;
    const double tone = (argc > 4) ? atof(argv[4]) : 1000.0;

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    HMODULE h = LoadLibraryA(argv[1]);
    if (!h) { std::printf("LoadLibrary err=%lu\n", GetLastError()); return 1; }

    auto pInit    = (ASIOBool(*)(void*))GetProcAddress(h, "ASIOInit");
    auto pExit    = (void(*)(void))GetProcAddress(h, "ASIOExit");
    auto pStart   = (ASIOError(*)(void))GetProcAddress(h, "ASIOStart");
    auto pStop    = (ASIOError(*)(void))GetProcAddress(h, "ASIOStop");
    auto pCh      = (ASIOError(*)(long*, long*))GetProcAddress(h, "ASIOGetChannels");
    auto pBuf     = (ASIOError(*)(long*, long*, long*, long*))GetProcAddress(h, "ASIOGetBufferSize");
    auto pRate    = (ASIOError(*)(ASIOSampleRate))GetProcAddress(h, "ASIOSetSampleRate");
    auto pCreate  = (ASIOError(*)(ASIOBufferInfo*, long, long, ASIOCallbacks*))GetProcAddress(h, "ASIOCreateBuffers");
    auto pDispose = (ASIOError(*)(void))GetProcAddress(h, "ASIODisposeBuffers");

    struct DI { long a, d; char name[32]; char err[124]; void* sys; } info;
    std::memset(&info, 0, sizeof(info));
    if (!pInit(&info)) { std::printf("ASIOInit failed\n"); return 1; }

    long nin = 0, nout = 0;
    pCh(&nin, &nout);
    long mn, mx, pref, gran;
    pBuf(&mn, &mx, &pref, &gran);
    g_bufSize = pref;

    const double asioRate = driverRate > 0.0 ? driverRate : 48000.0;
    pRate(asioRate);
    std::printf("driver : %s   %ld in / %ld out   buffer %ld   rate %.0f\n",
                info.name, nin, nout, g_bufSize, asioRate);

    if (nin < 1) { std::printf("FAIL: no inputs\n"); return 1; }

    static ASIOBufferInfo bi[8];
    std::memset(bi, 0, sizeof(bi));
    long n = 0;
    bi[n].isInput = 1; bi[n].channelNum = 0; ++n;
    for (long i = 0; i < nout && i < 2; ++i) { bi[n].isInput = 0; bi[n].channelNum = i; ++n; }
    g_bufs = bi; g_nbufs = n;

    ASIOCallbacks cb;
    cb.bufferSwitch = cbSwitch;
    cb.sampleRateDidChange = cbRate;
    cb.asioMessage = cbMsg;
    cb.bufferSwitchTimeInfo = cbTime;

    if (pCreate(bi, n, g_bufSize, &cb) != 0) { std::printf("CreateBuffers failed\n"); return 1; }
    if (pStart() != 0) { std::printf("Start failed\n"); return 1; }

    g_recording.store(true);
    Sleep(static_cast<DWORD>(seconds * 1000));
    g_recording.store(false);

    pStop();
    pDispose();
    pExit();
    FreeLibrary(h);

    const size_t total = g_captured.size();
    std::printf("callbacks %ld, frames %zu (%.2f s)\n",
                g_callbacks.load(), total, total / asioRate);
    if (total < 2000) { std::printf("FAIL: too little data\n"); return 1; }

    const size_t skip = static_cast<size_t>(asioRate * 0.4);
    if (total <= skip + 1000) { std::printf("FAIL: too little after preroll\n"); return 1; }
    std::vector<float> tail(g_captured.begin() + skip, g_captured.end());

    double sumsq = 0, peak = 0;
    for (float v : tail) { sumsq += double(v) * v; if (std::fabs(v) > peak) peak = std::fabs(v); }
    const double rms = std::sqrt(sumsq / tail.size());
    const double fund = goertzel(tail, tone, asioRate) * std::sqrt(2.0);

    auto db = [](double x) { return x > 0 ? 20.0 * std::log10(x) : -999.0; };

    std::printf("RMS        %.6f (%.1f dBFS)\n", rms, db(rms));
    std::printf("peak       %.6f (%.1f dBFS)\n", peak, db(peak));
    std::printf("%.0f Hz     %.6f (%.1f dBFS)\n", tone, fund, db(fund));
    std::printf("tone/total %.1f dB\n", db(fund / (rms > 0 ? rms : 1e-12)));

    if (db(rms) < -60.0) {
        std::printf("\nVERDICT: SILENT - nothing reached the inputs\n");
        CoUninitialize();
        return 1;
    }
    if (fund < 0.02) {
        std::printf("\nVERDICT: audio present but no %.0f Hz tone (something else is playing)\n", tone);
        CoUninitialize();
        return 1;
    }
    std::printf("\nVERDICT: PASS - the %.0f Hz tone reached the ASIO input\n", tone);
    CoUninitialize();
    return 0;
}
