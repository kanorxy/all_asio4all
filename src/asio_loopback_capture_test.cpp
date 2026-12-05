// asio_loopback_capture_test.cpp - proves the driver's INPUT carries what the
// output endpoint is playing.
//
// The test plays a known 1 kHz tone straight into the default render endpoint
// (a plain WASAPI shared-mode render client, exactly like a browser does), then
// reads the ASIO input buffers and checks that the tone is there.
//
// This is the whole point of loopback capture: no microphone, no cable, no
// "Stereo Mix" device that may not exist. Whatever plays, gets recorded.
//
// Usage: asio_loopback_capture_test <dll> [seconds]
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <vector>
#include <string>
#include <atomic>
#include <thread>
#include <chrono>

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
struct ASIOChannelInfo { long channel; ASIOBool isInput; ASIOBool isActive; long channelGroup; long type; char name[32]; };
struct ASIOClockSource { long index, associatedChannel, associatedGroup; ASIOBool isCurrentSource; char name[32]; };
struct ASIOCallbacks {
    void (*bufferSwitch)(long, ASIOBool);
    void (*sampleRateDidChange)(ASIOSampleRate);
    long (*asioMessage)(long, long, void*, double*);
    ASIOTime* (*bufferSwitchTimeInfo)(ASIOTime*, long, ASIOBool);
};

static ASIOBufferInfo* g_bufs = nullptr;
static long g_nbufs = 0;
static long g_bufSize = 0;

// Captured ASIO input, channel 0 only: enough to prove the path carries audio.
static std::vector<float> g_captured;
static std::atomic<bool> g_recording{false};
static std::atomic<long> g_callbacks{0};

static void captureInput(long index) {
    if (!g_recording.load()) return;
    for (long i = 0; i < g_nbufs; ++i) {
        if (!g_bufs[i].isInput) continue;
        const float* p = static_cast<const float*>(g_bufs[i].buffers[index]);
        if (!p) continue;
        if (i == 0) {
            for (long f = 0; f < g_bufSize; ++f) g_captured.push_back(p[f]);
        }
    }
}

static void cbSwitch(long index, ASIOBool) { captureInput(index); g_callbacks.fetch_add(1); }
static void cbRate(ASIOSampleRate) {}
static long cbMsg(long sel, long, void*, double*) { return (sel == 7 || sel == 1) ? 1 : 0; }
static ASIOTime* cbTime(ASIOTime* t, long index, ASIOBool) {
    captureInput(index);
    g_callbacks.fetch_add(1);
    return t;
}

static std::string WideToUtf8(const wchar_t* w) {
    if (!w) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string s(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    return s;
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
    if (argc < 2) { std::printf("usage: asio_loopback_capture_test <dll> [seconds] [driver-rate]\n"); return 2; }
    const double seconds = (argc > 2) ? atof(argv[2]) : 3.0;
    // The driver rate can differ from the endpoint rate, which is the normal
    // case: a 44.1 kHz project on a 48 kHz endpoint. That path runs through the
    // resampler, so it has to be tested separately.
    const double driverRate = (argc > 3) ? atof(argv[3]) : 0.0;

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    // ---- 1. Open a render client on the default output and play a tone ----
    IMMDeviceEnumerator* en = nullptr;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                     __uuidof(IMMDeviceEnumerator), (void**)&en);
    IMMDevice* dev = nullptr;
    en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);

    IPropertyStore* props = nullptr;
    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props))) {
        PROPVARIANT v; PropVariantInit(&v);
        if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v))) {
            std::printf("render endpoint : %s\n", WideToUtf8(v.pwszVal).c_str());
            PropVariantClear(&v);
        }
        props->Release();
    }

    IAudioClient* rc = nullptr;
    dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&rc);
    WAVEFORMATEX* rf = nullptr;
    rc->GetMixFormat(&rf);
    std::printf("render format   : %u ch %lu Hz %u bits\n",
                rf->nChannels, rf->nSamplesPerSec, rf->wBitsPerSample);

    HRESULT hr = rc->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 10000000, 0, rf, nullptr);
    if (FAILED(hr)) { std::printf("render Initialize 0x%08lX\n", hr); return 1; }
    IAudioRenderClient* rnd = nullptr;
    rc->GetService(__uuidof(IAudioRenderClient), (void**)&rnd);
    UINT32 rbuf = 0;
    rc->GetBufferSize(&rbuf);

    const double tone = 1000.0;
    const double rate = double(rf->nSamplesPerSec);
    const int rch = rf->nChannels;
    const bool rfloat = (rf->wBitsPerSample == 32);

    // ---- 2. Load the driver and start it ----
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
    std::printf("driver          : %s\n", info.name);

    long nin = 0, nout = 0;
    pCh(&nin, &nout);
    long mn, mx, pref, gran;
    pBuf(&mn, &mx, &pref, &gran);
    g_bufSize = pref;
    // The ASIO side runs at driverRate when given, so the driver resamples
    // between the endpoint rate and the project rate.
    const double asioRate = driverRate > 0.0 ? driverRate : rate;
    pRate(asioRate);
    std::printf("driver channels : %ld in, %ld out; buffer %ld\n", nin, nout, g_bufSize);
    std::printf("asio rate       : %.0f Hz (endpoint %.0f Hz)\n", asioRate, rate);

    if (nin < 1) {
        std::printf("\nFAIL: driver reports no inputs, nothing to capture into\n");
        return 1;
    }

    // Ask for 1 input + 2 outputs, like a DAW recording a stereo track.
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
    if (pStart() != 0) {
        std::printf("Start failed\n");
        return 1;
    }

    // ---- 3. Play the tone and record the ASIO input at the same time ----
    rc->Start();
    g_recording.store(true);

    const DWORD deadline = GetTickCount() + static_cast<DWORD>(seconds * 1000);
    long long frame = 0;
    std::vector<BYTE> scratch(rbuf * rch * 4);

    while (GetTickCount() < deadline) {
        UINT32 padding = 0;
        if (FAILED(rc->GetCurrentPadding(&padding))) break;
        const UINT32 avail = rbuf - padding;
        if (avail == 0) { Sleep(2); continue; }

        BYTE* data = nullptr;
        if (FAILED(rnd->GetBuffer(avail, &data))) break;

        if (rfloat) {
            float* p = reinterpret_cast<float*>(data);
            for (UINT32 f = 0; f < avail; ++f) {
                const float v = static_cast<float>(0.5 * std::sin(2.0 * M_PI * tone *
                                                                  double(frame + f) / rate));
                for (int c = 0; c < rch; ++c) p[f * rch + c] = v;
            }
        } else {
            short* p = reinterpret_cast<short*>(data);
            for (UINT32 f = 0; f < avail; ++f) {
                const short v = static_cast<short>(0.5 * 32767.0 *
                                                   std::sin(2.0 * M_PI * tone *
                                                            double(frame + f) / rate));
                for (int c = 0; c < rch; ++c) p[f * rch + c] = v;
            }
        }
        frame += avail;
        rnd->ReleaseBuffer(avail, 0);
        Sleep(4);
    }

    g_recording.store(false);
    rc->Stop();

    pStop();
    pDispose();
    pExit();
    FreeLibrary(h);

    // ---- 4. Analyse what came back on the ASIO input ----
    const size_t total = g_captured.size();
    std::printf("\nASIO callbacks  : %ld\n", g_callbacks.load());
    std::printf("input frames    : %zu (%.2f s at %.0f Hz)\n",
                total, total / asioRate, asioRate);

    if (total < 2000) {
        std::printf("\nFAIL: not enough input data captured\n");
        return 1;
    }

    // Skip the first 400 ms: driver start, ring preroll, endpoint latency.
    const size_t skip = static_cast<size_t>(asioRate * 0.4);
    if (total <= skip + 1000) { std::printf("FAIL: too little data after preroll\n"); return 1; }
    std::vector<float> tail(g_captured.begin() + skip, g_captured.end());

    double sumsq = 0, peak = 0;
    for (float v : tail) { sumsq += double(v) * v; if (std::fabs(v) > peak) peak = std::fabs(v); }
    const double rms = std::sqrt(sumsq / tail.size());

    const double fund = goertzel(tail, tone, asioRate);
    const double fundRms = fund * std::sqrt(2.0);

    auto db = [](double x) { return x > 0 ? 20.0 * std::log10(x) : -999.0; };

    std::printf("input RMS       %.6f  (%.1f dBFS)\n", rms, db(rms));
    std::printf("input peak      %.6f  (%.1f dBFS)\n", peak, db(peak));
    std::printf("1 kHz component %.6f  (%.1f dBFS)\n", fundRms, db(fundRms));
    std::printf("tone-to-total   %.1f dB\n", db(fundRms / (rms > 0 ? rms : 1e-12)));

    // The played tone is 0.5 amplitude -> RMS 0.354. Loopback should reproduce
    // it within a couple of dB; anything near silence means the tap is not
    // carrying the stream.
    const double expected = 0.5 / std::sqrt(2.0);
    const double ratioDb = db(rms / expected);

    std::printf("\nexpected input RMS %.4f (0.5 amplitude sine)\n", expected);
    std::printf("level error        %.1f dB\n", ratioDb);

    bool ok = false;
    if (db(rms) < -60.0) {
        std::printf("\nVERDICT: FAIL - input is silent, loopback is not carrying audio\n");
    } else if (fundRms < 0.05) {
        std::printf("\nVERDICT: FAIL - input has energy but no 1 kHz tone\n");
    } else if (std::fabs(ratioDb) > 6.0) {
        std::printf("\nVERDICT: PARTIAL - tone present but level is off by %.1f dB\n", ratioDb);
        ok = true;
    } else {
        std::printf("\nVERDICT: PASS - ASIO input carries the played tone\n");
        ok = true;
    }

    rnd->Release(); rc->Release(); CoTaskMemFree(rf);
    dev->Release(); en->Release();
    CoUninitialize();
    return ok ? 0 : 1;
}
