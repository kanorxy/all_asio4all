// list_endpoints.cpp - prints every audio endpoint with its id, name and state,
// and marks which one Windows currently uses as default.
//
// Needed because the driver stores a device id in the registry, and when that id
// no longer matches the default endpoint the driver silently writes somewhere
// else. Comparing "what the driver has saved" against "what is actually default"
// is the only reliable way to catch that.
#include <windows.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <cstdio>
#include <string>

static std::string WideToUtf8(const wchar_t* w) {
    if (!w) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string s(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    return s;
}

static std::string Friendly(IMMDevice* d) {
    IPropertyStore* ps = nullptr;
    std::string out;
    if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps)) && ps) {
        PROPVARIANT v; PropVariantInit(&v);
        if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR)
            out = WideToUtf8(v.pwszVal);
        PropVariantClear(&v);
        ps->Release();
    }
    return out;
}

static std::string IdOf(IMMDevice* d) {
    LPWSTR id = nullptr;
    std::string out;
    if (SUCCEEDED(d->GetId(&id)) && id) { out = WideToUtf8(id); CoTaskMemFree(id); }
    return out;
}

static void dump(IMMDeviceEnumerator* en, EDataFlow flow, const char* label) {
    std::printf("=== %s ===\n", label);

    IMMDevice* def = nullptr;
    std::string defId;
    if (SUCCEEDED(en->GetDefaultAudioEndpoint(flow, eConsole, &def)) && def) {
        defId = IdOf(def);
        std::printf("DEFAULT : %s\n          %s\n", Friendly(def).c_str(), defId.c_str());
        def->Release();
    } else {
        std::printf("DEFAULT : (none)\n");
    }

    IMMDeviceCollection* col = nullptr;
    if (FAILED(en->EnumAudioEndpoints(flow, DEVICE_STATEMASK_ALL, &col)) || !col) {
        std::printf("  (enumeration failed)\n\n");
        return;
    }
    UINT n = 0;
    col->GetCount(&n);
    for (UINT i = 0; i < n; ++i) {
        IMMDevice* d = nullptr;
        if (FAILED(col->Item(i, &d)) || !d) continue;
        DWORD st = 0;
        d->GetState(&st);
        const std::string id = IdOf(d);
        const char* state = (st == DEVICE_STATE_ACTIVE) ? "ACTIVE"
                          : (st == DEVICE_STATE_DISABLED) ? "disabled"
                          : (st == DEVICE_STATE_NOTPRESENT) ? "not-present"
                          : (st == DEVICE_STATE_UNPLUGGED) ? "unplugged" : "?";
        std::printf("  [%s] %-28s %s%s\n", state, Friendly(d).c_str(), id.c_str(),
                    id == defId ? "   <-- DEFAULT" : "");
        d->Release();
    }
    col->Release();
    std::printf("\n");
}

int main() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* en = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator), (void**)&en)) || !en) {
        std::printf("no device enumerator\n");
        return 1;
    }
    dump(en, eRender, "RENDER (outputs)");
    dump(en, eCapture, "CAPTURE (inputs)");
    en->Release();
    CoUninitialize();
    return 0;
}
