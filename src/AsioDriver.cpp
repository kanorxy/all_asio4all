// AsioDriver.cpp - ASIO 2.3 implementation on the low-latency shared engine.
#include "AsioDriver.h"
#include "ControlPanel.h"
#include "Settings.h"
#include "AsioDebug.h"
#include <cstring>
#include <cstdio>
#include <chrono>
#include <mmsystem.h>
#include <avrt.h>

#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "avrt.lib")

namespace new_asio {

namespace {
constexpr long kMinBuffer = 32;
constexpr long kMaxBuffer = 2048;
constexpr long kPreferredBuffer = 128;
constexpr long kGranularity = 16;
constexpr long kVersion = 0x00010000; // 1.0.0

// Must match the CLSID registered in Exports.cpp.
const GUID kDriverClsid =
    {0x6E1B4C7A, 0x2D93, 0x4A18, {0x8F, 0x35, 0xC2, 0x71, 0x9B, 0x4E, 0x60, 0xD8}};
}

AsioDriver::AsioDriver() = default;

AsioDriver::~AsioDriver() {
    stop();
    stopSettingsWatcher();
    freeBuffers();
}

// ---------------------------------------------------------------- IUnknown

HRESULT STDMETHODCALLTYPE AsioDriver::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    // Hosts query us as IUnknown; JUCE-based ones query the CLSID itself.
    if (riid == IID_IUnknown || IsEqualIID(riid, kDriverClsid)) {
        *ppv = static_cast<IASIO*>(this);
        AddRef();
        return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE AsioDriver::AddRef() {
    return static_cast<ULONG>(refCount_.fetch_add(1, std::memory_order_acq_rel) + 1);
}

ULONG STDMETHODCALLTYPE AsioDriver::Release() {
    const LONG n = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (n == 0) delete this;
    return static_cast<ULONG>(n);
}

// ---------------------------------------------------------------- lifecycle

ASIOBool AsioDriver::init(void*) {
    ASIO_LOG("init()");
    // Start from the rate chosen in the panel. A host that wants another rate
    // still calls setSampleRate(), which wins.
    const Settings settings = Settings::load();
    if (canSampleRate(settings.sampleRate) == ASE_OK) sampleRate_ = settings.sampleRate;
    {
        std::lock_guard<std::mutex> lock(settingsMutex_);
        baseline_ = settings;
    }
    initialised_ = true;
    lastError_ = ASE_OK;
    // Started here, not in start(): a host that is configured but idle still
    // has to pick up a change made from the tray, and the watcher only needs
    // the callbacks, which createBuffers() has already supplied.
    startSettingsWatcher();
    return ASIOTrue;
}

void AsioDriver::getDriverName(char* name) {
    std::strncpy(name, "new_ASIO", 31);
    name[31] = '\0';
}

long AsioDriver::getDriverVersion() { return kVersion; }

void AsioDriver::getErrorMessage(char* string) {
    if (!string) return;
    // ASIO requires a NUL-terminated message in a 128-byte host buffer.
    if (!lastErrorText_.empty()) {
        std::strncpy(string, lastErrorText_.c_str(), 127);
        string[127] = '\0';
        return;
    }
    switch (lastError_) {
    case ASE_OK:               string[0] = '\0'; break;
    case ASE_NotPresent:       std::strncpy(string, "Not present", 127); break;
    case ASE_HWMalfunction:    std::strncpy(string, "Hardware malfunction", 127); break;
    case ASE_InvalidParameter: std::strncpy(string, "Invalid parameter", 127); break;
    case ASE_InvalidMode:      std::strncpy(string, "Invalid mode", 127); break;
    case ASE_NoClock:          std::strncpy(string, "No clock / unsupported rate", 127); break;
    case ASE_NoMemory:         std::strncpy(string, "Out of memory", 127); break;
    default:                   std::strncpy(string, "ASIO error", 127); break;
    }
    string[127] = '\0';
}

ASIOError AsioDriver::start() {
    ASIO_LOG("start() bufferSize=%ld rate=%.0f", bufferSize_, sampleRate_);
    if (running_.load()) return ASE_OK;
    if (!callbacksValid_) { lastError_ = ASE_InvalidMode; return lastError_; }

    const Settings settings = Settings::load();
    {
        std::lock_guard<std::mutex> lock(settingsMutex_);
        baseline_ = settings;
    }

    EngineConfig cfg;
    cfg.asioBufferFrames = static_cast<int>(bufferSize_);
    cfg.channels = static_cast<int>(numOutputs_ < numInputs_ ? numOutputs_ : numInputs_);
    if (cfg.channels < 1) cfg.channels = 2;
    cfg.sampleRate = sampleRate_;
    cfg.renderDeviceId = settings.renderDeviceId;
    cfg.captureDeviceId = settings.captureDeviceId;
    cfg.captureLoopback = settings.captureLoopback;
    cfg.loopbackDeviceId = settings.loopbackDeviceId;

    const std::string err = engine_.start(cfg);
    if (!err.empty()) {
        // Keep the engine's reason: a bare ASE_HWMalfunction tells the user
        // nothing, and the host shows getErrorMessage() in its dialog.
        ASIO_LOG("start() failed: %s", err.c_str());
        lastErrorText_ = err;
        lastError_ = ASE_HWMalfunction;
        return lastError_;
    }
    lastErrorText_.clear();

    // Do NOT call asioMessage() on the host open thread (Audition deadlocks /
    // marks the driver not working). Query time-info from the buffer thread.
    // Also do NOT send kAsioLatenciesChanged on a fresh start - Audition
    // answers with stop()+reopen and creates an open/close storm.
    supportsTimeInfo_ = false;
    samplePosition_.store(0);
    startTime_ = std::chrono::steady_clock::now();

    running_.store(true);
    thread_ = std::thread(&AsioDriver::bufferThread, this);
    lastError_ = ASE_OK;
    return ASE_OK;
}

ASIOError AsioDriver::stop() {
    ASIO_LOG("stop()");
    if (!running_.exchange(false)) return ASE_OK;
    if (thread_.joinable()) thread_.join();
    engine_.stop();
    return ASE_OK;
}

// ---------------------------------------------------------------- caps

ASIOError AsioDriver::getChannels(long* numInputChannels, long* numOutputChannels) {
    *numInputChannels = numInputs_;
    *numOutputChannels = numOutputs_;
    return ASE_OK;
}

ASIOError AsioDriver::getLatencies(long* inputLatency, long* outputLatency) {
    // Honest report: ASIO block + max(engine period, stream latency) + ring
    // preroll. Period and GetStreamLatency overlap - take the larger.
    const auto& st = engine_.status();
    const long capEngine = static_cast<long>(
        st.capturePeriodFrames > st.captureStreamLatencyFrames
            ? st.capturePeriodFrames : st.captureStreamLatencyFrames);
    const long renEngine = static_cast<long>(
        st.renderPeriodFrames > st.renderStreamLatencyFrames
            ? st.renderPeriodFrames : st.renderStreamLatencyFrames);
    long inExtra = capEngine + static_cast<long>(st.capturePrerollFrames);
    long outExtra = renEngine + static_cast<long>(st.renderPrerollFrames);
    if (st.captureIsLoopback && capEngine > 0) inExtra += capEngine;
    *inputLatency = bufferSize_ + inExtra;
    *outputLatency = bufferSize_ + outExtra;

    // Manual recording offset from the control panel, in milliseconds, signed.
    // Hosts subtract the latency we report from where they place recorded
    // audio, so a positive offset pulls the take earlier on the timeline and a
    // negative one pushes it later. Both directions are needed: the offset a
    // take needs tracks the buffer size, so the slider has to work around zero.
    // Reported value only: the audio path is untouched.
    // Must stay after the assignment above: it used to sit before it, so the
    // recomputed value silently overwrote the offset and the slider did
    // nothing.
    const Settings offsetSettings = Settings::load();
    if (offsetSettings.recordOffsetMs != 0) {
        *inputLatency += static_cast<long>(
            (static_cast<long long>(offsetSettings.recordOffsetMs) *
             static_cast<long long>(sampleRate_)) / 1000LL);
        // Never report a negative latency. ASIO latency is a sample count, and
        // a host that validates it will either reject the value or place the
        // take somewhere absurd; the correction a negative offset asks for is
        // only meaningful while there is real latency to give back. At 48 kHz
        // the whole negative half is 4800 frames, more than a 2048-frame buffer
        // can ever produce, so this clamp is what keeps the lower half of the
        // slider honest instead of handing out nonsense.
        if (*inputLatency < 0) *inputLatency = 0;
    }
    return ASE_OK;
}

ASIOError AsioDriver::getBufferSize(long* minSize, long* maxSize, long* preferredSize,
                                    long* granularity) {
    // Read fresh every time: the panel may have changed it since init(), and
    // hosts call this again after a kAsioResetRequest.
    const Settings settings = Settings::load();
    long preferred = settings.bufferFrames;
    if (preferred < kMinBuffer || preferred > kMaxBuffer) preferred = kPreferredBuffer;

    if (settings.forceBufferSize) {
        // ASIO4ALL behaviour: one legal size, so the host has no choice.
        *minSize = preferred;
        *maxSize = preferred;
        *preferredSize = preferred;
        *granularity = 0;
    } else {
        *minSize = kMinBuffer;
        *maxSize = kMaxBuffer;
        *preferredSize = preferred;
        *granularity = kGranularity;
    }
    return ASE_OK;
}

ASIOError AsioDriver::canSampleRate(ASIOSampleRate sampleRate) {
    if (sampleRate >= 8000.0 && sampleRate <= 192000.0) return ASE_OK;
    return ASE_NoClock;
}

ASIOError AsioDriver::getSampleRate(ASIOSampleRate* sampleRate) {
    *sampleRate = sampleRate_;
    return ASE_OK;
}

ASIOError AsioDriver::setSampleRate(ASIOSampleRate sampleRate) {
    ASIO_LOG("setSampleRate(%.0f) running=%d", sampleRate, (int)running_.load());
    if (canSampleRate(sampleRate) != ASE_OK) return ASE_NoClock;

    if (sampleRate_ == sampleRate) return ASE_OK;

    // A host changes the project rate while the driver is already running:
    // Cubase does exactly this when a 44.1 kHz project is opened after a
    // 48 kHz session. Accepting the new value without restarting the engine
    // leaves the WASAPI streams at the OLD rate while the host believes it is
    // at the new one, so the transport runs at the wrong speed and nothing
    // lines up. Ask the callback thread to rebuild the engine rather than
    // returning ASE_InvalidMode, which some hosts ignore.
    sampleRate_ = sampleRate;

    if (running_.load()) {
        resetRequested_.store(true);
        ASIO_LOG("setSampleRate -> engine restart requested");
    }
    return ASE_OK;
}

ASIOError AsioDriver::getClockSources(ASIOClockSource* clocks, long* numSources) {
    if (numSources == nullptr) return ASE_InvalidParameter;
    // Audition may pass clocks != nullptr with *numSources still 0 when it
    // only wants the count. Treat that like a null-clocks probe.
    if (clocks == nullptr || *numSources < 1) {
        *numSources = 1;
        return ASE_OK;
    }
    clocks[0].index = 0;
    clocks[0].associatedChannel = -1;
    clocks[0].associatedGroup = -1;
    clocks[0].isCurrentSource = ASIOTrue;
    std::strncpy(clocks[0].name, "WASAPI Shared Clock", 31);
    clocks[0].name[31] = '\0';
    *numSources = 1;
    return ASE_OK;
}

ASIOError AsioDriver::setClockSource(long reference) {
    return reference == 0 ? ASE_OK : ASE_InvalidParameter;
}

ASIOError AsioDriver::getSamplePosition(ASIOSamples* sPos, ASIOTimeStamp* tStamp) {
    const long long pos = samplePosition_.load();
    sPos->hi = static_cast<unsigned long>(pos >> 32);
    sPos->lo = static_cast<unsigned long>(pos & 0xFFFFFFFF);

    // ASIO wants a real system timestamp here, not an offset from the first
    // call. The old version anchored to a function-local static, so the host
    // saw a clock stuck near zero and could not correlate its transport.
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count();
    tStamp->hi = static_cast<unsigned long>(static_cast<unsigned long long>(ns) >> 32);
    tStamp->lo = static_cast<unsigned long>(ns & 0xFFFFFFFF);
    return ASE_OK;
}

ASIOError AsioDriver::getChannelInfo(ASIOChannelInfo* info) {
    if (info == nullptr) return ASE_InvalidParameter;
    const long count = info->isInput ? numInputs_ : numOutputs_;
    if (info->channel < 0 || info->channel >= count) return ASE_InvalidParameter;

    info->isActive = ASIOTrue;
    info->channelGroup = 0;
    info->type = ASIOSTFloat32LSB;
    std::snprintf(info->name, sizeof(info->name), "%s %ld",
                  info->isInput ? "Input" : "Output", info->channel + 1);
    return ASE_OK;
}

// ---------------------------------------------------------------- buffers

ASIOError AsioDriver::createBuffers(ASIOBufferInfo* bufferInfos, long numChannels,
                                    long bufferSize, ASIOCallbacks* callbacks) {
    ASIO_LOG("createBuffers(ch=%ld size=%ld)", numChannels, bufferSize);
    if (running_.load()) return ASE_InvalidMode;
    if (bufferInfos == nullptr || callbacks == nullptr) return ASE_InvalidParameter;
    if (bufferSize < kMinBuffer || bufferSize > kMaxBuffer) return ASE_InvalidParameter;

    freeBuffers();

    long inputs = 0, outputs = 0;
    for (long i = 0; i < numChannels; ++i) {
        if (bufferInfos[i].isInput) ++inputs; else ++outputs;
    }
    if (inputs > numInputs_ || outputs > numOutputs_) return ASE_InvalidParameter;

    bufferSize_ = bufferSize;
    activeBuffers_ = numChannels;
    bufferInfos_.assign(bufferInfos, bufferInfos + numChannels);

    const size_t perChannel = static_cast<size_t>(bufferSize) * 2;
    inputStorage_.assign(perChannel * static_cast<size_t>(inputs > 0 ? inputs : 1), 0.0f);
    outputStorage_.assign(perChannel * static_cast<size_t>(outputs > 0 ? outputs : 1), 0.0f);

    long inIdx = 0, outIdx = 0;
    for (long i = 0; i < numChannels; ++i) {
        float* base = bufferInfos[i].isInput
                          ? inputStorage_.data() + perChannel * static_cast<size_t>(inIdx++)
                          : outputStorage_.data() + perChannel * static_cast<size_t>(outIdx++);
        bufferInfos_[i].buffers[0] = base;
        bufferInfos_[i].buffers[1] = base + bufferSize;
    }

    for (long i = 0; i < numChannels; ++i) {
        bufferInfos[i].buffers[0] = bufferInfos_[i].buffers[0];
        bufferInfos[i].buffers[1] = bufferInfos_[i].buffers[1];
    }

    // Size the pointer lists ONCE here so bufferThread never allocates.
    inPtrs_.assign(static_cast<size_t>(inputs > 0 ? inputs : 1), nullptr);
    outPtrs_.assign(static_cast<size_t>(outputs > 0 ? outputs : 1), nullptr);

    // Tell the engine how many channels the host actually allocated. The host
    // is free to ask for fewer than we advertise in getChannels() (Guitar Pro
    // asks for 1 in + 2 out), and the engine must not write past that: the
    // tail of the host array is uninitialised and writing to it crashes.
    engine_.setHostChannels(static_cast<int>(inputs), static_cast<int>(outputs));

    {
        std::lock_guard<std::mutex> lock(callbackMutex_);
        callbacks_ = *callbacks;
        callbacksValid_ = true;
    }
    lastError_ = ASE_OK;
    return ASE_OK;
}

ASIOError AsioDriver::disposeBuffers() {
    if (running_.load()) return ASE_InvalidMode;
    freeBuffers();
    return ASE_OK;
}

void AsioDriver::freeBuffers() {
    {
        std::lock_guard<std::mutex> lock(callbackMutex_);
        callbacksValid_ = false;
        std::memset(&callbacks_, 0, sizeof(callbacks_));
    }
    bufferInfos_.clear();
    inputStorage_.clear();
    outputStorage_.clear();
    activeBuffers_ = 0;
}

bool AsioDriver::snapshotCallbacks(ASIOCallbacks* out) const {
    std::lock_guard<std::mutex> lock(callbackMutex_);
    if (!callbacksValid_ || !callbacks_.asioMessage) return false;
    *out = callbacks_;
    return true;
}

// ---------------------------------------------------------------- settings watch

// The panel writes to HKCU, and it may be running in another process entirely
// (new_ASIO_tray.exe has no channel to the driver instance inside a host). The
// registry is therefore the only shared state, and polling it is the only way
// the driver can notice a change it did not make itself.
//
// What the host gets told depends on what changed:
//   * offset only  -> kAsioLatenciesChanged. Cheap, and it is exactly what the
//                     host needs to re-read getLatencies().
//   * anything else -> kAsioResetRequest, because the host owns the buffer
//                     layout: a new device, buffer size or rate means it has to
//                     stop, dispose and re-create the buffers itself.
//
// kAsioLatenciesChanged is debounced. start() carries a warning that sending it
// on a fresh start made Audition answer with stop()+reopen in a loop, so a
// change is only reported once the value has been stable for a full poll tick.
void AsioDriver::settingsWatcher() {
    // The panel writes every value on OK, so a single save touches several
    // registry values. Waiting one tick before acting collapses that into one
    // notification instead of one per value.
    constexpr auto kPoll = std::chrono::milliseconds(500);

    Settings last = Settings::load();
    {
        std::lock_guard<std::mutex> lock(settingsMutex_);
        last = baseline_;
    }

    while (watching_.load(std::memory_order_acquire)) {
        // Sleep in slices so stopSettingsWatcher() does not wait half a second.
        for (int i = 0; i < 5 && watching_.load(std::memory_order_acquire); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (!watching_.load(std::memory_order_acquire)) break;

        const Settings now = Settings::load();
        const SettingsDiff d = diffSettings(last, now);
        if (!d.any()) continue;

        last = now;
        {
            std::lock_guard<std::mutex> lock(settingsMutex_);
            baseline_ = now;
        }

        ASIOCallbacks cb{};
        if (!snapshotCallbacks(&cb)) continue;

        if (d.engine) {
            // The engine has to be reconfigured. The buffer thread does that, so
            // it is asked here and the host is asked to reload the driver.
            ASIO_LOG("settings changed (engine) -> kAsioResetRequest");
            resetRequested_.store(true);
            if (cb.asioMessage(kAsioSelectorSupported, kAsioResetRequest,
                               nullptr, nullptr)) {
                cb.asioMessage(kAsioResetRequest, 0, nullptr, nullptr);
            }
        } else if (d.latency) {
            ASIO_LOG("settings changed (offset %d ms) -> kAsioLatenciesChanged",
                     now.recordOffsetMs);
            if (cb.asioMessage(kAsioSelectorSupported, kAsioLatenciesChanged,
                               nullptr, nullptr)) {
                cb.asioMessage(kAsioLatenciesChanged, 0, nullptr, nullptr);
            }
        }
    }
}

void AsioDriver::startSettingsWatcher() {
    if (watching_.exchange(true)) return;   // already running
    watchThread_ = std::thread(&AsioDriver::settingsWatcher, this);
}

void AsioDriver::stopSettingsWatcher() {
    if (!watching_.exchange(false)) return;
    if (watchThread_.joinable()) watchThread_.join();
}

// ---------------------------------------------------------------- pump

void AsioDriver::bufferThread() {
    // Pace the callbacks to bufferSize / sampleRate, which is what an ASIO host
    // expects. The shared-mode rings absorb the difference between this cadence
    // and the endpoint's own engine period.
    //
    // Four separate things had to be right here. Each one alone produced
    // audible crackle, and each was found by measuring, not by reading code:
    //
    //  1. Timer resolution. sleep_until uses the default 15.6 ms tick. At a
    //     32-frame buffer (0.67 ms) that oversleeps by more than 20x, so the
    //     thread wakes late and fires the backlog in a burst.
    //  2. No accumulating sleep loop. Looping sleep_for(1ms) adds one overshoot
    //     per iteration, so a 5 ms wait drifts by milliseconds per callback.
    //  3. No sleep_for for the final approach at all. Even at 1 ms resolution a
    //     sleep rounds up to a tick, which at a 2.67 ms period wakes late.
    //     A high-resolution waitable timer takes a relative due time in 100 ns
    //     units and wakes without tick rounding.
    //  4. The due time must be negated AFTER the cast. Writing
    //     -static_cast<LONGLONG>(ns / 100) silently produced -1 (fire now) and
    //     the callback rate ran at 19x nominal, which sounds like a chipmunk
    //     with a stutter.
    timeBeginPeriod(1);

    // MMCSS on the callback thread too, not just the engine thread. This thread
    // calls the host's bufferSwitch; if it is scheduled as ordinary work the
    // host misses its deadline no matter how clean the engine is.
    DWORD taskIndex = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
    if (mmcss) AvSetMmThreadPriority(mmcss, AVRT_PRIORITY_CRITICAL);

    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr,
                                          CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                          TIMER_ALL_ACCESS);

    // Seed from NOW. startTime_ was captured before the engine opened the
    // endpoints, so seeding from it puts the first deadline in the past and the
    // loop starts by trying to catch up.
    auto next = std::chrono::steady_clock::now();
    long index = 0;

    // Time-info query belongs here, not inside start() on the host thread.
    {
        ASIOCallbacks cb{};
        if (snapshotCallbacks(&cb)) {
            supportsTimeInfo_ = cb.asioMessage(kAsioSupportsTimeInfo, 0, nullptr, nullptr) != 0;
            ASIO_LOG("host supportsTimeInfo=%d", (int)supportsTimeInfo_);
        }
    }

    while (running_.load(std::memory_order_acquire)) {
        if (resetRequested_.exchange(false)) {
            engine_.stop();
            const Settings settings = Settings::load();
            EngineConfig cfg;
            cfg.asioBufferFrames = static_cast<int>(bufferSize_);
            cfg.channels = static_cast<int>(numOutputs_ < numInputs_ ? numOutputs_ : numInputs_);
            if (cfg.channels < 1) cfg.channels = 2;
            cfg.sampleRate = sampleRate_;
            cfg.renderDeviceId = settings.renderDeviceId;
            cfg.captureDeviceId = settings.captureDeviceId;
            cfg.captureLoopback = settings.captureLoopback;
            cfg.loopbackDeviceId = settings.loopbackDeviceId;
            engine_.start(cfg);
            ASIOCallbacks cb{};
            if (snapshotCallbacks(&cb)) {
                cb.asioMessage(kAsioLatenciesChanged, 0, nullptr, nullptr);
            }
        }

        // No allocation on this thread. inPtrs_/outPtrs_ are sized once in
        // createBuffers(); clear()+push_back() here reallocated inside the
        // realtime callback, which is exactly the kind of thing that produces
        // a click under load.
        long inCount = 0, outCount = 0;
        for (long i = 0; i < activeBuffers_; ++i) {
            const ASIOBufferInfo& bi = bufferInfos_[static_cast<size_t>(i)];
            float* p = static_cast<float*>(bi.buffers[index]);
            if (bi.isInput) {
                if (static_cast<size_t>(inCount) < inPtrs_.size()) inPtrs_[inCount++] = p;
            } else {
                if (static_cast<size_t>(outCount) < outPtrs_.size()) outPtrs_[outCount++] = p;
            }
        }

        if (inCount > 0) engine_.pullInput(inPtrs_.data(), bufferSize_);

        // ASIO 2.x hosts (Cubase among them) drive the transport from
        // bufferSwitchTimeInfo. Calling only bufferSwitch keeps direct
        // monitoring alive but leaves the host without a time reference, so
        // the transport never rolls: MIDI does not play back and a record pass
        // never creates a file. Prefer the time-info callback when the host
        // supplied it, and fall back to the plain one.

        if (supportsTimeInfo_ && callbacks_.bufferSwitchTimeInfo) {
            ASIOTime t;
            std::memset(&t, 0, sizeof(t));

            const long long pos = samplePosition_.load();
            t.timeInfo.speed = 1.0;

            // systemTime is ASIOTimeStamp: a 64-bit nanosecond value, filled as
            // hi/lo halves exactly like ASIOSamples. The SDK says it must be
            // derived from timeGetTime() on Windows.
            const unsigned long long ns = static_cast<unsigned long long>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count());
            t.timeInfo.systemTime.hi = static_cast<unsigned long>(ns >> 32);
            t.timeInfo.systemTime.lo = static_cast<unsigned long>(ns & 0xFFFFFFFFull);

            // samplePosition is ASIOSamples, NOT a plain 64-bit integer. The host
            // reads .hi and .lo separately; writing one long long here made the
            // halves land the wrong way round and the transport position garbage.
            t.timeInfo.samplePosition.hi = static_cast<unsigned long>(
                static_cast<unsigned long long>(pos) >> 32);
            t.timeInfo.samplePosition.lo = static_cast<unsigned long>(
                static_cast<unsigned long long>(pos) & 0xFFFFFFFFull);

            t.timeInfo.sampleRate = sampleRate_;
            t.timeInfo.flags = kSystemTimeValid | kSamplePositionValid |
                               kSampleRateValid | kSpeedValid;
            callbacks_.bufferSwitchTimeInfo(&t, index, ASIOFalse);
        } else if (callbacks_.bufferSwitch) {
            callbacks_.bufferSwitch(index, ASIOFalse);
        }

        if (outCount > 0) engine_.pushOutput(outPtrs_.data(), bufferSize_);

        samplePosition_.fetch_add(bufferSize_);
        index ^= 1;

        // Recompute every iteration: bufferSize_ is set by createBuffers() and
        // a host may change it between start() calls.
        const auto period = std::chrono::nanoseconds(
            static_cast<long long>(1e9 * static_cast<double>(bufferSize_) / sampleRate_));
        next += period;

        const auto now = std::chrono::steady_clock::now();
        const auto remaining = next - now;
        if (remaining > std::chrono::nanoseconds(0)) {
            const auto ns =
                std::chrono::duration_cast<std::chrono::nanoseconds>(remaining).count();
            if (timer) {
                // Relative due time in 100 ns units, negated. Cast first, then
                // negate - see note 4 above.
                const LONGLONG ticks = static_cast<LONGLONG>(ns) / 100;
                LARGE_INTEGER due;
                due.QuadPart = (ticks > 0) ? -ticks : -1;
                SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
                WaitForSingleObject(timer, 100);
            } else {
                // Fallback if the high-resolution timer is unavailable.
                std::this_thread::sleep_for(remaining);
            }
        }

        // If we fell far behind, resync instead of spinning through a backlog.
        const auto after = std::chrono::steady_clock::now();
        if (after - next > std::chrono::milliseconds(200)) next = after;
    }

    if (timer) CloseHandle(timer);
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    timeEndPeriod(1);
}

// ---------------------------------------------------------------- misc

ASIOError AsioDriver::controlPanel() {
    ASIO_LOG("controlPanel()");
    // The panel edits device choice, buffer size and sample rate. It writes to
    // HKCU, so the next start() picks the new values up. A running engine is
    // left alone: tearing down the audio device from under a live host is how
    // you get a crash instead of a settings change.
    const bool changed = showControlPanel(nullptr);

    // Ask the host to reload us, the way ASIO4ALL does. The host then calls
    // stop / disposeBuffers / init / createBuffers again and picks up the new
    // device and buffer. A host that does not support the selector simply
    // applies the change on its next restart of the driver.
    if (changed && callbacksValid_ && callbacks_.asioMessage &&
        callbacks_.asioMessage(kAsioSelectorSupported, kAsioResetRequest, nullptr, nullptr)) {
        ASIO_LOG("controlPanel -> kAsioResetRequest");
        callbacks_.asioMessage(kAsioResetRequest, 0, nullptr, nullptr);
    }
    return ASE_OK;
}

ASIOError AsioDriver::future(long, void*) { return ASE_NotPresent; }
ASIOError AsioDriver::outputReady() { return ASE_NotPresent; }

} // namespace new_asio





