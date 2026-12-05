// loopback_gain_test.cpp - plays a known tone through a plain WASAPI render
// client and captures it with a plain WASAPI loopback client. NO ASIO driver is
// involved.
//
// Purpose: if this also reports a level well above the played amplitude, the
// gain is added by the endpoint or the OS, not by the driver. That distinction
// decides where the fix belongs.
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <cstdio>
#include <cmath>
#include <vector>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

int main() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    IMMDeviceEnumerator* en = nullptr;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                     __uuidof(IMMDeviceEnumerator), (void**)&en);
    IMMDevice* dev = nullptr;
    en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);

    // ---- render client ----
    IAudioClient* rc = nullptr;
    dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&rc);
    WAVEFORMATEX* fmt = nullptr;
    rc->GetMixFormat(&fmt);
    std::printf("endpoint: %u ch, %lu Hz, %u bits\n",
                fmt->nChannels, fmt->nSamplesPerSec, fmt->wBitsPerSample);

    HRESULT hr = rc->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 10000000, 0, fmt, nullptr);
    if (FAILED(hr)) { std::printf("render init 0x%08lX\n", hr); return 1; }
    IAudioRenderClient* rnd = nullptr;
    rc->GetService(__uuidof(IAudioRenderClient), (void**)&rnd);
    UINT32 rbuf = 0;
    rc->GetBufferSize(&rbuf);

    // ---- loopback client on the same endpoint ----
    IAudioClient* lc = nullptr;
    dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&lc);
    WAVEFORMATEX* lf = nullptr;
    lc->GetMixFormat(&lf);
    hr = lc->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK,
                        10000000, 0, lf, nullptr);
    if (FAILED(hr)) { std::printf("loopback init 0x%08lX\n", hr); return 1; }
    IAudioCaptureClient* cap = nullptr;
    lc->GetService(__uuidof(IAudioCaptureClient), (void**)&cap);

    rc->Start();
    lc->Start();

    const double tone = 1000.0;
    const double rate = double(fmt->nSamplesPerSec);
    const int ch = fmt->nChannels;
    const double amp = 0.5;

    std::vector<float> captured;
    long long frame = 0;
    const DWORD deadline = GetTickCount() + 3000;

    while (GetTickCount() < deadline) {
        UINT32 padding = 0;
        if (SUCCEEDED(rc->GetCurrentPadding(&padding))) {
            const UINT32 avail = rbuf - padding;
            if (avail > 0) {
                BYTE* data = nullptr;
                if (SUCCEEDED(rnd->GetBuffer(avail, &data))) {
                    float* p = reinterpret_cast<float*>(data);
                    for (UINT32 f = 0; f < avail; ++f) {
                        const float v = static_cast<float>(
                            amp * std::sin(2.0 * M_PI * tone * double(frame + f) / rate));
                        for (int c = 0; c < ch; ++c) p[f * ch + c] = v;
                    }
                    frame += avail;
                    rnd->ReleaseBuffer(avail, 0);
                }
            }
        }

        UINT32 packet = 0;
        if (SUCCEEDED(cap->GetNextPacketSize(&packet))) {
            while (packet != 0) {
                BYTE* data = nullptr; UINT32 frames = 0; DWORD flags = 0;
                if (FAILED(cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
                if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT)) {
                    const float* p = reinterpret_cast<const float*>(data);
                    for (UINT32 f = 0; f < frames; ++f) captured.push_back(p[f * ch]);
                } else {
                    for (UINT32 f = 0; f < frames; ++f) captured.push_back(0.0f);
                }
                cap->ReleaseBuffer(frames);
                if (FAILED(cap->GetNextPacketSize(&packet))) break;
            }
        }
        Sleep(4);
    }

    rc->Stop();
    lc->Stop();

    if (captured.size() < 4000) { std::printf("too little captured\n"); return 1; }

    // Skip the first 500 ms: startup and endpoint preroll.
    const size_t skip = static_cast<size_t>(rate * 0.5);
    double sumsq = 0, peak = 0;
    size_t n = 0;
    for (size_t i = skip; i < captured.size(); ++i) {
        sumsq += double(captured[i]) * captured[i];
        if (std::fabs(captured[i]) > peak) peak = std::fabs(captured[i]);
        ++n;
    }
    const double rms = std::sqrt(sumsq / n);
    const double expected = amp / std::sqrt(2.0);

    auto db = [](double x) { return x > 0 ? 20.0 * std::log10(x) : -999.0; };

    std::printf("\nplayed amplitude : %.3f  -> expected RMS %.4f (%.1f dBFS)\n",
                amp, expected, db(expected));
    std::printf("captured RMS     : %.6f (%.1f dBFS)\n", rms, db(rms));
    std::printf("captured peak    : %.6f\n", peak);
    std::printf("gain             : %.2fx  (%.1f dB)\n",
                rms / expected, db(rms / expected));

    std::printf("\n");
    if (std::fabs(rms / expected - 1.0) < 0.15) {
        std::printf("VERDICT: loopback is level-accurate (1.0x). Any doubling is elsewhere.\n");
    } else {
        std::printf("VERDICT: the ENDPOINT itself returns %.2fx the played level.\n",
                    rms / expected);
        std::printf("         This is Windows/Realtek behaviour, not the driver.\n");
    }

    cap->Release(); lc->Release(); CoTaskMemFree(lf);
    rnd->Release(); rc->Release(); CoTaskMemFree(fmt);
    dev->Release(); en->Release();
    CoUninitialize();
    return 0;
}
