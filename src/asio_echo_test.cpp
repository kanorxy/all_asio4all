// asio_echo_test.cpp - measures the delay between what the driver plays and what
// it captures, using a NOISE signal.
//
// Why noise and not a tone: a 1 kHz tone correlates with itself at every 1 ms
// shift, so the correlation curve is a comb of peaks and any peak-counting logic
// reports "multiple copies" for a perfectly clean path. White noise has a single
// sharp autocorrelation peak, so the measured lag is unambiguous.
//
// The number this prints is the real input-to-output delay. A host that monitors
// its input will play the captured copy that many milliseconds after the
// original, which is exactly the "doubled" sound users report.
//
// Usage: asio_echo_test <dll> [seconds] [driver-rate]
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <vector>
#include <atomic>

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
static double g_rate = 48000.0;

static std::vector<float> g_in;
static std::atomic<bool> g_run{false};
static long long g_pos = 0;
static std::atomic<long> g_cb{0};

// Deterministic noise so the exact same signal can be regenerated for
// correlation. xorshift32: fast, no library, identical on every run.
static unsigned g_seed = 0x12345678u;
static float nextNoise() {
    g_seed ^= g_seed << 13; g_seed ^= g_seed >> 17; g_seed ^= g_seed << 5;
    return (static_cast<float>(g_seed) / 2147483648.0f) - 1.0f;
}

static void fillOut(long index) {
    for (long i = 0; i < g_nbufs; ++i) {
        if (g_bufs[i].isInput) continue;
        float* p = static_cast<float*>(g_bufs[i].buffers[index]);
        if (!p) continue;
        for (long f = 0; f < g_bufSize; ++f) p[f] = 0.35f * nextNoise();
    }
    g_pos += g_bufSize;
}

static void captureIn(long index) {
    if (!g_run.load()) return;
    for (long i = 0; i < g_nbufs; ++i) {
        if (!g_bufs[i].isInput) continue;
        const float* p = static_cast<const float*>(g_bufs[i].buffers[index]);
        if (!p) continue;
        if (i == 0) for (long f = 0; f < g_bufSize; ++f) g_in.push_back(p[f]);
    }
}

static void cbSwitch(long index, ASIOBool) { fillOut(index); captureIn(index); g_cb.fetch_add(1); }
static void cbRate(ASIOSampleRate) {}
static long cbMsg(long sel, long, void*, double*) { return (sel == 7 || sel == 1) ? 1 : 0; }
static ASIOTime* cbTime(ASIOTime* t, long index, ASIOBool) {
    fillOut(index); captureIn(index); g_cb.fetch_add(1); return t;
}

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: asio_echo_test <dll> [seconds] [driver-rate]\n"); return 2; }
    const double seconds = (argc > 2) ? atof(argv[2]) : 4.0;
    const double driverRate = (argc > 3) ? atof(argv[3]) : 0.0;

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
    auto pLat     = (ASIOError(*)(long*, long*))GetProcAddress(h, "ASIOGetLatencies");

    struct DI { long a, d; char name[32]; char err[124]; void* sys; } info;
    std::memset(&info, 0, sizeof(info));
    if (!pInit(&info)) { std::printf("ASIOInit failed\n"); return 1; }

    long nin = 0, nout = 0;
    pCh(&nin, &nout);
    long mn, mx, pref, gran;
    pBuf(&mn, &mx, &pref, &gran);
    g_bufSize = pref;
    g_rate = driverRate > 0.0 ? driverRate : 48000.0;
    pRate(g_rate);

    std::printf("driver : %s   %ld in / %ld out   buffer %ld   rate %.0f\n",
                info.name, nin, nout, g_bufSize, g_rate);

    if (nin < 1) { std::printf("FAIL: no inputs, cannot measure\n"); return 1; }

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

    // Latency as the HOST sees it, after start() - this is what a DAW uses to
    // line up a recorded track.
    long latIn = 0, latOut = 0;
    pLat(&latIn, &latOut);
    std::printf("host-reported latency: in %ld, out %ld samples (%.1f / %.1f ms)\n",
                latIn, latOut, 1000.0 * latIn / g_rate, 1000.0 * latOut / g_rate);

    g_run.store(true);
    Sleep(static_cast<DWORD>(seconds * 1000));
    g_run.store(false);

    pStop(); pDispose(); pExit(); FreeLibrary(h);

    const size_t total = g_in.size();
    std::printf("captured %zu input frames (%.2f s)\n", total, total / g_rate);
    if (total < 8000) { std::printf("FAIL: too little input\n"); return 1; }

    // Regenerate the identical noise stream the driver was fed.
    g_seed = 0x12345678u;
    std::vector<float> out(total, 0.0f);
    for (size_t i = 0; i < total; ++i) out[i] = 0.35f * nextNoise();

    double sumsq = 0;
    for (float v : g_in) sumsq += double(v) * v;
    const double inRms = std::sqrt(sumsq / total);
    auto db = [](double x) { return x > 0 ? 20.0 * std::log10(x) : -999.0; };
    std::printf("input RMS %.6f (%.1f dBFS)\n", inRms, db(inRms));

    if (db(inRms) < -60.0) {
        std::printf("\nVERDICT: input is SILENT - nothing comes back through the driver\n");
        CoUninitialize();
        return 0;
    }

    const size_t maxLag = static_cast<size_t>(g_rate * 0.4);
    const size_t start = static_cast<size_t>(g_rate * 0.5);
    if (total < start + maxLag + 4000) { std::printf("FAIL: not enough data\n"); return 1; }
    const size_t len = total - start - maxLag;

    double best = -1e30;
    size_t bestLag = 0;
    std::vector<double> curve(maxLag, 0.0);
    for (size_t lag = 0; lag < maxLag; ++lag) {
        double dot = 0, eo = 0, ei = 0;
        for (size_t i = 0; i < len; i += 2) {
            const double a = out[start + i];
            const double b = g_in[start + i + lag];
            dot += a * b; eo += a * a; ei += b * b;
        }
        const double denom = std::sqrt(eo * ei);
        const double c = denom > 0 ? dot / denom : 0.0;
        curve[lag] = c;
        if (c > best) { best = c; bestLag = lag; }
    }

    const double lagMs = 1000.0 * double(bestLag) / g_rate;

    // With noise, a clean path gives ONE peak near 1.0. Count peaks that are
    // both strong and clearly separated from the main one.
    int extra = 0;
    for (size_t lag = 0; lag < maxLag; ++lag) {
        if (lag + 200 > bestLag && lag < bestLag + 200) continue;
        if (curve[lag] > 0.5) ++extra;
    }

    std::printf("best correlation %.3f at lag %zu samples = %.1f ms\n", best, bestLag, lagMs);
    std::printf("other strong peaks: %d\n", extra);

    std::printf("\n");
    if (best < 0.5) {
        std::printf("VERDICT: no clear copy - input is not carrying the output\n");
    } else if (extra > 0) {
        std::printf("VERDICT: MULTIPLE COPIES (%d extra peaks) - real feedback\n", extra);
    } else {
        std::printf("VERDICT: exactly ONE copy, delayed %.1f ms\n", lagMs);
        std::printf("         Monitoring this input plays the original plus that delay.\n");
    }

    CoUninitialize();
    return 0;
}
