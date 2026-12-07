// tone_play.cpp - plays a 1 kHz sine to the default WASAPI render endpoint for
// N seconds, from its OWN process.
//
// Purpose: the ASIO capture test has to listen while something else is playing.
// A tone generated inside the capture process would prove nothing; a separate
// render client is what a browser or a player looks like to the driver.
//
// Usage: tone_play <seconds> [freq] [amplitude]
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <cstdio>
#include <cstdlib>
#include <cmath>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

int main(int argc, char** argv) {
    const double seconds = (argc > 1) ? atof(argv[1]) : 8.0;
    const double tone = (argc > 2) ? atof(argv[2]) : 1000.0;
    const double amp = (argc > 3) ? atof(argv[3]) : 0.5;

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    IMMDeviceEnumerator* en = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator), (void**)&en))) {
        std::printf("enumerator failed\n");
        return 1;
    }

    IMMDevice* dev = nullptr;
    if (FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) {
        std::printf("no default render endpoint\n");
        return 1;
    }

    IAudioClient* rc = nullptr;
    if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&rc))) {
        std::printf("activate failed\n");
        return 1;
    }

    WAVEFORMATEX* fmt = nullptr;
    rc->GetMixFormat(&fmt);

    HRESULT hr = rc->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 10000000, 0, fmt, nullptr);
    if (FAILED(hr)) { std::printf("init 0x%08lX\n", (unsigned long)hr); return 1; }

    IAudioRenderClient* rnd = nullptr;
    rc->GetService(__uuidof(IAudioRenderClient), (void**)&rnd);

    UINT32 rbuf = 0;
    rc->GetBufferSize(&rbuf);

    const double rate = double(fmt->nSamplesPerSec);
    const int ch = fmt->nChannels;
    std::printf("playing %.0f Hz at %.2f for %.1f s -> %u ch, %.0f Hz\n",
                tone, amp, seconds, fmt->nChannels, rate);
    std::fflush(stdout);

    rc->Start();

    long long frame = 0;
    const DWORD deadline = GetTickCount() + DWORD(seconds * 1000.0);

    while (GetTickCount() < deadline) {
        UINT32 padding = 0;
        if (FAILED(rc->GetCurrentPadding(&padding))) break;
        const UINT32 avail = rbuf - padding;
        if (avail > 0) {
            BYTE* data = nullptr;
            if (SUCCEEDED(rnd->GetBuffer(avail, &data))) {
                float* p = reinterpret_cast<float*>(data);
                // Only float mix formats are handled; that is what shared mode
                // returns on every modern Windows build.
                for (UINT32 f = 0; f < avail; ++f) {
                    const float v = static_cast<float>(
                        amp * std::sin(2.0 * M_PI * tone * double(frame + f) / rate));
                    for (int c = 0; c < ch; ++c) p[f * ch + c] = v;
                }
                frame += avail;
                rnd->ReleaseBuffer(avail, 0);
            }
        }
        Sleep(4);
    }

    rc->Stop();
    std::printf("done, %lld frames\n", frame);

    rnd->Release(); rc->Release(); CoTaskMemFree(fmt);
    dev->Release(); en->Release();
    CoUninitialize();
    return 0;
}
