// WasapiEngine.h - low-latency shared-mode duplex WASAPI engine.
//
// Two things make this different from a naive shared-mode driver:
//
// 1. IAudioClient3::InitializeSharedAudioStream with the endpoint's MINIMUM
//    engine period. Windows 10/11 lets a shared-mode client ask for a much
//    shorter period than the default 10 ms. On a typical onboard Realtek this
//    drops the engine period from 10 ms to 2.67-3 ms.
//
// 2. The pump thread runs under MMCSS ("Pro Audio"), which is what ASIO
//    drivers and DAWs use to get scheduled ahead of normal work.
//
// Both streams stay AUDCLNT_SHAREMODE_SHARED, so the browser and every other
// app keep playing. That is the whole point.
//
// Capture and render endpoints are independent: on a typical Windows 11 box the
// mic is mono 44.1 kHz while the speakers are stereo 48 kHz. Every rate and
// channel count below is per-stream, never shared.
#pragma once

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <ksmedia.h>
#include <mmreg.h>
#include <atomic>
#include <thread>
#include <string>
#include <vector>
#include "RingBuffer.h"
#include "Resampler.h"

namespace new_asio {

struct EngineConfig {
    int asioBufferFrames = 128;
    int channels = 2;
    double sampleRate = 48000.0;

    // Endpoint ids chosen in the control panel. Empty means "use whatever
    // Windows has as the default endpoint for that direction".
    std::wstring renderDeviceId;
    std::wstring captureDeviceId;

    // Loopback capture: feed the ASIO inputs with what is playing on an OUTPUT
    // endpoint instead of with a microphone. This is how a browser tab, a
    // player or another app gets recorded into the host.
    //   captureLoopback  -> use loopback instead of the capture endpoint
    //   loopbackDeviceId -> which RENDER endpoint to tap (empty = default)
    bool captureLoopback = false;
    std::wstring loopbackDeviceId;
};

// What we managed to negotiate, for diagnostics and the latency report.
struct EngineStatus {
    double captureRate = 0.0;
    double renderRate = 0.0;
    int captureChannels = 0;
    int renderChannels = 0;
    UINT32 capturePeriodFrames = 0;
    UINT32 renderPeriodFrames = 0;
    UINT32 captureBufferFrames = 0;
    UINT32 renderBufferFrames = 0;
    UINT32 capturePrerollFrames = 0;
    UINT32 renderPrerollFrames = 0;
    UINT32 captureStreamLatencyFrames = 0;
    UINT32 renderStreamLatencyFrames = 0;
    bool hasCapture = false;       // false = output-only mode
    bool captureIsLoopback = false; // inputs carry what the output is playing
    bool lowLatencyMode = false;   // IAudioClient3 path succeeded
    bool mmcss = false;            // thread got Pro Audio priority
};

class WasapiEngine {
public:
    WasapiEngine();
    ~WasapiEngine();

    std::string start(const EngineConfig& cfg);
    void stop();

    bool running() const { return running_.load(std::memory_order_acquire); }

    // ---- ASIO thread side (realtime, must not block) ----
    void pullInput(float* const* buffers, long frames);
    void pushOutput(float* const* buffers, long frames);

    // The host allocates its own buffer-pointer array and may ask for FEWER
    // channels than the engine negotiated. pullInput/pushOutput must never walk
    // past what the host actually handed us: the tail of that array is
    // uninitialised memory (0xabababab... under MSVC) and writing to it is an
    // instant access violation. Set once in createBuffers().
    void setHostChannels(int inChannels, int outChannels) {
        hostInChannels_ = inChannels;
        hostOutChannels_ = outChannels;
    }

    const EngineStatus& status() const { return status_; }
    std::string lastError() const;
    std::string captureError() const { return captureError_; }
    void setLastError(const std::string& e);
    unsigned long long underruns() const { return underruns_.load(); }
    unsigned long long overruns() const { return overruns_.load(); }

private:
    struct Stream {
        IMMDeviceEnumerator* enumerator = nullptr;
        IMMDevice* device = nullptr;
        IAudioClient* client = nullptr;
        IAudioClient3* client3 = nullptr;
        IAudioCaptureClient* capture = nullptr;
        IAudioRenderClient* render = nullptr;
        WAVEFORMATEX* format = nullptr;
        HANDLE event = nullptr;
        UINT32 bufferFrames = 0;
        UINT32 periodFrames = 0;
        int channels = 0;
        int bytesPerSample = 4;
        bool isFloat = true;
        double sampleRate = 48000.0;
    };

    bool openStream(Stream& s, EDataFlow flow, const std::wstring& deviceId, std::string& err,
                    bool loopback = false);
    void closeStream(Stream& s);
    void pump();
    void serviceCapture();
    void serviceRender();

    void toFloat(const Stream& s, const BYTE* src, UINT32 frames, float* dst) const;
    void fromFloat(const Stream& s, const float* src, UINT32 frames, BYTE* dst) const;

    Stream capture_;
    Stream render_;
    EngineConfig cfg_;
    EngineStatus status_;

    int hostInChannels_ = 0;
    int hostOutChannels_ = 0;

    RingBuffer captureRing_;
    RingBuffer renderRing_;
    Resampler captureResampler_;
    Resampler renderResampler_;

    std::thread thread_;
    HANDLE stopEvent_ = nullptr;
    std::atomic<bool> running_{false};

    std::atomic<unsigned long long> underruns_{0};
    std::atomic<unsigned long long> overruns_{0};

    mutable CRITICAL_SECTION errLock_;
    std::string lastError_;
    std::string captureError_;

    // Allocated once at start. Engine thread and ASIO thread never share these.
    std::vector<float> captureScratch_;
    std::vector<float> renderScratch_;
    std::vector<float> convertScratch_;
    std::vector<float> captureMapScratch_;
    std::vector<float> renderMapScratch_;
    std::vector<float> resampleScratch_;
    std::vector<float> asioInScratch_;
    std::vector<float> asioOutScratch_;
};

} // namespace new_asio

