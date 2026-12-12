// Settings.h - persisted driver settings (device choice, buffer, rate).
//
// Stored under HKCU\SOFTWARE\new_ASIO so the panel works without elevation and
// every host on the machine sees the same configuration.
#pragma once

#include <windows.h>
#include <string>

namespace new_asio {

struct Settings {
    // Empty id means "whatever Windows has as default for that direction".
    std::wstring renderDeviceId;
    std::wstring captureDeviceId;

    // Loopback: feed the ASIO inputs with what is PLAYING on an output
    // endpoint (the browser, a player, anything) instead of with a
    // microphone. loopbackDeviceId is a RENDER endpoint id; empty means the
    // Windows default output.
    bool captureLoopback = false;
    std::wstring loopbackDeviceId;

    int bufferFrames = 256;
    // Prefer 256; do not force - let the host raise it if it needs stability.
    bool forceBufferSize = false;
    double sampleRate = 48000.0;

    // Extra recording latency reported to the host, in milliseconds
    // (-100..+100, 5 ms steps). Hosts subtract the latency we report from
    // where they place recorded audio, so a positive value pulls the recording
    // earlier on the timeline and a negative one pushes it later. Both
    // directions matter because the offset a take needs depends on the buffer
    // size: a bigger buffer lands later, a smaller one earlier, so the slider
    // has to move around zero instead of only up from it. Reported value only:
    // the audio path itself is untouched.
    int recordOffsetMs = 0;

    static Settings load();
    void save() const;
};

// What changed between two snapshots, so the driver knows how to react. The
// distinction matters: a latency change only needs kAsioLatenciesChanged, while
// a device, buffer or rate change needs the host to reload the driver, because
// the host owns the buffer layout and has to re-create it.
struct SettingsDiff {
    bool latency = false;   // recordOffsetMs changed
    bool engine = false;    // something the engine was configured with changed
    bool any() const { return latency || engine; }
};

SettingsDiff diffSettings(const Settings& before, const Settings& after);

} // namespace new_asio
