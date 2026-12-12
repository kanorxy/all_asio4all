// list_sessions.cpp - what is playing on an endpoint, per application.
//
// Diagnostic for the "mixer" idea: enumerates the audio sessions that Windows
// has on a render endpoint and prints, per session, the owning process, the
// per-app volume, the mute flag and the current peak level.
//
// The endpoint is the one the driver is configured to render to
// (HKCU\SOFTWARE\new_ASIO\RenderDevice), falling back to the Windows default
// output. That matters: sessions live on an endpoint, so a mixer has to look at
// the same endpoint the driver taps, not at "the system".
//
// Build (standalone, not part of build.ps1):
//   g++ -std=c++17 -O2 -o list_sessions.exe src\list_sessions.cpp ^
//       -lole32 -luuid -static -static-libgcc -static-libstdc++
#include <windows.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <cstdio>
#include <string>

// MinGW-w64 ships audiopolicy.h/endpointvolume.h with only a FORWARD
// declaration of IAudioMeterInformation: the interface body and its vtable are
// missing, so calling GetPeakValue() fails to compile with "incomplete type".
// The interface is stable and documented (IUnknown + four methods, in this
// order), so declaring it here is enough and keeps the build on MinGW instead
// of dragging in MSVC. If a future MinGW defines it, this block is skipped.
#ifndef __IAudioMeterInformation_INTERFACE_DEFINED__
#define __IAudioMeterInformation_INTERFACE_DEFINED__
MIDL_INTERFACE("C02216F6-8C67-4B5B-9D00-D008E73E0064")
IAudioMeterInformation : public IUnknown {
public:
    virtual HRESULT STDMETHODCALLTYPE GetPeakValue(float* pfPeak) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetMeteringChannelCount(UINT* pnChannelCount) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetChannelsPeakValues(UINT32 u32ChannelCount,
                                                            float* afPeakValues) = 0;
    virtual HRESULT STDMETHODCALLTYPE QueryHardwareSupport(DWORD* pdwHardwareSupportMask) = 0;
};
#endif

// __uuidof() on a MinGW interface resolves through this declaration; without it
// the link fails on __mingw_uuidof<IAudioMeterInformation>().
__CRT_UUID_DECL(IAudioMeterInformation, 0xC02216F6, 0x8C67, 0x4B5B, 0x9D,0x00, 0xD0,0x08,0xE7,0x3E,0x00,0x64)

static std::string U8(const wchar_t* w) {
    if (!w) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string s(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    return s;
}

static std::wstring RegRenderDevice() {
    std::wstring out;
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"SOFTWARE\\new_ASIO", 0, KEY_READ, &k) != ERROR_SUCCESS)
        return out;
    wchar_t buf[512] = {};
    DWORD cb = sizeof(buf) - sizeof(wchar_t);
    DWORD type = 0;
    if (RegQueryValueExW(k, L"RenderDevice", nullptr, &type,
                         reinterpret_cast<LPBYTE>(buf), &cb) == ERROR_SUCCESS &&
        type == REG_SZ) {
        out.assign(buf);
    }
    RegCloseKey(k);
    return out;
}

static std::wstring ProcessImage(DWORD pid) {
    if (pid == 0) return std::wstring();
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return std::wstring();
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD n = static_cast<DWORD>(sizeof(buf) / sizeof(wchar_t));
    std::wstring out;
    if (QueryFullProcessImageNameW(h, 0, buf, &n)) out.assign(buf, n);
    CloseHandle(h);
    return out;
}

static std::wstring BaseName(const std::wstring& path) {
    const size_t p = path.find_last_of(L"\\/");
    return (p == std::wstring::npos) ? path : path.substr(p + 1);
}

static const char* StateName(AudioSessionState s) {
    switch (s) {
        case AudioSessionStateActive:   return "active";
        case AudioSessionStateInactive: return "idle";
        case AudioSessionStateExpired:  return "expired";
    }
    return "?";
}

int main() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    IMMDeviceEnumerator* en = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator), (void**)&en)) || !en) {
        std::printf("no device enumerator\n");
        return 1;
    }

    IMMDevice* dev = nullptr;
    const std::wstring wanted = RegRenderDevice();
    if (!wanted.empty()) {
        if (FAILED(en->GetDevice(wanted.c_str(), &dev))) dev = nullptr;
    }
    if (!dev) {
        if (FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) || !dev) {
            std::printf("no render endpoint\n");
            en->Release();
            CoUninitialize();
            return 1;
        }
    }

    IPropertyStore* ps = nullptr;
    std::wstring friendly;
    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps)) && ps) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR)
            friendly = v.pwszVal;
        PropVariantClear(&v);
        ps->Release();
    }
    std::printf("endpoint: %s%s\n\n", U8(friendly.c_str()).c_str(),
                wanted.empty() ? "  (Windows default)" : "  (driver RenderDevice)");

    IAudioSessionManager2* mgr = nullptr;
    if (FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                             (void**)&mgr)) || !mgr) {
        std::printf("no session manager (endpoint has no audio engine sessions)\n");
        dev->Release();
        en->Release();
        CoUninitialize();
        return 1;
    }

    IAudioSessionEnumerator* list = nullptr;
    if (FAILED(mgr->GetSessionEnumerator(&list)) || !list) {
        std::printf("no session enumerator\n");
        mgr->Release();
        dev->Release();
        en->Release();
        CoUninitialize();
        return 1;
    }

    int count = 0;
    list->GetCount(&count);
    std::printf("%-8s %-6s %-34s %7s %5s %7s\n",
                "state", "pid", "application", "volume", "mute", "peak");
    std::printf("%s\n", std::string(74, '-').c_str());

    for (int i = 0; i < count; ++i) {
        IAudioSessionControl* ctl = nullptr;
        if (FAILED(list->GetSession(i, &ctl)) || !ctl) continue;

        IAudioSessionControl2* ctl2 = nullptr;
        ctl->QueryInterface(__uuidof(IAudioSessionControl2), (void**)&ctl2);

        DWORD pid = 0;
        BOOL systemSounds = FALSE;
        if (ctl2) {
            ctl2->GetProcessId(&pid);
            systemSounds = (ctl2->IsSystemSoundsSession() == S_OK);
        }

        std::wstring exe = BaseName(ProcessImage(pid));
        if (exe.empty()) exe = systemSounds ? L"<system sounds>" : L"<unknown>";

        AudioSessionState st = AudioSessionStateInactive;
        ctl->GetState(&st);

        float vol = -1.0f;
        BOOL mute = FALSE;
        ISimpleAudioVolume* volCtl = nullptr;
        if (SUCCEEDED(ctl->QueryInterface(__uuidof(ISimpleAudioVolume), (void**)&volCtl)) && volCtl) {
            volCtl->GetMasterVolume(&vol);
            volCtl->GetMute(&mute);
            volCtl->Release();
        }

        float peak = -1.0f;
        IAudioMeterInformation* meter = nullptr;
        if (SUCCEEDED(ctl->QueryInterface(__uuidof(IAudioMeterInformation), (void**)&meter)) && meter) {
            meter->GetPeakValue(&peak);
            meter->Release();
        }

        char volBuf[16] = "--";
        char peakBuf[16] = "--";
        if (vol >= 0.0f) std::snprintf(volBuf, sizeof(volBuf), "%6.0f%%", vol * 100.0f);
        if (peak >= 0.0f) std::snprintf(peakBuf, sizeof(peakBuf), "%6.1f%%", peak * 100.0f);

        std::printf("%-8s %-6lu %-34s %7s %5s %7s\n",
                    StateName(st), static_cast<unsigned long>(pid),
                    U8(exe.c_str()).c_str(), volBuf, mute ? "yes" : "no", peakBuf);

        if (ctl2) ctl2->Release();
        ctl->Release();
    }

    std::printf("\n%d session(s)\n", count);

    list->Release();
    mgr->Release();
    dev->Release();
    en->Release();
    CoUninitialize();
    return 0;
}
