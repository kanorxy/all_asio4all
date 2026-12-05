// ControlPanel.cpp - device picker + buffer/rate settings, ASIO4ALL style.
//
// Plain Win32 so the DLL keeps its "no extra dependencies" promise: no Qt, no
// MFC, no resource file. Every control is created at runtime.
#include "ControlPanel.h"
#include "Settings.h"

#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <shellapi.h>
#include <cwchar>
#include <string>
#include <vector>

namespace new_asio {
namespace {

// Control ids. Stable: the test harness drives the panel through them.
enum : int {
    kIdRender = 101,
    kIdCapture = 102,
    kIdBuffer = 103,
    kIdRate = 104,
    kIdForceBuffer = 105,
    kIdSoundCpl = 106,
    kIdLoopback = 107,
    kIdLoopbackDevice = 108,
    kIdRenderInfo = 201,
    kIdCaptureInfo = 202,
    kIdLatencyInfo = 203,
};

const int kBufferSizes[] = {32, 64, 128, 256, 512, 1024, 2048};
const int kRates[] = {44100, 48000, 88200, 96000, 176400, 192000};
const int kBufferCount = static_cast<int>(sizeof(kBufferSizes) / sizeof(kBufferSizes[0]));
const int kRateCount = static_cast<int>(sizeof(kRates) / sizeof(kRates[0]));

const wchar_t* kClassName = L"new_ASIO_ControlPanel";

struct DeviceEntry {
    std::wstring id;
    std::wstring name;
};

struct PanelState {
    Settings settings;
    std::vector<DeviceEntry> renderDevices;
    std::vector<DeviceEntry> captureDevices;
    HWND hwnd = nullptr;
    HFONT font = nullptr;
    bool accepted = false;
};

template <class T> void safeRelease(T*& p) {
    if (p) { p->Release(); p = nullptr; }
}

// The window class must belong to THIS DLL, not to the host exe. A class
// registered on the exe's HINSTANCE outlives an unloaded driver and keeps a
// window procedure pointer into freed code: the second panel open after the
// host reloads the driver would jump into garbage.
HINSTANCE dllInstance() {
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&dllInstance), &module);
    return module;
}

std::wstring friendlyName(IMMDevice* device) {
    IPropertyStore* store = nullptr;
    std::wstring result;
    if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &store)) && store) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &v)) &&
            v.vt == VT_LPWSTR && v.pwszVal) {
            result = v.pwszVal;
        }
        PropVariantClear(&v);
        store->Release();
    }
    return result;
}

IMMDeviceEnumerator* createEnumerator() {
    IMMDeviceEnumerator* enumerator = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator),
                                reinterpret_cast<void**>(&enumerator))))
        return nullptr;
    return enumerator;
}

void enumerate(EDataFlow flow, std::vector<DeviceEntry>& out) {
    out.clear();
    IMMDeviceEnumerator* enumerator = createEnumerator();
    if (!enumerator) return;

    IMMDeviceCollection* collection = nullptr;
    if (SUCCEEDED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &collection)) &&
        collection) {
        UINT count = 0;
        collection->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
            IMMDevice* device = nullptr;
            if (FAILED(collection->Item(i, &device)) || !device) continue;
            DeviceEntry entry;
            LPWSTR id = nullptr;
            if (SUCCEEDED(device->GetId(&id)) && id) {
                entry.id = id;
                CoTaskMemFree(id);
            }
            entry.name = friendlyName(device);
            if (entry.name.empty()) entry.name = L"(unnamed device)";
            if (!entry.id.empty()) out.push_back(entry);
            device->Release();
        }
        collection->Release();
    }
    enumerator->Release();
}

// One line under each device list: what the engine will actually open.
// Empty id resolves the Windows default, exactly like WasapiEngine does.
std::wstring describeDevice(EDataFlow flow, const std::wstring& id) {
    IMMDeviceEnumerator* enumerator = createEnumerator();
    if (!enumerator) return L"Audio service unavailable";

    IMMDevice* device = nullptr;
    if (!id.empty() && FAILED(enumerator->GetDevice(id.c_str(), &device))) device = nullptr;
    if (!device && FAILED(enumerator->GetDefaultAudioEndpoint(flow, eConsole, &device)))
        device = nullptr;

    std::wstring text;
    if (!device) {
        text = (flow == eCapture) ? L"No input device: driver runs output-only"
                                  : L"No output device found";
    } else {
        const std::wstring name = friendlyName(device);
        IAudioClient* client = nullptr;
        WAVEFORMATEX* format = nullptr;
        wchar_t buf[512];
        if (SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                       reinterpret_cast<void**>(&client))) &&
            client && SUCCEEDED(client->GetMixFormat(&format)) && format) {
            std::swprintf(buf, 512, L"%ls  -  %u ch, %lu Hz, shared mode", name.c_str(),
                          static_cast<unsigned>(format->nChannels),
                          static_cast<unsigned long>(format->nSamplesPerSec));
            CoTaskMemFree(format);
        } else {
            std::swprintf(buf, 512, L"%ls  -  format unavailable", name.c_str());
        }
        text = buf;
        safeRelease(client);
        device->Release();
    }
    enumerator->Release();
    return text;
}

int indexOfDevice(const std::vector<DeviceEntry>& list, const std::wstring& id) {
    for (size_t i = 0; i < list.size(); ++i)
        if (list[i].id == id) return static_cast<int>(i);
    return -1;
}

HWND item(HWND hwnd, int id) { return GetDlgItem(hwnd, id); }

int comboSel(HWND hwnd, int id) {
    return static_cast<int>(SendMessageW(item(hwnd, id), CB_GETCURSEL, 0, 0));
}

// Combo index 0 is "Default", then one entry per device.
void fillDeviceCombo(HWND combo, const std::vector<DeviceEntry>& list, const std::wstring& id) {
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Default (follow Windows)"));
    for (const DeviceEntry& d : list)
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(d.name.c_str()));
    const int found = indexOfDevice(list, id);
    // A saved device that is gone (unplugged, disabled) shows as Default,
    // which is also what the engine falls back to.
    SendMessageW(combo, CB_SETCURSEL, found >= 0 ? found + 1 : 0, 0);
}

std::wstring selectedDeviceId(HWND hwnd, int id, const std::vector<DeviceEntry>& list) {
    const int sel = comboSel(hwnd, id);
    if (sel <= 0 || static_cast<size_t>(sel - 1) >= list.size()) return std::wstring();
    return list[static_cast<size_t>(sel - 1)].id;
}

int selectedBuffer(HWND hwnd) {
    const int sel = comboSel(hwnd, kIdBuffer);
    return (sel >= 0 && sel < kBufferCount) ? kBufferSizes[sel] : 128;
}

int selectedRate(HWND hwnd) {
    const int sel = comboSel(hwnd, kIdRate);
    return (sel >= 0 && sel < kRateCount) ? kRates[sel] : 48000;
}

void refreshInfo(PanelState* s) {
    HWND h = s->hwnd;
    SetWindowTextW(item(h, kIdRenderInfo),
                   describeDevice(eRender, selectedDeviceId(h, kIdRender, s->renderDevices)).c_str());

    // The input line has to describe what the engine will REALLY open. With
    // loopback on, that is an output endpoint tapped in loopback mode, not the
    // microphone, and showing the mic here would be a lie.
    const bool loopback =
        SendMessageW(item(h, kIdLoopback), BM_GETCHECK, 0, 0) == BST_CHECKED;
    if (loopback) {
        const std::wstring id = selectedDeviceId(h, kIdLoopbackDevice, s->renderDevices);
        std::wstring text = describeDevice(eRender, id);
        text += L"  [loopback: records what is playing]";
        SetWindowTextW(item(h, kIdCaptureInfo), text.c_str());
    } else {
        SetWindowTextW(item(h, kIdCaptureInfo),
                       describeDevice(eCapture,
                                      selectedDeviceId(h, kIdCapture, s->captureDevices)).c_str());
    }

    // Only arithmetic we can stand behind: the ASIO buffer itself. The shared
    // engine adds its own period on top (about 10 ms per direction on typical
    // onboard hardware), which the host reads from getLatencies().
    const int frames = selectedBuffer(h);
    const int rate = selectedRate(h);
    const int tenthsMs = static_cast<int>((frames * 10000LL) / rate);
    wchar_t buf[256];
    std::swprintf(buf, 256,
                  L"ASIO buffer: %d samples = %d.%d ms at %d Hz, plus the Windows engine period.",
                  frames, tenthsMs / 10, tenthsMs % 10, rate);
    SetWindowTextW(item(h, kIdLatencyInfo), buf);
}

// Loopback only makes sense against an output endpoint, so the input device
// combo and the loopback device combo are mutually exclusive: whichever mode
// is active is enabled, the other is greyed out. Without this the panel shows
// two live device pickers and it is impossible to tell which one wins.
void updateModeEnablement(PanelState* s) {
    HWND h = s->hwnd;
    const bool loopback =
        SendMessageW(item(h, kIdLoopback), BM_GETCHECK, 0, 0) == BST_CHECKED;
    EnableWindow(item(h, kIdCapture), loopback ? FALSE : TRUE);
    EnableWindow(item(h, kIdLoopbackDevice), loopback ? TRUE : FALSE);
}

void accept(PanelState* s) {
    HWND h = s->hwnd;
    s->settings.renderDeviceId = selectedDeviceId(h, kIdRender, s->renderDevices);
    s->settings.captureDeviceId = selectedDeviceId(h, kIdCapture, s->captureDevices);
    s->settings.captureLoopback =
        SendMessageW(item(h, kIdLoopback), BM_GETCHECK, 0, 0) == BST_CHECKED;
    s->settings.loopbackDeviceId =
        selectedDeviceId(h, kIdLoopbackDevice, s->renderDevices);
    s->settings.bufferFrames = selectedBuffer(h);
    s->settings.sampleRate = static_cast<double>(selectedRate(h));
    s->settings.forceBufferSize =
        SendMessageW(item(h, kIdForceBuffer), BM_GETCHECK, 0, 0) == BST_CHECKED;
    s->settings.save();
    s->accepted = true;
}

LRESULT CALLBACK panelProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* s = reinterpret_cast<PanelState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
    case WM_COMMAND: {
        if (!s) break;
        const int id = LOWORD(wParam);
        const int code = HIWORD(wParam);
        if (code == CBN_SELCHANGE &&
            (id == kIdRender || id == kIdCapture || id == kIdBuffer || id == kIdRate ||
             id == kIdLoopbackDevice)) {
            refreshInfo(s);
        } else if (id == kIdLoopback && code == BN_CLICKED) {
            updateModeEnablement(s);
            refreshInfo(s);
        } else if (id == kIdSoundCpl && code == BN_CLICKED) {
            ShellExecuteW(hwnd, L"open", L"control.exe", L"mmsys.cpl", nullptr, SW_SHOWNORMAL);
        } else if (id == IDOK) {
            accept(s);
            DestroyWindow(hwnd);
        } else if (id == IDCANCEL) {
            DestroyWindow(hwnd);
        }
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

HWND makeControl(PanelState* s, const wchar_t* cls, const wchar_t* text, DWORD style,
                 int x, int y, int w, int h, int id) {
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, s->hwnd,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), dllInstance(),
                             nullptr);
    if (c && s->font) SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(s->font), TRUE);
    return c;
}

HFONT createUiFont() {
    NONCLIENTMETRICSW ncm = {};
    ncm.cbSize = sizeof(ncm);
    if (!SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) return nullptr;
    return CreateFontIndirectW(&ncm.lfMessageFont);
}

} // namespace

bool showControlPanel(HWND owner) {
    PanelState state;
    state.settings = Settings::load();

    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool coOwned = SUCCEEDED(coHr);

    enumerate(eRender, state.renderDevices);
    enumerate(eCapture, state.captureDevices);

    const HINSTANCE inst = dllInstance();
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = panelProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    // Modal over whatever the host has active. Hosts call controlPanel() from
    // their GUI thread without passing a window, so take the active one.
    if (!owner) owner = GetActiveWindow();

    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    RECT rc = {0, 0, 560, 498};
    AdjustWindowRectEx(&rc, style, FALSE, WS_EX_DLGMODALFRAME);
    const int ww = rc.right - rc.left;
    const int wh = rc.bottom - rc.top;

    // Centre on the owner, or on the primary work area.
    RECT anchor;
    if (!owner || !GetWindowRect(owner, &anchor))
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &anchor, 0);
    const int x = anchor.left + ((anchor.right - anchor.left) - ww) / 2;
    const int y = anchor.top + ((anchor.bottom - anchor.top) - wh) / 2;

    state.hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT, kClassName,
                                 L"new_ASIO - Settings", style, x, y, ww, wh, owner, nullptr,
                                 inst, nullptr);
    if (!state.hwnd) {
        UnregisterClassW(kClassName, inst);
        if (coOwned) CoUninitialize();
        return false;
    }
    SetWindowLongPtrW(state.hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));
    state.font = createUiFont();

    PanelState* s = &state;
    const int m = 14;
    const int fullW = 560 - m * 2;
    const DWORD combo = WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST;

    makeControl(s, L"BUTTON", L"Output", BS_GROUPBOX, m, 8, fullW, 74, 0);
    makeControl(s, L"COMBOBOX", L"", combo, m + 12, 30, fullW - 24, 300, kIdRender);
    makeControl(s, L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, m + 14, 58, fullW - 28, 18,
                kIdRenderInfo);

    makeControl(s, L"BUTTON", L"Input", BS_GROUPBOX, m, 90, fullW, 148, 0);
    makeControl(s, L"BUTTON", L"Record what is playing (loopback) instead of a microphone",
                WS_TABSTOP | BS_AUTOCHECKBOX, m + 14, 108, fullW - 28, 20, kIdLoopback);
    makeControl(s, L"STATIC", L"Microphone", SS_LEFT, m + 14, 136, 92, 18, 0);
    makeControl(s, L"COMBOBOX", L"", combo, m + 108, 132, fullW - 120, 300, kIdCapture);
    makeControl(s, L"STATIC", L"Loopback source", SS_LEFT, m + 14, 164, 92, 18, 0);
    makeControl(s, L"COMBOBOX", L"", combo, m + 108, 160, fullW - 120, 300, kIdLoopbackDevice);
    makeControl(s, L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, m + 14, 190, fullW - 28, 18,
                kIdCaptureInfo);

    makeControl(s, L"BUTTON", L"Buffer and sample rate", BS_GROUPBOX, m, 246, fullW, 128, 0);
    makeControl(s, L"STATIC", L"Buffer size", SS_LEFT, m + 14, 273, 90, 18, 0);
    makeControl(s, L"COMBOBOX", L"", combo, m + 106, 269, 130, 300, kIdBuffer);
    makeControl(s, L"STATIC", L"Sample rate", SS_LEFT, m + 262, 273, 90, 18, 0);
    makeControl(s, L"COMBOBOX", L"", combo, m + 356, 269, 130, 300, kIdRate);
    makeControl(s, L"BUTTON", L"Force this buffer size (ignore the host's choice)",
                WS_TABSTOP | BS_AUTOCHECKBOX, m + 14, 304, fullW - 28, 20, kIdForceBuffer);
    makeControl(s, L"STATIC", L"", SS_LEFT, m + 14, 332, fullW - 28, 34, kIdLatencyInfo);

    makeControl(s, L"STATIC",
                L"Applied when the host restarts the driver. Hosts that support it are "
                L"asked to restart automatically after OK.",
                SS_LEFT, m, 384, fullW, 34, 0);

    makeControl(s, L"BUTTON", L"Windows sound settings...", WS_TABSTOP, m, 426, 180, 28,
                kIdSoundCpl);
    makeControl(s, L"BUTTON", L"OK", WS_TABSTOP | BS_DEFPUSHBUTTON, 560 - m - 190, 426, 90,
                28, IDOK);
    makeControl(s, L"BUTTON", L"Cancel", WS_TABSTOP, 560 - m - 90, 426, 90, 28, IDCANCEL);

    fillDeviceCombo(item(state.hwnd, kIdRender), state.renderDevices,
                    state.settings.renderDeviceId);
    fillDeviceCombo(item(state.hwnd, kIdCapture), state.captureDevices,
                    state.settings.captureDeviceId);
    // Loopback taps an OUTPUT endpoint, so it lists the render devices.
    fillDeviceCombo(item(state.hwnd, kIdLoopbackDevice), state.renderDevices,
                    state.settings.loopbackDeviceId);

    HWND bufCombo = item(state.hwnd, kIdBuffer);
    int bufSel = 2;
    for (int i = 0; i < kBufferCount; ++i) {
        wchar_t buf[32];
        std::swprintf(buf, 32, L"%d samples", kBufferSizes[i]);
        SendMessageW(bufCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(buf));
        if (kBufferSizes[i] == state.settings.bufferFrames) bufSel = i;
    }
    SendMessageW(bufCombo, CB_SETCURSEL, bufSel, 0);

    HWND rateCombo = item(state.hwnd, kIdRate);
    int rateSel = 1;
    for (int i = 0; i < kRateCount; ++i) {
        wchar_t buf[32];
        std::swprintf(buf, 32, L"%d Hz", kRates[i]);
        SendMessageW(rateCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(buf));
        if (kRates[i] == static_cast<int>(state.settings.sampleRate)) rateSel = i;
    }
    SendMessageW(rateCombo, CB_SETCURSEL, rateSel, 0);

    SendMessageW(item(state.hwnd, kIdForceBuffer), BM_SETCHECK,
                 state.settings.forceBufferSize ? BST_CHECKED : BST_UNCHECKED, 0);

    SendMessageW(item(state.hwnd, kIdLoopback), BM_SETCHECK,
                 state.settings.captureLoopback ? BST_CHECKED : BST_UNCHECKED, 0);
    updateModeEnablement(&state);

    refreshInfo(&state);

    // Modal: the host window is disabled while the panel is up, so it cannot
    // re-enter controlPanel() or tear the driver down underneath us.
    const bool ownerWasEnabled = owner && IsWindowEnabled(owner);
    if (ownerWasEnabled) EnableWindow(owner, FALSE);

    ShowWindow(state.hwnd, SW_SHOW);
    SetForegroundWindow(state.hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(state.hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    // Re-enable before focus moves, otherwise Windows hands it to another app.
    if (ownerWasEnabled) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
    if (state.font) DeleteObject(state.font);
    UnregisterClassW(kClassName, inst);
    if (coOwned) CoUninitialize();
    return state.accepted;
}

} // namespace new_asio
