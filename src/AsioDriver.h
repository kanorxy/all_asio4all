// AsioDriver.h - the ASIO object the host talks to.
#pragma once

#include "AsioInterface.h"
#include "WasapiEngine.h"
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include <string>

namespace new_asio {

class AsioDriver : public IASIO {
public:
    AsioDriver();
    ~AsioDriver() override;

    // IUnknown, inherited through IASIO. Hosts call these.
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // ---- IASIO ----
    ASIOBool init(void* sysHandle) override;
    void getDriverName(char* name) override;
    long getDriverVersion() override;
    void getDriverError(ASIOError* err) override;
    ASIOError start() override;
    ASIOError stop() override;
    ASIOError getChannels(long* numInputChannels, long* numOutputChannels) override;
    ASIOError getLatencies(long* inputLatency, long* outputLatency) override;
    ASIOError getBufferSize(long* minSize, long* maxSize, long* preferredSize,
                            long* granularity) override;
    ASIOError canSampleRate(ASIOSampleRate sampleRate) override;
    ASIOError getSampleRate(ASIOSampleRate* sampleRate) override;
    ASIOError setSampleRate(ASIOSampleRate sampleRate) override;
    ASIOError getClockSources(ASIOClockSource* clocks, long* numSources) override;
    ASIOError setClockSource(long reference) override;
    ASIOError getSamplePosition(ASIOSamples* sPos, ASIOTimeStamp* tStamp) override;
    ASIOError getChannelInfo(ASIOChannelInfo* info) override;
    ASIOError createBuffers(ASIOBufferInfo* bufferInfos, long numChannels,
                            long bufferSize, ASIOCallbacks* callbacks) override;
    ASIOError disposeBuffers() override;
    ASIOError controlPanel() override;
    ASIOError future(long selector, void* opt) override;
    ASIOError outputReady() override;

    void requestReset() { resetRequested_.store(true); }

private:
    void bufferThread();
    void freeBuffers();

    WasapiEngine engine_;
    ASIOCallbacks callbacks_{};
    bool callbacksValid_ = false;

    long bufferSize_ = 128;
    long numInputs_ = 2;
    long numOutputs_ = 2;
    ASIOSampleRate sampleRate_ = 48000.0;

    std::vector<float> inputStorage_;
    std::vector<float> outputStorage_;
    std::vector<ASIOBufferInfo> bufferInfos_;
    long activeBuffers_ = 0;

    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> resetRequested_{false};
    // Set in start() by asking the host via asioMessage(kAsioSupportsTimeInfo).
    bool supportsTimeInfo_ = false;
    std::atomic<long long> samplePosition_{0};
    std::chrono::steady_clock::time_point startTime_{};
    std::atomic<LONG> refCount_{1};

    // Reused every buffer switch so the realtime thread never allocates.
    std::vector<float*> inPtrs_;
    std::vector<float*> outPtrs_;

    ASIOError lastError_ = ASE_OK;
    std::string lastErrorText_;

public:
    const std::string& lastErrorText() const { return lastErrorText_; }

private:
    bool initialised_ = false;
};

} // namespace new_asio

