#include "Settings.h"

namespace new_asio {
namespace {

const wchar_t* kKeyPath = L"SOFTWARE\\new_ASIO";

std::wstring readString(HKEY key, const wchar_t* name) {
    wchar_t buf[2048];
    DWORD size = sizeof(buf);
    DWORD type = 0;
    if (RegQueryValueExW(key, name, nullptr, &type,
                         reinterpret_cast<LPBYTE>(buf), &size) != ERROR_SUCCESS)
        return std::wstring();
    if (type != REG_SZ) return std::wstring();
    return std::wstring(buf);
}

DWORD readDword(HKEY key, const wchar_t* name, DWORD fallback) {
    DWORD value = 0;
    DWORD size = sizeof(value);
    DWORD type = 0;
    if (RegQueryValueExW(key, name, nullptr, &type,
                         reinterpret_cast<LPBYTE>(&value), &size) != ERROR_SUCCESS)
        return fallback;
    if (type != REG_DWORD) return fallback;
    return value;
}

} // namespace

Settings Settings::load() {
    Settings s;

    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kKeyPath, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return s;

    s.renderDeviceId = readString(key, L"RenderDevice");
    s.captureDeviceId = readString(key, L"CaptureDevice");
    s.loopbackDeviceId = readString(key, L"LoopbackDevice");
    s.captureLoopback = readDword(key, L"CaptureLoopback", 0) != 0;

    const DWORD buf = readDword(key, L"BufferFrames", static_cast<DWORD>(s.bufferFrames));
    if (buf >= 32 && buf <= 2048) s.bufferFrames = static_cast<int>(buf);

    const DWORD rate = readDword(key, L"SampleRate", static_cast<DWORD>(s.sampleRate));
    if (rate >= 8000 && rate <= 192000) s.sampleRate = static_cast<double>(rate);

    s.forceBufferSize = readDword(key, L"ForceBufferSize", 0) != 0;

    // Signed on purpose: the offset runs both ways. Stored as a DWORD, so a
    // negative value comes back as its two's-complement bit pattern and has to
    // be reinterpreted here. The old range check (<= 500) silently dropped
    // every negative value, which made the lower half of the slider do nothing.
    const DWORD offsetRaw = readDword(key, L"RecordOffsetMs", 0);
    const int offsetMs = static_cast<int>(offsetRaw);
    if (offsetMs >= -100 && offsetMs <= 100) s.recordOffsetMs = offsetMs;

    RegCloseKey(key);
    return s;
}

SettingsDiff diffSettings(const Settings& before, const Settings& after) {
    SettingsDiff d;
    d.latency = before.recordOffsetMs != after.recordOffsetMs;
    d.engine =
        before.renderDeviceId != after.renderDeviceId ||
        before.captureDeviceId != after.captureDeviceId ||
        before.captureLoopback != after.captureLoopback ||
        before.loopbackDeviceId != after.loopbackDeviceId ||
        before.bufferFrames != after.bufferFrames ||
        before.forceBufferSize != after.forceBufferSize ||
        // Stored as a DWORD, so compare the integer the registry holds rather
        // than the double, which never carries a fraction here.
        static_cast<int>(before.sampleRate) != static_cast<int>(after.sampleRate);
    return d;
}

void Settings::save() const {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kKeyPath, 0, nullptr, 0,
                        KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return;

    RegSetValueExW(key, L"RenderDevice", 0, REG_SZ,
                   reinterpret_cast<const BYTE*>(renderDeviceId.c_str()),
                   static_cast<DWORD>((renderDeviceId.size() + 1) * sizeof(wchar_t)));

    RegSetValueExW(key, L"CaptureDevice", 0, REG_SZ,
                   reinterpret_cast<const BYTE*>(captureDeviceId.c_str()),
                   static_cast<DWORD>((captureDeviceId.size() + 1) * sizeof(wchar_t)));

    RegSetValueExW(key, L"LoopbackDevice", 0, REG_SZ,
                   reinterpret_cast<const BYTE*>(loopbackDeviceId.c_str()),
                   static_cast<DWORD>((loopbackDeviceId.size() + 1) * sizeof(wchar_t)));

    const DWORD loopbackFlag = captureLoopback ? 1u : 0u;
    RegSetValueExW(key, L"CaptureLoopback", 0, REG_DWORD,
                   reinterpret_cast<const BYTE*>(&loopbackFlag), sizeof(loopbackFlag));

    const DWORD buf = static_cast<DWORD>(bufferFrames);
    RegSetValueExW(key, L"BufferFrames", 0, REG_DWORD,
                   reinterpret_cast<const BYTE*>(&buf), sizeof(buf));

    const DWORD rate = static_cast<DWORD>(sampleRate);
    RegSetValueExW(key, L"SampleRate", 0, REG_DWORD,
                   reinterpret_cast<const BYTE*>(&rate), sizeof(rate));

    const DWORD force = forceBufferSize ? 1u : 0u;
    RegSetValueExW(key, L"ForceBufferSize", 0, REG_DWORD,
                   reinterpret_cast<const BYTE*>(&force), sizeof(force));

    const DWORD offsetMs = static_cast<DWORD>(recordOffsetMs);
    RegSetValueExW(key, L"RecordOffsetMs", 0, REG_DWORD,
                   reinterpret_cast<const BYTE*>(&offsetMs), sizeof(offsetMs));

    RegCloseKey(key);
}

} // namespace new_asio
