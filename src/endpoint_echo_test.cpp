// endpoint_echo_test.cpp - checks whether an OUTPUT ENDPOINT itself echoes.
//
// No ASIO driver, no DAW, no browser: this talks to WASAPI directly.
//
// Method: play ONE very short click (2 ms of noise), then listen on a loopback
// client for a full second and count how many separate copies come back.
//
// Why 2 ms and not a longer burst: a long burst correlates with itself at many
// shifts, so peak counting reports a comb of fake copies. A 2 ms click has
// negligible self-similarity beyond ~2 ms, so every peak after the first one is
// a genuine delayed copy.
//
// Usage: endpoint_echo_test [listen-seconds] [render-device-id]
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <cstdio>
#include <cmath>
#include <vector>
#include <string>
#include <utility>

static std::string WideToUtf8(const wchar_t* w) {
    if (!w) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string s(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    return s;
}

int main(int argc, char** argv) {
    const double listenSeconds = (argc > 1) ? atof(argv[1]) : 1.2;
    const wchar_t* wantId = (argc > 2) ? nullptr : nullptr;
    std::wstring wanted;
    if (argc > 2) {
        // argv[2] is UTF-8; convert to wide.
        int n = MultiByteToWideChar(CP_UTF8, 0, argv[2], -1, nullptr, 0);
        if (n > 0) { wanted.resize(n - 1); MultiByteToWideChar(CP_UTF8, 0, argv[2], -1, &wanted[0], n); }
    }
    (void)wantId;

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    IMMDeviceEnumerator* en = nullptr;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                     __uuidof(IMMDeviceEnumerator), (void**)&en);

    IMMDevice* dev = nullptr;
    if (!wanted.empty()) {
        if (FAILED(en->GetDevice(wanted.c_str(), &dev))) dev = nullptr;
    }
    if (!dev) {
        if (FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) {
            std::printf("no render endpoint\n");
            return 1;
        }
    }

    IPropertyStore* ps = nullptr;
    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps))) {
        PROPVARIANT v; PropVariantInit(&v);
        if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR)
            std::printf("endpoint: %s\n", WideToUtf8(v.pwszVal).c_str());
        PropVariantClear(&v);
        ps->Release();
    }
    LPWSTR did = nullptr;
    if (SUCCEEDED(dev->GetId(&did)) && did) {
        std::printf("id      : %s\n", WideToUtf8(did).c_str());
        CoTaskMemFree(did);
    }

    IAudioClient* rc = nullptr;
    dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&rc);
    WAVEFORMATEX* fmt = nullptr;
    rc->GetMixFormat(&fmt);
    const int ch = fmt->nChannels;
    const double rate = double(fmt->nSamplesPerSec);
    std::printf("format  : %d ch, %.0f Hz, %u bits\n", ch, rate, fmt->wBitsPerSample);

    HRESULT hr = rc->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 10000000, 0, fmt, nullptr);
    if (FAILED(hr)) { std::printf("render init 0x%08lX\n", hr); return 1; }
    IAudioRenderClient* rnd = nullptr;
    rc->GetService(__uuidof(IAudioRenderClient), (void**)&rnd);
    UINT32 rbuf = 0;
    rc->GetBufferSize(&rbuf);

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

    // 2 ms of noise = one sharp click.
    const size_t clickFrames = static_cast<size_t>(rate * 0.002);
    const size_t totalFrames = static_cast<size_t>(rate * (0.002 + listenSeconds));

    std::vector<float> played;
    std::vector<float> captured;

    unsigned seed = 0xC0FFEEu;
    auto noise = [&seed]() {
        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
        return (static_cast<float>(seed) / 2147483648.0f) - 1.0f;
    };

    size_t sent = 0;
    const DWORD deadline = GetTickCount() + static_cast<DWORD>((listenSeconds + 0.6) * 1000);

    while (GetTickCount() < deadline && sent < totalFrames) {
        UINT32 padding = 0;
        if (SUCCEEDED(rc->GetCurrentPadding(&padding))) {
            UINT32 avail = rbuf - padding;
            if (avail > 0) {
                if (sent + avail > totalFrames) avail = static_cast<UINT32>(totalFrames - sent);
                BYTE* data = nullptr;
                if (SUCCEEDED(rnd->GetBuffer(avail, &data))) {
                    float* p = reinterpret_cast<float*>(data);
                    for (UINT32 f = 0; f < avail; ++f) {
                        const size_t idx = sent + f;
                        const float v = (idx < clickFrames) ? 0.4f * noise() : 0.0f;
                        played.push_back(v);
                        for (int c = 0; c < ch; ++c) p[f * ch + c] = v;
                    }
                    sent += avail;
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
        Sleep(3);
    }

    rc->Stop();
    lc->Stop();

    std::printf("click   : %zu frames (%.1f ms)\n", clickFrames, 1000.0 * clickFrames / rate);
    std::printf("captured: %zu frames (%.2f s)\n", captured.size(), captured.size() / rate);
    if (captured.size() < clickFrames * 4) {
        std::printf("\nVERDICT: too little captured - endpoint may be idle\n");
        return 1;
    }

    // Correlate the click against the whole capture.
    const size_t maxLag = captured.size() - clickFrames;
    std::vector<double> curve(maxLag, 0.0);
    double best = 0;
    for (size_t lag = 0; lag < maxLag; ++lag) {
        double dot = 0, eo = 0, ei = 0;
        for (size_t i = 0; i < clickFrames; ++i) {
            const double a = played[i];
            const double b = captured[lag + i];
            dot += a * b; eo += a * a; ei += b * b;
        }
        const double denom = std::sqrt(eo * ei);
        curve[lag] = denom > 0 ? dot / denom : 0.0;
        if (curve[lag] > best) best = curve[lag];
    }

    // Distinct peaks above 25% of the strongest, separated by more than 5 ms.
    const size_t minSep = static_cast<size_t>(rate * 0.005);
    std::vector<std::pair<size_t, double>> peaks;
    for (size_t lag = 1; lag + 1 < maxLag; ++lag) {
        if (curve[lag] > 0.25 && curve[lag] >= curve[lag - 1] && curve[lag] >= curve[lag + 1]) {
            if (!peaks.empty() && lag - peaks.back().first < minSep) {
                if (curve[lag] > peaks.back().second) peaks.back() = {lag, curve[lag]};
            } else {
                peaks.push_back({lag, curve[lag]});
            }
        }
    }

    std::printf("\nstrongest correlation %.3f\n", best);
    std::printf("distinct copies: %zu\n", peaks.size());
    for (auto& pk : peaks) {
        std::printf("  %8zu samples = %8.2f ms   corr %.3f\n",
                    pk.first, 1000.0 * double(pk.first) / rate, pk.second);
    }

    std::printf("\n");
    if (best < 0.25) {
        std::printf("VERDICT: click not found in loopback - cannot judge\n");
    } else if (peaks.size() <= 1) {
        std::printf("VERDICT: ONE copy - this endpoint does NOT echo\n");
    } else {
        std::printf("VERDICT: %zu COPIES - this endpoint duplicates audio\n", peaks.size());
    }

    cap->Release(); lc->Release(); CoTaskMemFree(lf);
    rnd->Release(); rc->Release(); CoTaskMemFree(fmt);
    dev->Release(); en->Release();
    CoUninitialize();
    return 0;
}
