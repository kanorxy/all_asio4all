// WasapiEngine.cpp - low-latency shared-mode duplex WASAPI pump.
#include "WasapiEngine.h"
#include <avrt.h>
#include <functiondiscoverykeys_devpkey.h>
#include <cstring>
#include <cstdio>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "avrt.lib")

namespace new_asio {

namespace {

template <typename T>
void SafeRelease(T*& p) { if (p) { p->Release(); p = nullptr; } }

int BytesPerSampleOf(const WAVEFORMATEX* wf) { return wf->wBitsPerSample / 8; }

bool IsFloatFormat(const WAVEFORMATEX* wf) {
    if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return true;
    if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wf);
        return IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
    }
    return false;
}

} // namespace

WasapiEngine::WasapiEngine() { InitializeCriticalSection(&errLock_); }

WasapiEngine::~WasapiEngine() {
    stop();
    DeleteCriticalSection(&errLock_);
}

std::string WasapiEngine::lastError() const {
    EnterCriticalSection(&errLock_);
    std::string s = lastError_;
    LeaveCriticalSection(&errLock_);
    return s;
}

void WasapiEngine::setLastError(const std::string& e) {
    EnterCriticalSection(&errLock_);
    lastError_ = e;
    LeaveCriticalSection(&errLock_);
}

bool WasapiEngine::openStream(Stream& s, EDataFlow flow, const std::wstring& deviceId,
                                std::string& err, bool loopback) {
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator),
                                  reinterpret_cast<void**>(&s.enumerator));
    if (FAILED(hr)) { err = "CoCreateInstance(MMDeviceEnumerator) failed"; return false; }

    // A device picked in the control panel wins. If it has since been
    // unplugged or disabled, fall back to the Windows default rather than
    // refusing to start: a dead endpoint id must not brick the driver.
    if (!deviceId.empty()) {
        hr = s.enumerator->GetDevice(deviceId.c_str(), &s.device);
        if (FAILED(hr)) s.device = nullptr;
    }
    if (!s.device) {
        hr = s.enumerator->GetDefaultAudioEndpoint(flow, eConsole, &s.device);
        if (FAILED(hr)) { err = "No default audio endpoint for this direction"; return false; }
    }

    hr = s.device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                            reinterpret_cast<void**>(&s.client));
    if (FAILED(hr)) { err = "IAudioClient::Activate failed"; return false; }

    hr = s.client->GetMixFormat(&s.format);
    if (FAILED(hr)) { err = "GetMixFormat failed"; return false; }

    s.channels = s.format->nChannels;
    s.bytesPerSample = BytesPerSampleOf(s.format);
    s.isFloat = IsFloatFormat(s.format);
    s.sampleRate = static_cast<double>(s.format->nSamplesPerSec);

    DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;

    // ---- Loopback capture ----
    // A loopback client taps a RENDER endpoint and receives exactly the frames
    // the endpoint is being fed, which is what "record what the browser is
    // playing" means. Two things differ from a normal capture stream:
    //
    //  * the flag AUDCLNT_STREAMFLAGS_LOOPBACK, and the endpoint is opened with
    //    eRender, not eCapture;
    //  * loopback cannot use the IAudioClient3 short-period path, so it always
    //    takes the classic Initialize() with an explicit duration.
    //
    // A loopback stream also only produces data while something is actually
    // playing. When the endpoint is idle WASAPI delivers SILENT packets, which
    // serviceCapture() turns into zeros, so the host records silence rather
    // than stalling.
    if (loopback) {
        flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;

        // Loopback cannot use InitializeSharedAudioStream. Ask for a shallow
        // endpoint buffer: a few engine periods of headroom is enough to absorb
        // scheduler jitter. A 100 ms buffer previously showed up as ~90 ms of
        // grid offset in Audition when recording what is playing.
        UINT32 defPeriod = 0, fundPeriod = 0, minPeriod = 0, maxPeriod = 0;
        IAudioClient3* c3 = nullptr;
        if (SUCCEEDED(s.client->QueryInterface(__uuidof(IAudioClient3),
                                               reinterpret_cast<void**>(&c3))) && c3) {
            c3->GetSharedModeEnginePeriod(s.format, &defPeriod, &fundPeriod,
                                          &minPeriod, &maxPeriod);
            c3->Release();
        }
        UINT32 periodGuess = minPeriod > 0 ? minPeriod
                            : (fundPeriod > 0 ? fundPeriod : defPeriod);
        if (periodGuess == 0) {
            periodGuess = static_cast<UINT32>(s.sampleRate / 100.0); // ~10 ms
        }
        if (periodGuess == 0) periodGuess = 480;

        // Three periods, clamped to 20..40 ms. Deep enough to avoid overruns,
        // shallow enough not to park a tenth of a second in the endpoint.
        const double rate = s.sampleRate > 0.0 ? s.sampleRate : 48000.0;
        REFERENCE_TIME dur = static_cast<REFERENCE_TIME>(
            (10000000.0 * static_cast<double>(periodGuess) * 3.0) / rate);
        if (dur < 200000) dur = 200000;   // 20 ms
        if (dur > 400000) dur = 400000;   // 40 ms

        hr = s.client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, dur, 0, s.format, nullptr);
        if (FAILED(hr)) {
            char msg[160];
            std::snprintf(msg, sizeof(msg),
                          "Loopback Initialize failed, hr=0x%08lX",
                          static_cast<unsigned long>(hr));
            err = msg;
            return false;
        }

        hr = s.client->GetBufferSize(&s.bufferFrames);
        if (FAILED(hr)) { err = "GetBufferSize failed"; return false; }

        // Period is the engine tick, not the whole endpoint buffer.
        s.periodFrames = periodGuess;
        if (s.periodFrames == 0 || s.periodFrames > s.bufferFrames) {
            s.periodFrames = s.bufferFrames;
        }

        s.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!s.event) { err = "CreateEvent failed"; return false; }

        hr = s.client->SetEventHandle(s.event);
        if (FAILED(hr)) { err = "SetEventHandle failed"; return false; }

        hr = s.client->GetService(__uuidof(IAudioCaptureClient),
                                  reinterpret_cast<void**>(&s.capture));
        if (FAILED(hr)) { err = "GetService(IAudioCaptureClient) failed"; return false; }

        return true;
    }

    // ---- Low-latency path: IAudioClient3 with the minimum engine period ----
    // Windows 10/11 allows a shared-mode client to request a period far shorter
    // than the 10 ms default. This is the single biggest latency win available
    // without leaving shared mode.
    IAudioClient3* c3 = nullptr;
    bool lowLatency = false;
    if (SUCCEEDED(s.client->QueryInterface(__uuidof(IAudioClient3),
                                           reinterpret_cast<void**>(&c3))) && c3) {
        UINT32 defPeriod = 0, fundPeriod = 0, minPeriod = 0, maxPeriod = 0;
        if (SUCCEEDED(c3->GetSharedModeEnginePeriod(s.format, &defPeriod, &fundPeriod,
                                                    &minPeriod, &maxPeriod))) {
            // Prefer the shortest legal shared period. On many endpoints
            // min == fundamental == default; when they differ, min wins ping.
            UINT32 want = minPeriod > 0 ? minPeriod
                         : (fundPeriod > 0 ? fundPeriod : defPeriod);
            if (want == 0) want = defPeriod;

            hr = c3->InitializeSharedAudioStream(flags, want, s.format, nullptr);
            if (SUCCEEDED(hr)) {
                lowLatency = true;
                s.periodFrames = want;
            }
        }
        if (!lowLatency) { SafeRelease(c3); }
    }

    if (!lowLatency) {
        // Fallback: classic shared-mode init. Still shared, just a longer period.
        const REFERENCE_TIME dur = 0;
        hr = s.client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, dur, 0, s.format, nullptr);
        if (FAILED(hr)) {
            char msg[160];
            if (hr == static_cast<HRESULT>(0x8889000A) || hr == static_cast<HRESULT>(0x8889000F)) {
                // ENGINE_PERIODICITY_LOCKED / DEVICE_IN_USE: another program
                // (typically ASIO4ALL inside a DAW) holds this endpoint in
                // exclusive mode. Nothing a shared-mode client can do about it.
                std::snprintf(msg, sizeof(msg),
                              "Device is held exclusively by another program (hr=0x%08lX). "
                              "Close the app using ASIO4ALL on it.",
                              static_cast<unsigned long>(hr));
            } else {
                std::snprintf(msg, sizeof(msg), "IAudioClient::Initialize(SHARED) failed, hr=0x%08lX",
                              static_cast<unsigned long>(hr));
            }
            err = msg;
            return false;
        }
    }

    s.client3 = c3;

    hr = s.client->GetBufferSize(&s.bufferFrames);
    if (FAILED(hr)) { err = "GetBufferSize failed"; return false; }

    // If we did not get a period from IAudioClient3, derive it from the buffer.
    if (s.periodFrames == 0) s.periodFrames = s.bufferFrames;

    s.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!s.event) { err = "CreateEvent failed"; return false; }

    hr = s.client->SetEventHandle(s.event);
    if (FAILED(hr)) { err = "SetEventHandle failed"; return false; }

    if (flow == eCapture) {
        hr = s.client->GetService(__uuidof(IAudioCaptureClient),
                                  reinterpret_cast<void**>(&s.capture));
    } else {
        hr = s.client->GetService(__uuidof(IAudioRenderClient),
                                  reinterpret_cast<void**>(&s.render));
    }
    if (FAILED(hr)) { err = "GetService failed"; return false; }

    return true;
}

void WasapiEngine::closeStream(Stream& s) {
    if (s.client) s.client->Stop();
    if (s.event) { CloseHandle(s.event); s.event = nullptr; }
    if (s.format) { CoTaskMemFree(s.format); s.format = nullptr; }
    SafeRelease(s.capture);
    SafeRelease(s.render);
    SafeRelease(s.client3);
    SafeRelease(s.client);
    SafeRelease(s.device);
    SafeRelease(s.enumerator);
}

std::string WasapiEngine::start(const EngineConfig& cfg) {
    if (running_.load()) return std::string();

    cfg_ = cfg;
    std::string err;

    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool coOwned = SUCCEEDED(coHr);

    // Capture is OPTIONAL. If the machine has no recording device - or every
    // recording device is disabled in Windows, which is a normal state on a
    // desktop used only for playback - the driver must still work as an output
    // device. Refusing to start in that case is wrong: a guitar processor whose
    // input comes from elsewhere still needs the output.
    //
    // When loopback is selected the "capture" stream is really a tap on a
    // RENDER endpoint, so it is opened with eRender and the loopback flag. The
    // device id then refers to that output endpoint.
    const bool loopback = cfg.captureLoopback;
    const EDataFlow capFlow = loopback ? eRender : eCapture;
    const std::wstring capDevice = loopback ? cfg.loopbackDeviceId : cfg.captureDeviceId;

    const bool haveCapture = openStream(capture_, capFlow, capDevice, err, loopback);
    if (!haveCapture) {
        captureError_ = err;
        closeStream(capture_);
    }

    if (!openStream(render_, eRender, cfg.renderDeviceId, err)) {
        setLastError("Render: " + err);
        closeStream(capture_);
        closeStream(render_);
        if (coOwned) CoUninitialize();
        return lastError();
    }
    if (coOwned) CoUninitialize();

    status_.captureRate = haveCapture ? capture_.sampleRate : 0.0;
    status_.renderRate = render_.sampleRate;
    status_.captureChannels = haveCapture ? capture_.channels : 0;
    status_.renderChannels = render_.channels;
    status_.capturePeriodFrames = haveCapture ? capture_.periodFrames : 0;
    status_.renderPeriodFrames = render_.periodFrames;
    status_.captureBufferFrames = haveCapture ? capture_.bufferFrames : 0;
    status_.renderBufferFrames = render_.bufferFrames;
    status_.hasCapture = haveCapture;
    status_.captureIsLoopback = haveCapture && loopback;
    status_.lowLatencyMode = (render_.client3 != nullptr) &&
                             (!haveCapture || capture_.client3 != nullptr || loopback);

    auto streamLatencyFrames = [](IAudioClient* client, double rate) -> UINT32 {
        if (!client || rate <= 0.0) return 0;
        REFERENCE_TIME hns = 0;
        if (FAILED(client->GetStreamLatency(&hns)) || hns <= 0) return 0;
        const double frames = (static_cast<double>(hns) * rate) / 10000000.0;
        return frames > 0.0 ? static_cast<UINT32>(frames + 0.5) : 0;
    };
    status_.captureStreamLatencyFrames =
        haveCapture ? streamLatencyFrames(capture_.client, capture_.sampleRate) : 0;
    status_.renderStreamLatencyFrames =
        streamLatencyFrames(render_.client, render_.sampleRate);

    // Ring capacity is headroom only; pullInput trims capture fill to ~1 period
    // so a large ring cannot become a delay line. Keep rings tight: one full
    // endpoint buffer + a couple of periods + a small ASIO cushion.
    const size_t asio = static_cast<size_t>(cfg.asioBufferFrames);
    const size_t capRing = haveCapture
        ? static_cast<size_t>(capture_.bufferFrames)
              + static_cast<size_t>(capture_.periodFrames) * 2
              + asio * 2
              + 64
        : asio * 4 + 64;
    const size_t renRing = static_cast<size_t>(render_.bufferFrames)
                           + static_cast<size_t>(render_.periodFrames)
                           + asio * 2
                           + 64;
    captureRing_.allocate(capRing, cfg.channels);
    renderRing_.allocate(renRing, cfg.channels);

    if (haveCapture) {
        captureResampler_.configure(capture_.sampleRate, cfg.sampleRate, cfg.channels);
    }
    renderResampler_.configure(cfg.sampleRate, render_.sampleRate, cfg.channels);

    const size_t maxPacket = static_cast<size_t>(
        (haveCapture && capture_.bufferFrames > render_.bufferFrames)
            ? capture_.bufferFrames : render_.bufferFrames);
    const size_t scratchFrames = maxPacket * 8 + 256;
    const size_t asioFrames = static_cast<size_t>(cfg.asioBufferFrames) * 2 + 64;

    captureScratch_.assign(scratchFrames * cfg.channels, 0.0f);
    renderScratch_.assign(scratchFrames * cfg.channels, 0.0f);
    convertScratch_.assign(scratchFrames * (haveCapture ? capture_.channels : cfg.channels), 0.0f);
    captureMapScratch_.assign(scratchFrames * cfg.channels, 0.0f);
    renderMapScratch_.assign(scratchFrames * render_.channels, 0.0f);
    resampleScratch_.assign(scratchFrames * cfg.channels, 0.0f);
    asioInScratch_.assign(asioFrames * cfg.channels, 0.0f);
    asioOutScratch_.assign(asioFrames * cfg.channels, 0.0f);

    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent_) {
        setLastError("CreateEvent(stop) failed");
        closeStream(capture_);
        closeStream(render_);
        return lastError();
    }

    // Pre-roll: one engine period each way. Two capture periods used to park
    // an extra ~10 ms in the ring on every session; one is enough for the ASIO
    // side to have data before the first WASAPI packet arrives.
    {
        const size_t pre = render_.periodFrames > 0 ? render_.periodFrames
                                                   : static_cast<size_t>(cfg.asioBufferFrames);
        std::vector<float> silence(pre * cfg.channels, 0.0f);
        renderRing_.write(silence.data(), pre);
        status_.renderPrerollFrames = static_cast<UINT32>(pre);
    }
    if (haveCapture) {
        const size_t pre = capture_.periodFrames > 0 ? capture_.periodFrames
                                                    : static_cast<size_t>(cfg.asioBufferFrames);
        std::vector<float> silence(pre * cfg.channels, 0.0f);
        captureRing_.write(silence.data(), pre);
        status_.capturePrerollFrames = static_cast<UINT32>(pre);
    } else {
        status_.capturePrerollFrames = 0;
    }


    // Start capture only if we actually have a capture stream.
    if (haveCapture) {
        HRESULT hr = capture_.client->Start();
        if (FAILED(hr)) {
            // Capture failed to start. Degrade to output-only rather than
            // refusing to run at all.
            captureError_ = "Capture Start failed";
            closeStream(capture_);
            status_.hasCapture = false;
            status_.captureIsLoopback = false;
            status_.captureRate = 0.0;
            status_.captureChannels = 0;
            status_.capturePeriodFrames = 0;
            status_.captureBufferFrames = 0;
            status_.capturePrerollFrames = 0;
            status_.captureStreamLatencyFrames = 0;
        }
    }

    HRESULT hr = render_.client->Start();
    if (FAILED(hr)) {
        setLastError("Render Start failed");
        if (capture_.client) capture_.client->Stop();
        closeStream(capture_);
        closeStream(render_);
        CloseHandle(stopEvent_); stopEvent_ = nullptr;
        return lastError();
    }

    running_.store(true, std::memory_order_release);
    thread_ = std::thread(&WasapiEngine::pump, this);
    return std::string();
}

void WasapiEngine::stop() {
    if (!running_.exchange(false)) return;
    if (stopEvent_) SetEvent(stopEvent_);
    if (thread_.joinable()) thread_.join();
    if (stopEvent_) { CloseHandle(stopEvent_); stopEvent_ = nullptr; }
    closeStream(capture_);
    closeStream(render_);
    captureRing_.clear();
    renderRing_.clear();
}

void WasapiEngine::toFloat(const Stream& s, const BYTE* src, UINT32 frames, float* dst) const {
    const size_t n = static_cast<size_t>(frames) * s.channels;
    if (s.isFloat) { std::memcpy(dst, src, sizeof(float) * n); return; }
    if (s.bytesPerSample == 2) {
        const int16_t* p = reinterpret_cast<const int16_t*>(src);
        for (size_t i = 0; i < n; ++i) dst[i] = p[i] / 32768.0f;
    } else if (s.bytesPerSample == 4) {
        const int32_t* p = reinterpret_cast<const int32_t*>(src);
        for (size_t i = 0; i < n; ++i) dst[i] = static_cast<float>(p[i] / 2147483648.0);
    } else {
        for (size_t i = 0; i < n; ++i) {
            const BYTE* b = src + i * 3;
            const int32_t v = (static_cast<int32_t>(b[2]) << 24) |
                              (static_cast<int32_t>(b[1]) << 16) |
                              (static_cast<int32_t>(b[0]) << 8);
            dst[i] = static_cast<float>(v / 2147483648.0);
        }
    }
}

void WasapiEngine::fromFloat(const Stream& s, const float* src, UINT32 frames, BYTE* dst) const {
    const size_t n = static_cast<size_t>(frames) * s.channels;
    if (s.isFloat) { std::memcpy(dst, src, sizeof(float) * n); return; }
    if (s.bytesPerSample == 2) {
        int16_t* p = reinterpret_cast<int16_t*>(dst);
        for (size_t i = 0; i < n; ++i) {
            float v = src[i];
            if (v > 1.0f) v = 1.0f; else if (v < -1.0f) v = -1.0f;
            p[i] = static_cast<int16_t>(v * 32767.0f);
        }
    } else if (s.bytesPerSample == 4) {
        int32_t* p = reinterpret_cast<int32_t*>(dst);
        for (size_t i = 0; i < n; ++i) {
            double v = src[i];
            if (v > 1.0) v = 1.0; else if (v < -1.0) v = -1.0;
            p[i] = static_cast<int32_t>(v * 2147483647.0);
        }
    } else {
        for (size_t i = 0; i < n; ++i) {
            float v = src[i];
            if (v > 1.0f) v = 1.0f; else if (v < -1.0f) v = -1.0f;
            const int32_t sv = static_cast<int32_t>(v * 8388607.0f);
            BYTE* b = dst + i * 3;
            b[0] = static_cast<BYTE>(sv & 0xFF);
            b[1] = static_cast<BYTE>((sv >> 8) & 0xFF);
            b[2] = static_cast<BYTE>((sv >> 16) & 0xFF);
        }
    }
}

void WasapiEngine::serviceCapture() {
    if (!status_.hasCapture || !capture_.capture) return;
    UINT32 packet = 0;
    if (FAILED(capture_.capture->GetNextPacketSize(&packet))) return;

    while (packet != 0) {
        BYTE* data = nullptr;
        UINT32 frames = 0;
        DWORD flags = 0;
        if (FAILED(capture_.capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr)))
            return;

        if (frames > 0) {
            const size_t native = static_cast<size_t>(frames) * capture_.channels;
            const size_t mapped = static_cast<size_t>(frames) * cfg_.channels;
            if (native > convertScratch_.size() || mapped > captureMapScratch_.size()) {
                capture_.capture->ReleaseBuffer(frames);
                return;
            }

            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                std::memset(convertScratch_.data(), 0, sizeof(float) * native);
            } else {
                toFloat(capture_, data, frames, convertScratch_.data());
            }

            const float* src = convertScratch_.data();
            if (capture_.channels != cfg_.channels) {
                for (UINT32 f = 0; f < frames; ++f) {
                    for (int c = 0; c < cfg_.channels; ++c) {
                        const int srcCh = (capture_.channels == 1)
                                              ? 0 : (c % capture_.channels);
                        captureMapScratch_[static_cast<size_t>(f) * cfg_.channels + c] =
                            convertScratch_[static_cast<size_t>(f) * capture_.channels + srcCh];
                    }
                }
                src = captureMapScratch_.data();
            }
            // On overrun drop newest (write truncates). The ASIO consumer trims
            // any stale backlog in pullInput so fill level stays low. Do not
            // read from the ring here: that races the ASIO thread (SPSC).
            if (captureResampler_.passthrough()) {
                if (captureRing_.availableToWrite() < frames) overruns_.fetch_add(1);
                captureRing_.write(src, frames);
            } else {
                const int cap = static_cast<int>(resampleScratch_.size() / cfg_.channels);
                const int out = captureResampler_.process(src, static_cast<int>(frames),
                                                          resampleScratch_.data(), cap);
                if (out > 0 &&
                    captureRing_.availableToWrite() < static_cast<size_t>(out)) {
                    overruns_.fetch_add(1);
                }
                if (out > 0) {
                    captureRing_.write(resampleScratch_.data(), static_cast<size_t>(out));
                }
            }
        }
        capture_.capture->ReleaseBuffer(frames);
        if (FAILED(capture_.capture->GetNextPacketSize(&packet))) return;
    }
}

void WasapiEngine::serviceRender() {
    UINT32 padding = 0;
    if (FAILED(render_.client->GetCurrentPadding(&padding))) return;

    UINT32 available = render_.bufferFrames - padding;
    if (available == 0) return;

    // The ring holds frames at the ASIO rate. The endpoint consumes frames at
    // its own rate. When those differ the resampler MUST run here: without it
    // the endpoint eats 48000 frames/s while the ASIO thread only produces
    // 44100, the ring drains in under a second and the output crackles.
    // This was the bug: renderResampler_ was configured but never called.
    const bool passthrough = renderResampler_.passthrough();

    // How many ASIO-rate frames we must pull to fill `available` endpoint frames.
    size_t wantIn;
    if (passthrough) {
        wantIn = available;
    } else {
        const double ratio = cfg_.sampleRate / render_.sampleRate;
        wantIn = static_cast<size_t>(static_cast<double>(available) * ratio) + 2;
    }

    const size_t ringReady = renderRing_.availableToRead();
    if (ringReady == 0) return;
    if (wantIn > ringReady) wantIn = ringReady;
    if (wantIn == 0) return;

    if (wantIn * static_cast<size_t>(cfg_.channels) > renderScratch_.size()) return;

    const size_t got = renderRing_.read(renderScratch_.data(), wantIn);
    if (got < wantIn) underruns_.fetch_add(1);

    const float* srcFrames = renderScratch_.data();
    size_t srcCount = got;

    if (!passthrough) {
        const int cap = static_cast<int>(resampleScratch_.size() /
                                         static_cast<size_t>(cfg_.channels));
        const int out = renderResampler_.process(srcFrames, static_cast<int>(got),
                                                 resampleScratch_.data(), cap);
        srcFrames = resampleScratch_.data();
        srcCount = static_cast<size_t>(out);
        if (srcCount == 0) return;
    }

    // Never ask the endpoint for more than it has room for.
    if (srcCount > available) srcCount = available;

    BYTE* data = nullptr;
    if (FAILED(render_.render->GetBuffer(static_cast<UINT32>(srcCount), &data))) return;

    if (render_.channels != cfg_.channels) {
        const size_t mapped = srcCount * static_cast<size_t>(render_.channels);
        if (mapped > renderMapScratch_.size()) {
            render_.render->ReleaseBuffer(static_cast<UINT32>(srcCount),
                                          AUDCLNT_BUFFERFLAGS_SILENT);
            return;
        }
        for (size_t f = 0; f < srcCount; ++f) {
            for (int c = 0; c < render_.channels; ++c) {
                const int srcCh = (cfg_.channels == 1) ? 0 : (c % cfg_.channels);
                renderMapScratch_[f * static_cast<size_t>(render_.channels) + c] =
                    srcFrames[f * static_cast<size_t>(cfg_.channels) + srcCh];
            }
        }
        fromFloat(render_, renderMapScratch_.data(), static_cast<UINT32>(srcCount), data);
    } else {
        fromFloat(render_, srcFrames, static_cast<UINT32>(srcCount), data);
    }

    render_.render->ReleaseBuffer(static_cast<UINT32>(srcCount), 0);
}

void WasapiEngine::pump() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    // MMCSS "Pro Audio": the same scheduling class ASIO drivers and DAWs use.
    // Without this the thread competes with normal work and misses periods.
    DWORD taskIndex = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
    if (mmcss) {
        AvSetMmThreadPriority(mmcss, AVRT_PRIORITY_CRITICAL);
        status_.mmcss = true;
    }

    // The endpoint period is 10 ms here, but the ASIO side may run at 32 frames
    // (0.67 ms). We must service the endpoint at least once per period, and the
    // ASIO thread drains its ring independently, so an event wake-up with a
    // short timeout is the right shape: the event fires when WASAPI has data,
    // and the timeout guarantees we never stall if an event is missed.
    //
    // 2 ms, not 20: with a 20 ms timeout a missed event means a 20 ms gap,
    // which is exactly the stutter this driver was reported to have.
    const DWORD kPollMs = 1;

    HANDLE events[3] = { stopEvent_, capture_.event ? capture_.event : stopEvent_, render_.event };

    while (running_.load(std::memory_order_acquire)) {
        const DWORD wait = WaitForMultipleObjects(3, events, FALSE, kPollMs);
        if (wait == WAIT_OBJECT_0) break;

        // Drain everything available, not one packet: WASAPI can hand us
        // several packets at once, and leaving them queued raises latency and
        // risks an overrun on the next call.
        serviceCapture();
        serviceRender();
    }

    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    CoUninitialize();
}

void WasapiEngine::pullInput(float* const* buffers, long frames) {
    // Never touch more channels than the host allocated. The host pointer
    // array is exactly as long as it asked for in createBuffers(); anything
    // past that is uninitialised memory and dereferencing it is an AV.
    const int hostCh = hostInChannels_ > 0 ? hostInChannels_ : cfg_.channels;
    const int nch = hostCh < cfg_.channels ? hostCh : cfg_.channels;

    if (!status_.hasCapture) {
        // Output-only mode: the host still expects input buffers to be filled.
        for (long f = 0; f < frames; ++f)
            for (int c = 0; c < nch; ++c) buffers[c][f] = 0.0f;
        return;
    }
    const size_t need = static_cast<size_t>(frames) * cfg_.channels;
    if (need > asioInScratch_.size()) {
        for (long f = 0; f < frames; ++f)
            for (int c = 0; c < nch; ++c) buffers[c][f] = 0.0f;
        return;
    }

    // Bound capture latency: keep at most one engine period queued beyond the
    // block we are about to pull. Without this a large ring silently becomes a
    // delay line after any scheduling stall.
    const size_t period = capture_.periodFrames > 0
                              ? static_cast<size_t>(capture_.periodFrames)
                              : static_cast<size_t>(cfg_.asioBufferFrames);
    const size_t target = period + static_cast<size_t>(frames);
    const size_t avail = captureRing_.availableToRead();
    if (avail > target) captureRing_.discard(avail - target);

    const size_t got = captureRing_.read(asioInScratch_.data(), static_cast<size_t>(frames));
    if (got < static_cast<size_t>(frames)) overruns_.fetch_add(1);
    for (long f = 0; f < frames; ++f)
        for (int c = 0; c < nch; ++c)
            buffers[c][f] = asioInScratch_[static_cast<size_t>(f) * cfg_.channels + c];
}

void WasapiEngine::pushOutput(float* const* buffers, long frames) {
    // Same rule as pullInput: read only the channels the host actually gave us.
    // A missing host channel is silence, not a read of uninitialised memory.
    const int hostCh = hostOutChannels_ > 0 ? hostOutChannels_ : cfg_.channels;
    const int nch = hostCh < cfg_.channels ? hostCh : cfg_.channels;

    const size_t need = static_cast<size_t>(frames) * cfg_.channels;
    if (need > asioOutScratch_.size()) return;
    for (long f = 0; f < frames; ++f)
        for (int c = 0; c < cfg_.channels; ++c)
            asioOutScratch_[static_cast<size_t>(f) * cfg_.channels + c] =
                (c < nch) ? buffers[c][f] : 0.0f;
    renderRing_.write(asioOutScratch_.data(), static_cast<size_t>(frames));
}

} // namespace new_asio

