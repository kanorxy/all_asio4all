// ControlPanel.cpp - device picker + buffer/rate settings, Windows 11 style.
//
// Plain Win32 so the DLL keeps its "no extra dependencies" promise: no Qt, no
// MFC, no resource file. Every control is created at runtime. The Windows 11
// look comes from three layers:
//   1. The embedded comctl32 v6 manifest (src\app.rc): themed combos,
//      checkboxes and classic buttons.
//   2. ui.h/ui.cpp: light mode, drop shadow and rounded corners via DWM and
//      uxtheme entry points resolved at runtime.
//   3. Custom painting here: white surface, Segoe UI, section titles instead
//      of etched group boxes, and an accent-filled OK button.
#include "ControlPanel.h"
#include "Settings.h"
#include "ui.h"

#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <shellapi.h>
#include <cwchar>
#include <cstdarg>
#include <string>
#include <vector>
#include <dwmapi.h>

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
    kIdOffset = 109,
    kIdRenderInfo = 201,
    kIdCaptureInfo = 202,
    kIdLatencyInfo = 203,
    kIdOffsetInfo = 204,
};

const int kBufferSizes[] = {32, 64, 128, 256, 512, 1024, 2048};
const int kRates[] = {44100, 48000, 88200, 96000, 176400, 192000};
const int kBufferCount = static_cast<int>(sizeof(kBufferSizes) / sizeof(kBufferSizes[0]));
const int kRateCount = static_cast<int>(sizeof(kRates) / sizeof(kRates[0]));

const wchar_t* kClassName = L"new_ASIO_ControlPanel";

// Windows 11 surface colours. The panel follows the system light/dark mode
// (see ui::systemDark); the values below are the light palette.
struct Palette {
    COLORREF bg;
    COLORREF text;
    COLORREF subText;
    COLORREF divider;
    COLORREF secondaryFill;
    COLORREF secondaryFillHover;
    COLORREF secondaryBorder;
    bool dark = false;   // drives SetWindowTheme on every control
};

constexpr Palette kLight{
    RGB(0xFF, 0xFF, 0xFF),
    RGB(0x1A, 0x1A, 0x1A),
    RGB(0x5F, 0x5F, 0x5F),
    RGB(0xE6, 0xE6, 0xE6),
    RGB(0xFA, 0xFA, 0xFA),
    RGB(0xF3, 0xF3, 0xF3),
    RGB(0xC8, 0xC8, 0xC8),
    false,
};

constexpr Palette kDark{
    RGB(0x20, 0x20, 0x20),   // Win11 dark window background
    RGB(0xEA, 0xEA, 0xEA),   // near-white text
    RGB(0xA0, 0xA0, 0xA0),
    RGB(0x33, 0x33, 0x33),
    RGB(0x2C, 0x2C, 0x2C),
    RGB(0x38, 0x38, 0x38),
    RGB(0x4C, 0x4C, 0x4C),
    true,
};

// Windows 11 accent: same in both modes.
constexpr COLORREF kAccent       = RGB(0x00, 0x67, 0xC0);
constexpr COLORREF kAccentHover  = RGB(0x2A, 0x77, 0xD0);
constexpr COLORREF kAccentPress  = RGB(0x00, 0x54, 0x9E);

// Label colour on the dark panel; near-black on light.
constexpr COLORREF kPaletteDarkText = RGB(0xEA, 0xEA, 0xEA);

// Accent buttons: owner-drawn, because classic theming cannot produce the
// filled Windows 11 accent style. Both still carry their stable control ids,
// so the test harness and IsDialogMessage keep working.
const int kIdOkBtn = IDOK;
const int kIdCancelBtn = IDCANCEL;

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
    HFONT titleFont = nullptr;
    bool accepted = false;
    bool okHover = false;
    bool okDown = false;
    bool cancelHover = false;
    bool soundHover = false;
    bool captionCloseHover = false;
    int offsetMs = 0;   // recording offset slider, -100..+100 ms in 5 ms steps
    Palette pal = kLight;
    HBRUSH bgBrush = nullptr;   // panel surface brush for WM_CTLCOLOR*
};

// Custom title bar: strip height and the close-button square.
constexpr int kCaptionH = 40;
// Recording offset slider: signed range, so the trackbar works in 0..2*center
// positions and the center is the zero point. 5 ms steps, 100 ms each way.
constexpr int kOffsetCenter = 100;
constexpr int kOffsetStep = 5;
constexpr COLORREF kCaptionBgDark = RGB(0x18, 0x18, 0x18);
constexpr COLORREF kCaptionBgLight = RGB(0xF3, 0xF3, 0xF3);
// Close X hit rect (46x28) sits at the right end of the strip.
bool inCaptionClose(HWND hwnd, POINT pt) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    RECT xb = {rc.right - 46, 6, rc.right - 6, 34};
    return PtInRect(&xb, pt) != FALSE;
}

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
        // The line below already carries the "[loopback: ...]" marker; do
        // not append a second one - the label would merge into one unreadable
        // string when the checkbox toggles.
        SetWindowTextW(item(h, kIdCaptureInfo), text.c_str());
    } else {
        SetWindowTextW(item(h, kIdCaptureInfo),
                       describeDevice(eCapture,
                                      selectedDeviceId(h, kIdCapture, s->captureDevices)).c_str());
    }

    // ASIO quantum only. Shared WASAPI adds its own engine period on top.
    const int frames = selectedBuffer(h);
    const int rate = selectedRate(h);
    const int tenthsMs = static_cast<int>((frames * 10000LL) / rate);
    wchar_t buf[256];
    std::swprintf(buf, 256,
                  L"ASIO buffer: %d samples = %d.%d ms at %d Hz. Shared Windows period adds ~3-10 ms/side.",
                  frames, tenthsMs / 10, tenthsMs % 10, rate);
    SetWindowTextW(item(h, kIdLatencyInfo), buf);

    // Two lines, two jobs. The line above owns the real latency budget; this
    // one owns only what the slider adds to the number the host is told. They
    // drifted into explaining latency twice in different words after the main
    // merge, so keep the split: no second latency lecture here. The audio path
    // is never touched, only the reported value. The offset is signed, so the
    // text has to name the direction: positive pulls the take earlier, negative
    // pushes it later.
    // Keep every variant under ~74 characters: the label is one 512 px line and
    // SS_ENDELLIPSIS eats anything longer, which silently dropped the clamp note.
    const int offsetMs = s->offsetMs;
    const long offsetFrames = static_cast<long>(
        (static_cast<long long>(offsetMs) * rate) / 1000LL);
    wchar_t off[256];
    if (offsetMs == 0) {
        std::swprintf(off, 256,
                      L"Recording offset: off. Move the slider either way to calibrate.");
    } else if (offsetMs > 0) {
        std::swprintf(off, 256,
                      L"Recording offset: +%d ms (%ld samples). Takes land earlier.",
                      offsetMs, offsetFrames);
    } else {
        // A negative offset can only give back latency that actually exists, and
        // the driver clamps the reported value at zero. Say so in the few
        // characters available instead of promising a shift the host never sees.
        std::swprintf(off, 256,
                      L"Recording offset: %d ms (%ld samples). Takes land later, clamped at 0.",
                      offsetMs, offsetFrames);
    }
    SetWindowTextW(item(h, kIdOffsetInfo), off);
}

// Loopback only makes sense against an output endpoint, so the input device
// combo and the loopback device combo are mutually exclusive: whichever mode
// is active is enabled, the other is greyed out. Without this the panel shows
// two live device pickers and it is impossible to tell which one wins.
// setComboEnabled is defined below next to the combo subclass machinery.
void setComboEnabled(HWND c, bool enabled);

void updateModeEnablement(PanelState* s) {
    HWND h = s->hwnd;
    const bool loopback =
        SendMessageW(item(h, kIdLoopback), BM_GETCHECK, 0, 0) == BST_CHECKED;
    // Route through setComboEnabled: the combos are self-painted, so the
    // greyed-out look (dimmed field/border/text) comes from the flag there,
    // not from the system disabled drawing.
    setComboEnabled(item(h, kIdCapture), loopback ? false : true);
    setComboEnabled(item(h, kIdLoopbackDevice), loopback ? true : false);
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
    s->settings.recordOffsetMs = s->offsetMs;
    s->settings.save();
    s->accepted = true;
}

// ---------------------------------------------------------------- painting

// Section headers painted on the panel surface: Windows 11 dialogs use light
// semibold headers with hairline separators, not etched BS_GROUPBOX frames.
struct Section {
    int titleY;   // y of the section header text
    int sepY;     // y of the hairline separator under the section
    const wchar_t* title;
};

// Vertical rhythm, top-to-top. Header text to its first control 26 px (visual
// gap ~10 with a 16 px font); a combo row to the text under it 38; text to
// text 32; checkbox to the next row 34. A hairline keeps 12 px above and 10 px
// below, so it never touches a glyph: Output info ends 108 -> line 120 ->
// Input header 130; Input info ends 282 -> line 294 -> Buffer header 304;
// Buffer latency ends 414 -> line 426 -> Recording offset 436. The line used to
// be drawn at a fixed y that cut through the Input info text, which is what
// made that section look cramped.
const Section kSections[] = {
    { 24,  120, L"Output" },
    { 130, 294, L"Input" },
    { 304, 426, L"Buffer and sample rate" },
};

// Filled rounded rectangle (the Windows 11 button shape: 4 px corners).
// ExtSelectClipRgn with RGN_AND is cleaner than manual save/restore.
void fillRound(HDC dc, const RECT& rc, COLORREF color) {
    HBRUSH b = CreateSolidBrush(color);
    HGDIOBJ oldB = SelectObject(dc, b);
    HRGN rgn = CreateRoundRectRgn(rc.left, rc.top, rc.right + 1, rc.bottom + 1, 8, 8);
    ExtSelectClipRgn(dc, rgn, RGN_AND);
    DeleteObject(rgn);
    // PATCOPY fills with the SELECTED BRUSH. BLACKNESS ignores the brush and
    // paints the rect solid black, which turned OK, Cancel and "Windows sound
    // settings" into black slabs in the light theme. Do not switch this back:
    // it was already reverted once by mistake (commit 3d6e024).
    PatBlt(dc, rc.left, rc.top, rc.right - rc.left + 1, rc.bottom - rc.top + 1,
           PATCOPY);
    SelectClipRgn(dc, nullptr);
    SelectObject(dc, oldB);
    DeleteObject(b);
}

// Owner-drawn button text: white on accent (OK), dark on white (Cancel).
void drawButtonText(HDC dc, const RECT& rc, const wchar_t* text, COLORREF color,
                    HFONT font) {
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    HFONT old = font ? (HFONT)SelectObject(dc, font) : nullptr;
    DrawTextW(dc, text, -1, const_cast<RECT*>(&rc),
              DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    if (old) SelectObject(dc, old);
}

// Windows 11 button, all three bottom-row buttons (OK, Cancel, sound
// settings) in ONE look: the SAME borderless filled shape, differing only
// by the fill colour (accent for OK, panel-secondary gray for the other
// two). No drawn border anywhere - that was the mismatch the user spotted:
// OK had no border, Cancel and sound settings had a 1 px gray outline.
void paintButton(HDC dc, const RECT& rc, const wchar_t* text, bool accent,
                 bool hover, bool down, HFONT font, const Palette& pal) {
    if (accent) {
        const COLORREF c = down ? kAccentPress : (hover ? kAccentHover : kAccent);
        fillRound(dc, rc, c);
        drawButtonText(dc, rc, text, RGB(0xFF, 0xFF, 0xFF), font);
    } else {
        // Borderless: same flat filled rounded rect as the accent variant,
        // just the secondary fill. Hover darkens, pressed darkens further.
        COLORREF c = pal.secondaryFill;
        if (down) c = pal.secondaryFillHover;   // slightly different shade
        else if (hover) c = pal.secondaryFillHover;
        fillRound(dc, rc, c);
        drawButtonText(dc, rc, text, pal.text, font);
    }
}



LRESULT CALLBACK panelProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* s = reinterpret_cast<PanelState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
    case WM_ERASEBKGND:
        // Painted in WM_PAINT; skipping the erase avoids a gray flash.
        return 1;

    case WM_PAINT: {
        if (!s) break;
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);

        RECT client;
        GetClientRect(hwnd, &client);
        HBRUSH bg = CreateSolidBrush(s->pal.bg);
        FillRect(dc, &client, bg);
        DeleteObject(bg);

        // Custom title bar: 40 px caption strip with the window title and a
        // Win11-style X. Colours follow the panel light/dark palette.
        {
            RECT cap = {0, 0, client.right, 40};
            const COLORREF capColor =
                s->pal.dark ? kCaptionBgDark : kCaptionBgLight;
            HBRUSH capBg = CreateSolidBrush(capColor);
            FillRect(dc, &cap, capBg);
            DeleteObject(capBg);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, s->pal.dark ? kPaletteDarkText : s->pal.text);
            HGDIOBJ oldT = s->titleFont
                               ? SelectObject(dc, s->titleFont) : nullptr;
            RECT tr = {12, 0, client.right - 46, 40};
            DrawTextW(dc, L"new_ASIO - Settings", -1, &tr,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            if (oldT) SelectObject(dc, oldT);
            // Close X: 46x28 hit rect; glyph 12x12 centred.
            RECT xb = {client.right - 46, 6, client.right - 6, 34};
            COLORREF xbFill;
            COLORREF xGlyph;
            if (s->pal.dark) {
                xbFill = s->captionCloseHover ? RGB(0x5A, 0x5A, 0x5A)
                                              : RGB(0x3A, 0x3A, 0x3A);
                xGlyph = RGB(0xC8, 0xC8, 0xC8);
            } else {
                xbFill = s->captionCloseHover ? RGB(0xE5, 0xE5, 0xE5)
                                              : RGB(0xF3, 0xF3, 0xF3);
                xGlyph = RGB(0x5A, 0x5A, 0x5A);
            }
            HBRUSH xbBrush = CreateSolidBrush(xbFill);
            FillRect(dc, &xb, xbBrush);
            DeleteObject(xbBrush);
            const int cx = (xb.left + xb.right) / 2;
            const int cy = (xb.top + xb.bottom) / 2;
            HPEN xPen = CreatePen(PS_SOLID, 1, xGlyph);
            HGDIOBJ oldPen = SelectObject(dc, xPen);
            MoveToEx(dc, cx - 6, cy - 6, nullptr);
            LineTo(dc, cx + 6, cy + 6);
            MoveToEx(dc, cx + 6, cy - 6, nullptr);
            LineTo(dc, cx - 6, cy + 6);
            SelectObject(dc, oldPen);
            DeleteObject(xPen);
        }

        // Section headers + hairlines (shifted down by the caption strip).
        if (s->titleFont) {
            HFONT old = (HFONT)SelectObject(dc, s->titleFont);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, s->pal.text);
            for (const Section& sec : kSections) {
                TextOutW(dc, 24, sec.titleY + kCaptionH, sec.title,
                         static_cast<int>(wcslen(sec.title)));
            }
            SelectObject(dc, old);
        }
        for (const Section& sec : kSections) {
            HPEN pen = CreatePen(PS_SOLID, 1, s->pal.divider);
            HGDIOBJ oldPen = SelectObject(dc, pen);
            MoveToEx(dc, 24, sec.sepY + kCaptionH, nullptr);
            LineTo(dc, client.right - 24, sec.sepY + kCaptionH);
            SelectObject(dc, oldPen);
            DeleteObject(pen);
        }

        // WS_POPUP has no non-client frame - draw a 1 px border that matches
        // Win11 DWM rounded corners (radius 8, same as DWMWCP_ROUND).
        {
            const COLORREF border = s->pal.dark ? RGB(0x5A, 0x5A, 0x5A)
                                               : RGB(0xB4, 0xB4, 0xB4);
            HPEN pen = CreatePen(PS_SOLID, 1, border);
            HGDIOBJ oldPen = SelectObject(dc, pen);
            HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
            RoundRect(dc, 0, 0, client.right, client.bottom, 16, 16);
            SelectObject(dc, oldBrush);
            SelectObject(dc, oldPen);
            DeleteObject(pen);
        }

        // The accent button row is owner-drawn via WM_DRAWITEM (see panelProc);
        // nothing is painted here, and the white surface is enough.

        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_DRAWITEM: {
        // Owner-drawn items: the accent/secondary buttons and the plain
        // info labels (SS_OWNERDRAW, transparent so the panel surface shows
        // through instead of a white STATIC rectangle).
        auto* di = reinterpret_cast<LPDRAWITEMSTRUCT>(lParam);
        if (!s || !di) break;

        if (di->CtlID == kIdOkBtn || di->CtlID == kIdCancelBtn) {
            const bool accent = di->CtlID == kIdOkBtn;
            const wchar_t* text = accent ? L"OK" : L"Cancel";
            const bool hover = accent ? s->okHover : s->cancelHover;
            const bool down = (di->itemState & ODS_SELECTED) != 0;

            RECT rc = di->rcItem;
            paintButton(di->hDC, rc, text, accent, hover, down, s->font, s->pal);

            // Focus rectangle, kept subtle like Windows 11.
            if (di->itemState & ODS_FOCUS) {
                RECT fr = rc;
                InflateRect(&fr, -3, -3);
                DrawFocusRect(di->hDC, &fr);
            }
            return TRUE;
        }

        if (di->CtlID == kIdSoundCpl) {
            // Secondary button, same look as Cancel but with its own label.
            const wchar_t* text = L"Windows sound settings...";
            const bool hover = s->soundHover;
            const bool down = (di->itemState & ODS_SELECTED) != 0;
            RECT rc = di->rcItem;
            paintButton(di->hDC, rc, text, false, hover, down, s->font, s->pal);
            if (di->itemState & ODS_FOCUS) {
                RECT fr = rc;
                InflateRect(&fr, -3, -3);
                DrawFocusRect(di->hDC, &fr);
            }
            return TRUE;
        }

        if (di->CtlType == ODT_STATIC) {
            // Erase the item rect FIRST, with the panel surface: an
            // SS_OWNERDRAW static is never erased by Windows, so a stale
            // label (e.g. the old "Microphone (...)" line under Loopback
            // source) would otherwise stay under the new text and the two
            // would read as one garbled string.
            RECT rc = di->rcItem;
            HBRUSH bg = CreateSolidBrush(s->pal.bg);
            FillRect(di->hDC, &rc, bg);
            DeleteObject(bg);

            wchar_t text[512];
            const int n = GetWindowTextW(di->hwndItem, text, 511);
            if (n > 0) {
                SetBkMode(di->hDC, TRANSPARENT);
                SetTextColor(di->hDC, s->pal.dark ? kPaletteDarkText : s->pal.text);
                HGDIOBJ oldFont = nullptr;
                if (s->font) oldFont = SelectObject(di->hDC, s->font);
                DrawTextW(di->hDC, text, n, &rc,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                if (oldFont) SelectObject(di->hDC, oldFont);
            }
            return TRUE;
        }
        break;
    }

    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORBTN: {
        // Standard controls ask the parent for their colours. Without this
        // they fall back to COLOR_WINDOW (white) and the panel shows white
        // rectangles around checkboxes and labels. Answer with the panel
        // surface so everything blends in.
        if (!s) break;
        HDC dc = (HDC)wParam;
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, s->pal.dark ? kPaletteDarkText : s->pal.text);
        // A static brush: the panel repaints its own background.
        if (!s->bgBrush) s->bgBrush = CreateSolidBrush(s->pal.bg);
        return (LRESULT)s->bgBrush;
    }

    case WM_MOUSEMOVE: {
        if (!s) break;
        POINT pt = {static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
        RECT rcOk = {}, rcCancel = {}, rcSound = {};
        GetWindowRect(item(hwnd, kIdOkBtn), &rcOk);
        MapWindowPoints(HWND_DESKTOP, hwnd, (POINT*)&rcOk, 2);
        GetWindowRect(item(hwnd, kIdCancelBtn), &rcCancel);
        MapWindowPoints(HWND_DESKTOP, hwnd, (POINT*)&rcCancel, 2);
        GetWindowRect(item(hwnd, kIdSoundCpl), &rcSound);
        MapWindowPoints(HWND_DESKTOP, hwnd, (POINT*)&rcSound, 2);
        const bool overOk = PtInRect(&rcOk, pt) != FALSE;
        const bool overCancel = PtInRect(&rcCancel, pt) != FALSE;
        const bool overSound = PtInRect(&rcSound, pt) != FALSE;
        if (overOk != s->okHover) {
            s->okHover = overOk;
            InvalidateRect(item(hwnd, kIdOkBtn), nullptr, TRUE);
        }
        if (overCancel != s->cancelHover) {
            s->cancelHover = overCancel;
            InvalidateRect(item(hwnd, kIdCancelBtn), nullptr, TRUE);
        }
        if (overSound != s->soundHover) {
            s->soundHover = overSound;
            InvalidateRect(item(hwnd, kIdSoundCpl), nullptr, TRUE);
        }
        // Custom caption close X: hover repaint + hand cursor.
        const bool overX = inCaptionClose(hwnd, pt);
        if (overX != s->captionCloseHover) {
            s->captionCloseHover = overX;
            RECT cap = {0, 0, 200, kCaptionH};   // narrow band, full width
            GetClientRect(hwnd, &cap);
            InvalidateRect(hwnd, &cap, TRUE);
        }
        if (overX) {
            SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_HAND)));
            return 0;
        }
        return 0;
    }

    // Custom borderless caption: the strip moves the window, the X closes.
    case WM_NCHITTEST: {
        POINT pt = {static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
        ScreenToClient(hwnd, &pt);
        if (pt.y < kCaptionH) {
            if (inCaptionClose(hwnd, pt)) return HTCLIENT;   // our own X
            return HTCAPTION;   // drag the window by the strip
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    case WM_LBUTTONDOWN: {
        POINT pt = {static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
        if (s && pt.y < kCaptionH && inCaptionClose(hwnd, pt)) {
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    }

    case WM_SETCURSOR: {
        // Hand pointer over the owner-drawn buttons: Windows does not do it
        // for BS_OWNERDRAW.
        if ((HWND)lParam == item(hwnd, kIdOkBtn) ||
            (HWND)lParam == item(hwnd, kIdCancelBtn) ||
            (HWND)lParam == item(hwnd, kIdSoundCpl)) {
            SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_HAND)));
            return TRUE;
        }
        break;
    }

    case WM_HSCROLL: {
        // Recording offset slider: live value in the label, saved on OK.
        // The trackbar position is unsigned (0..2*kOffsetCenter); the setting
        // is signed, so the center is subtracted here and added when the
        // position is restored.
        if (!s) break;
        if ((HWND)lParam == item(hwnd, kIdOffset)) {
            const int pos = (int)SendMessageW(item(hwnd, kIdOffset), TBM_GETPOS, 0, 0);
            s->offsetMs = pos - kOffsetCenter;
            refreshInfo(s);
        }
        return 0;
    }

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
        if (s && s->bgBrush) { DeleteObject(s->bgBrush); s->bgBrush = nullptr; }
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
    // Theme each control as it is created: the dark palette has to be on the
    // control itself, not only on the parent window.
    if (c) ui::applyMode(c, s->pal.dark, cls[0] == L'C');
    // Forward-declared below: defined after makeFont/createTitleFont.
    void styleCombo(HWND c, bool dark, HFONT font, int id);
    // Info labels must paint on the panel surface, not on COLOR_WINDOW:
    // the panel does not answer WM_CTLCOLORSTATIC, so a themed STATIC would
    // fill its own white rectangle. Make them transparent owner-draws and
    // let the panel draw their text.
    if (c && cls[0] == L'S' && (GetWindowLongW(c, GWL_STYLE) & SS_TYPEMASK) == SS_LEFT)
        SetWindowLongW(c, GWL_STYLE,
                       GetWindowLongW(c, GWL_STYLE) | SS_OWNERDRAW | SS_NOPREFIX);
    if (c && cls[0] == L'C') {
        // comctl32's combo part has no dark subtheme; draw it ourselves.
        styleCombo(c, s->pal.dark, s->font, (int)(INT_PTR)GetWindowLongW(c, GWL_ID));
    }
    return c;
}

// Forward declaration: styleCombo is defined below (after makeFont and
// createTitleFont) because it captures the original combobox proc once.
void styleCombo(HWND c, bool dark, HFONT font);
// setComboEnabled is defined below next to the combo subclass machinery.
void setComboEnabled(HWND c, bool enabled);

// Segoe UI, the Windows 11 typeface: 9 pt body, 10 pt semibold headers,
// scaled with the display DPI when the process is DPI-aware.
HFONT makeFont(int pt, int weight, const wchar_t* face) {
    HDC dc = GetDC(nullptr);
    int dpi = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(nullptr, dc);
    if (dpi <= 0) dpi = 96;
    const int height = -MulDiv(pt, dpi, 72);
    return CreateFontW(height, 0, 0, 0, weight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, VARIABLE_PITCH, face);
}

HFONT createUiFont() {
    HFONT f = makeFont(9, FW_NORMAL, L"Segoe UI");
    return f ? f : nullptr;
}

HFONT createTitleFont() {
    HFONT f = makeFont(10, FW_SEMIBOLD, L"Segoe UI Semibold");
    if (!f) f = makeFont(10, FW_SEMIBOLD, L"Segoe UI");
    return f;
}

// ---- Dark combo box: comctl32's combo part ignores dark subthemes, so
// draw it ourselves. Standard behaviour is kept: same combo messages, same
// selection logic; only the painting is custom.

struct ComboStyle {
    COLORREF bg, text, border, listBg, listHover, listText;
};

ComboStyle comboStyle(bool dark) {
    if (dark) return {RGB(0x2D, 0x2D, 0x2D), RGB(0xEA, 0xEA, 0xEA),
                      RGB(0x4A, 0x4A, 0x4A), RGB(0x2D, 0x2D, 0x2D),
                      RGB(0x38, 0x38, 0x38), RGB(0xEA, 0xEA, 0xEA)};
    return {RGB(0xFF, 0xFF, 0xFF), RGB(0x1A, 0x1A, 0x1A),
            RGB(0xC8, 0xC8, 0xC8), RGB(0xFF, 0xFF, 0xFF),
            RGB(0xF0, 0xF0, 0xF0), RGB(0x1A, 0x1A, 0x1A)};
}

ComboStyle styleFor(bool dark) { return comboStyle(dark); }

WNDPROC g_origComboProc = nullptr;
WNDPROC g_origListProc = nullptr;
HFONT   g_comboFont = nullptr;

// Per-combo dark flag, keyed by the combo's window text handle id. The
// combobox system class owns GWLP_USERDATA and CB_* messages are toolbar
// territory, so a plain side table is the only safe store.
struct ComboFlag { HWND hwnd; int id; bool dark; };
ComboFlag g_comboFlags[16] = {};
int g_comboFlagCount = 0;

bool comboIsDark(HWND c, int* idOut) {
    for (int i = 0; i < g_comboFlagCount; ++i)
        if (g_comboFlags[i].hwnd == c) {
            if (idOut) *idOut = g_comboFlags[i].id;
            return g_comboFlags[i].dark;
        }
    return false;
}

// Disabled combos: EnableWindow(FALSE) alone leaves the closed field drawn
// by the ORIGINAL proc, i.e. still in the full enabled palette. Since we
// paint the field ourselves anyway, remember the disabled state per combo
// and dim it: darker field, dimmed border and grey text.
struct ComboEnabledFlag { HWND hwnd; bool enabled; };
ComboEnabledFlag g_comboEnabled[16] = {};
int g_comboEnabledCount = 0;

bool comboIsEnabled(HWND c) {
    for (int i = 0; i < g_comboEnabledCount; ++i)
        if (g_comboEnabled[i].hwnd == c)
            return g_comboEnabled[i].enabled;
    return true;   // unknown -> assume enabled
}

void setComboEnabled(HWND c, bool enabled) {
    for (int i = 0; i < g_comboEnabledCount; ++i) {
        if (g_comboEnabled[i].hwnd == c) {
            g_comboEnabled[i].enabled = enabled;
            EnableWindow(c, enabled ? TRUE : FALSE);
            InvalidateRect(c, nullptr, FALSE);
            return;
        }
    }
    if (g_comboEnabledCount < 16) {
        g_comboEnabled[g_comboEnabledCount++] = {c, enabled};
        EnableWindow(c, enabled ? TRUE : FALSE);
        InvalidateRect(c, nullptr, FALSE);
    }
}

// Diagnostic: proves the subclass actually landed. Written next to the exe.
void comboLog(const wchar_t* fmt, ...) {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    wchar_t* slash = wcsrchr(path, '\\');
    if (slash) *slash = 0;
    wchar_t full[MAX_PATH];
    wsprintfW(full, L"%s\\combo_debug.log", path);
    HANDLE f = CreateFileW(full, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    wchar_t buf[512];
    va_list ap;
    va_start(ap, fmt);
    wvsprintfW(buf, fmt, ap);
    va_end(ap);
    wcscat_s(buf, 511, L"\r\n");
    DWORD written = 0;
    WriteFile(f, buf, (DWORD)(wcslen(buf) * 2), &written, nullptr);
    CloseHandle(f);
}
// Same log writer lives in ui.cpp (comboLogW2) for DWM results.
void comboLogW2(const wchar_t* fmt, ...) {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    wchar_t* slash = wcsrchr(path, '\\');
    if (slash) *slash = 0;
    wchar_t full[MAX_PATH];
    wsprintfW(full, L"%s\\combo_debug.log", path);
    HANDLE f = CreateFileW(full, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    wchar_t buf[512];
    va_list ap;
    va_start(ap, fmt);
    wvsprintfW(buf, fmt, ap);
    va_end(ap);
    wcscat_s(buf, 511, L"\r\n");
    DWORD written = 0;
    WriteFile(f, buf, (DWORD)(wcslen(buf) * 2), &written, nullptr);
    CloseHandle(f);
}

// Find the combo's LISTBOX child (by class name, then via CB_GETCOMBOBOXINFO)
// and point it at listProc. Safe to call repeatedly: comctl32 may recreate
// the list between dropdowns, so comboProc re-runs this every time the combo
// opens. g_origListProc is captured once from the shared LISTBOX class.
struct ComboFlag;   // defined above
LRESULT CALLBACK listProc(HWND, UINT, WPARAM, LPARAM);   // defined below
void ShowDropPopup(HWND combo);      // defined below
void CloseDropPopup(HWND combo);     // defined below
bool dropPopupOpenFor(HWND combo);   // defined below with the popup state
LRESULT CALLBACK dropPopupProc(HWND, UINT, WPARAM, LPARAM);   // defined below
void styleListChild(HWND c, HFONT font) {
    HWND list = nullptr;
    for (HWND w = GetWindow(c, GW_CHILD); w; w = GetWindow(w, GW_HWNDNEXT)) {
        wchar_t cls[64];
        GetClassNameW(w, cls, 64);
        if (wcscmp(cls, L"LISTBOX") == 0) {
            list = w;
            break;
        }
    }
    if (!list) {
        COMBOBOXINFO ci = {};
        ci.cbSize = sizeof(ci);
        if (SendMessageW(c, CB_GETCOMBOBOXINFO, 0,
                         reinterpret_cast<LPARAM>(&ci)) && ci.hwndList)
            list = ci.hwndList;
    }
    if (!list) return;
    if (!g_origListProc)
        g_origListProc = reinterpret_cast<WNDPROC>(
            GetClassLongPtrW(list, GCLP_WNDPROC));
    g_comboFont = font;   // used by listProc for row text
    if (reinterpret_cast<WNDPROC>(
            GetWindowLongPtrW(list, GWLP_WNDPROC)) != listProc) {
        ui::applyMode(list, true);   // SetWindowTheme dark + APPMODE
        SetWindowLongPtrW(list, GWLP_WNDPROC,
                          reinterpret_cast<LONG_PTR>(listProc));
        // Kill the white background class brush: the LISTBOX class erases
        // with it before every paint. Our WM_ERASEBKGND returns 1, but a
        // NULL_BRUSH class brush leaves nothing to flash even if erase
        // happens before our subclass is installed.
        SetClassLongPtrW(list, GCLP_HBRBACKGROUND,
                         (LONG_PTR)GetStockObject(NULL_BRUSH));
        comboLog(L"styleListChild: subclassed hwnd=%p style=%08X",
                 (void*)list, (unsigned)GetWindowLongW(list, GWL_STYLE));
    } else {
        comboLog(L"styleListChild: already subclassed hwnd=%p", (void*)list);
    }
}

void toggleDropPopup(HWND combo) {
    if (!comboIsEnabled(combo)) return;
    if (dropPopupOpenFor(combo)) CloseDropPopup(combo);
    else ShowDropPopup(combo);
}

// Clicks land on the combo's child (static/edit + button), not on the COMBOBOX
// hwnd itself. Subclass those children so dark combos open our popup.
WNDPROC g_origComboChildProc = nullptr;

LRESULT CALLBACK comboChildProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    HWND combo = GetParent(hwnd);
    if (combo && comboIsDark(combo, nullptr)) {
        if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) {
            toggleDropPopup(combo);
            return 0;
        }
        if (msg == WM_KEYDOWN) {
            const bool altDown = (GetKeyState(VK_MENU) & 0x8000) != 0;
            if (wParam == VK_F4 || (wParam == VK_DOWN && altDown) ||
                wParam == VK_SPACE || wParam == VK_RETURN) {
                toggleDropPopup(combo);
                return 0;
            }
        }
    }
    return CallWindowProcW(g_origComboChildProc, hwnd, msg, wParam, lParam);
}

void styleComboChildren(HWND combo) {
    for (HWND child = GetWindow(combo, GW_CHILD); child;
         child = GetWindow(child, GW_HWNDNEXT)) {
        WNDPROC cur = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(child, GWLP_WNDPROC));
        if (cur == comboChildProc) continue;
        if (!g_origComboChildProc) g_origComboChildProc = cur;
        SetWindowLongPtrW(child, GWLP_WNDPROC,
                          reinterpret_cast<LONG_PTR>(comboChildProc));
    }
}

LRESULT CALLBACK comboProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    // Plan B: comctl32 paints the drop-down LISTBOX light no matter what.
    // Dark combos never open that list - children + CB_SHOWDROPDOWN + keys
    // all route to our popup (see comboChildProc).
    if (comboIsDark(hwnd, nullptr)) {
        if (msg == CB_SHOWDROPDOWN) {
            if ((BOOL)wParam) ShowDropPopup(hwnd);
            else CloseDropPopup(hwnd);
            return TRUE;
        }
        if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) {
            toggleDropPopup(hwnd);
            return 0;
        }
        if (msg == WM_KEYDOWN) {
            const bool altDown = (GetKeyState(VK_MENU) & 0x8000) != 0;
            if (wParam == VK_F4 || (wParam == VK_DOWN && altDown) ||
                wParam == VK_SPACE) {
                toggleDropPopup(hwnd);
                return 0;
            }
        }
    }

    // Paint ourselves; the system proc would draw the light v5-style field.
    if (msg != WM_PAINT)
        return CallWindowProcW(g_origComboProc, hwnd, msg, wParam, lParam);

    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    int id = 0;
    const bool dark = comboIsDark(hwnd, &id);
    ComboStyle st = styleFor(dark);
    // Disabled state: dim to match the active palette (light used to keep
    // the dark grey dims and looked like a leftover dark control).
    const bool enabled = comboIsEnabled(hwnd);
    if (!enabled) {
        if (dark) {
            st.bg     = RGB(0x28, 0x28, 0x28);
            st.border = RGB(0x3A, 0x3A, 0x3A);
            st.text   = RGB(0x6E, 0x6E, 0x6E);
        } else {
            st.bg     = RGB(0xF3, 0xF3, 0xF3);
            st.border = RGB(0xD0, 0xD0, 0xD0);
            st.text   = RGB(0xA0, 0xA0, 0xA0);
        }
    }

    HBRUSH bg = CreateSolidBrush(st.bg);
    FillRect(dc, &rc, bg);
    DeleteObject(bg);

    // 1 px border on all sides.
    HPEN pen = CreatePen(PS_SOLID, 1, st.border);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    RoundRect(dc, 0, 0, rc.right, rc.bottom, 16, 16);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(pen);

    // Selected text, in the combo's own font.
    HFONT font = (HFONT)SendMessageW(hwnd, WM_GETFONT, 0, 0);
    HGDIOBJ oldFont = font ? SelectObject(dc, font) : nullptr;
    const int sel = (int)SendMessageW(hwnd, CB_GETCURSEL, 0, 0);
    if (sel != CB_ERR) {
        wchar_t text[512];
        const int len = (int)SendMessageW(hwnd, CB_GETLBTEXT, (WPARAM)sel,
                                          (LPARAM)text);
        if (len > 0) {
            RECT tr = rc;
            tr.left += 10;
            tr.right -= 30;
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, st.text);
            DrawTextW(dc, text, len, &tr,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
    }
    if (oldFont) SelectObject(dc, oldFont);

    // Chevron (two strokes), Win11 style, right-aligned.
    const int cx = rc.right - 18, cy = (rc.top + rc.bottom) / 2;
    HPEN chev = CreatePen(PS_SOLID, 2, st.text);
    HGDIOBJ oldP2 = SelectObject(dc, chev);
    SelectObject(dc, GetStockObject(NULL_BRUSH));
    MoveToEx(dc, cx - 4, cy - 2, nullptr);
    LineTo(dc, cx, cy + 2);
    LineTo(dc, cx + 4, cy - 2);
    SelectObject(dc, oldP2);
    DeleteObject(chev);

    EndPaint(hwnd, &ps);
    return 0;
}

// The drop-down list is a separate LISTBOX inside the combo. comctl32
// themes it light no matter what. We do NOT fight it per-item: LBS_OWNERDRAW
// on a listbox owned by a comctl32 combo does not stick (the combo owns the
// list and re-creates it on dropdown). Instead the list gets a dark theme
// (ui::applyMode with DarkMode_Explorer) and a WM_PAINT that repaints the
// whole surface dark after the standard paint.

LRESULT CALLBACK listProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    // The list class erases its background white before every paint (that
    // flash is what shows light for a frame). We paint the whole surface
    // ourselves, so erase nothing.
    if (msg == WM_ERASEBKGND)
        return 1;
    if (msg == WM_PAINT) {
        // Paint the rows OURSELVES, top to bottom, from the list's own
        // data. The light background no longer exists at all: every pixel
        // of the visible area is covered before any text is drawn.
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        HBRUSH bg = CreateSolidBrush(RGB(0x2D, 0x2D, 0x2D));
        FillRect(dc, &rc, bg);
        DeleteObject(bg);
        const ComboStyle st = comboStyle(true);
        const int count = (int)SendMessageW(hwnd, LB_GETCOUNT, 0, 0);
        const int top = (int)SendMessageW(hwnd, LB_GETTOPINDEX, 0, 0);
        const int cur = (int)SendMessageW(hwnd, LB_GETCURSEL, 0, 0);
        // The visible area may be larger than one row: iterate ALL rows
        // and paint only those that intersect the client rect.
        for (int i = 0; i < count; ++i) {
            RECT ir;
            if (!SendMessageW(hwnd, LB_GETITEMRECT, (WPARAM)i,
                              (LPARAM)&ir))
                continue;
            if (ir.top >= rc.bottom) continue;   // below visible
            if (ir.bottom <= rc.top) continue;   // above visible
            if (i == cur) {
                HBRUSH selBg = CreateSolidBrush(RGB(0x2A, 0x5D, 0x8F));
                FillRect(dc, &ir, selBg);
                DeleteObject(selBg);
            }
            wchar_t text[512];
            const int n = (int)SendMessageW(hwnd, LB_GETTEXT, (WPARAM)i,
                                            (LPARAM)text);
            if (n > 0) {
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, i == cur ? RGB(0xFF, 0xFF, 0xFF) : st.listText);
                HGDIOBJ oldF = g_comboFont
                                   ? SelectObject(dc, g_comboFont) : nullptr;
                DrawTextW(dc, text, n, &ir,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE |
                          DT_END_ELLIPSIS);
                if (oldF) SelectObject(dc, oldF);
            }
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    // Selection feedback: highlight + repaint immediately, so clicking a
    // row shows the dark highlight instead of a light system flash.
    if (msg == WM_LBUTTONUP || msg == WM_LBUTTONDOWN) {
        LRESULT r = CallWindowProcW(g_origListProc, hwnd, msg, wParam, lParam);
        InvalidateRect(hwnd, nullptr, TRUE);
        UpdateWindow(hwnd);
        return r;
    }
    return CallWindowProcW(g_origListProc, hwnd, msg, wParam, lParam);
}

void resetComboStyleState() {
    g_comboFlagCount = 0;
    g_comboEnabledCount = 0;
}

void styleCombo(HWND c, bool dark, HFONT font, int id) {
    (void)font;
    // Capture the shared COMBOBOX class proc from the real combo itself,
    if (!g_origComboProc) {
        g_origComboProc = reinterpret_cast<WNDPROC>(
            GetClassLongPtrW(c, GCLP_WNDPROC));
        comboLog(L"orig proc = %p (from combo %p)", (void*)g_origComboProc,
                 (void*)c);
    }
    if (!g_origComboProc) {
        comboLog(L"FAILED to capture combo class proc for id=%d", id);
        return;
    }
    // Refresh an existing slot if this hwnd is restyled; otherwise append.
    bool stored = false;
    for (int i = 0; i < g_comboFlagCount; ++i) {
        if (g_comboFlags[i].hwnd == c) {
            g_comboFlags[i] = {c, id, dark};
            stored = true;
            break;
        }
    }
    if (!stored && g_comboFlagCount < 16) {
        g_comboFlags[g_comboFlagCount++] = {c, id, dark};
    }
    const LONG_PTR before = GetWindowLongPtrW(c, GWLP_WNDPROC);
    SetWindowLongPtrW(c, GWLP_WNDPROC,
                      reinterpret_cast<LONG_PTR>(comboProc));
    const LONG_PTR after = GetWindowLongPtrW(c, GWLP_WNDPROC);
    comboLog(L"combo id=%d dark=%d hwnd=%p proc %p -> %p", id, (int)dark,
             (void*)c, (void*)before, (void*)after);
    if (dark) styleComboChildren(c);
    InvalidateRect(c, nullptr, TRUE);
}

// ---------------------------------------------------------------- popup
// Plan B: comctl32 paints the drop-down list light with every trick we tried.
// Dark combos never open that list; comboProc opens this popup instead.
//
// CreateWindowExW previously put WS_POPUP|WS_BORDER in dwExStyle and 0 in
// dwStyle, so the window was not a real popup and flashed the default white
// background. Style and exStyle are in the correct slots now; the class
// brush is dark so even the first frame is dark.

struct DropPopupState {
    HWND ownerCombo = nullptr;   // the COMBOBOX that owns the popup
    int hotIndex = -1;           // row under the cursor, -1 none
    std::vector<std::wstring> items;
    int selIndex = 0;
};
DropPopupState g_drop;
HWND g_dropPopup = nullptr;
HFONT g_dropFont = nullptr;
HBRUSH g_dropBgBrush = nullptr;
bool g_dropSuppressKillFocus = false;
// False until the mouse button that opened the popup is released. Without this
// SetCapture routes that same click into the popup as an "outside" hit and
// the list closes before it is seen.
bool g_dropReadyForOutside = false;
const wchar_t* kDropPopupClass = L"new_ASIO_DropPopup";
constexpr UINT kMsgDropClose = WM_APP + 60;

bool dropPopupOpenFor(HWND combo) {
    return g_dropPopup != nullptr && g_drop.ownerCombo == combo;
}

void CloseDropPopup(HWND combo) {
    if (g_dropPopup && (!combo || g_drop.ownerCombo == combo)) {
        DestroyWindow(g_dropPopup);
    }
    g_dropPopup = nullptr;
    g_drop.ownerCombo = nullptr;
    g_drop.hotIndex = -1;
    g_dropSuppressKillFocus = false;
    g_dropReadyForOutside = false;
}

void ShowDropPopup(HWND combo) {
    CloseDropPopup(combo);
    g_drop.ownerCombo = combo;

    // Snapshot the combo contents.
    g_drop.items.clear();
    g_drop.selIndex = (int)SendMessageW(combo, CB_GETCURSEL, 0, 0);
    const int count = (int)SendMessageW(combo, CB_GETCOUNT, 0, 0);
    for (int i = 0; i < count; ++i) {
        wchar_t text[512];
        const int n = (int)SendMessageW(combo, CB_GETLBTEXT, (WPARAM)i,
                                        (LPARAM)text);
        g_drop.items.emplace_back(n > 0 ? text : L"");
    }
    if (g_drop.items.empty()) {
        comboLog(L"ShowDropPopup: empty list for hwnd=%p", (void*)combo);
        return;
    }

    // Register the popup class once, with a dark class brush (no white flash).
    static bool registered = false;
    if (!registered) {
        if (!g_dropBgBrush) g_dropBgBrush = CreateSolidBrush(RGB(0x2D, 0x2D, 0x2D));
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = dropPopupProc;
        wc.hInstance = dllInstance();
        wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
        wc.hbrBackground = g_dropBgBrush;
        wc.lpszClassName = kDropPopupClass;
        if (RegisterClassExW(&wc)) registered = true;
        else comboLog(L"ShowDropPopup: RegisterClassExW failed err=%lu",
                      (unsigned long)GetLastError());
    }

    // Position: under the combo, same width, all rows visible.
    RECT cr;
    GetWindowRect(combo, &cr);
    const int rowH = 24;
    int h = static_cast<int>(g_drop.items.size()) * rowH + 8;
    const int monitorH = GetSystemMetrics(SM_CYSCREEN);
    const int monitorW = GetSystemMetrics(SM_CXSCREEN);
    if (cr.bottom + h > monitorH)
        h = monitorH - cr.bottom - 8;
    if (h < rowH * 2) h = rowH * 2;
    int w = cr.right - cr.left;
    if (w > monitorW - 8) w = monitorW - 8;

    HFONT font = (HFONT)SendMessageW(combo, WM_GETFONT, 0, 0);
    g_dropFont = font;

    // Unowned TOPMOST + NOACTIVATE: avoids focus steal / instant WM_KILLFOCUS
    // close on the opening click. Capture still gets outside clicks.
    g_dropSuppressKillFocus = true;
    g_dropReadyForOutside = false;
    g_dropPopup = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kDropPopupClass, L"",
        WS_POPUP,
        cr.left, cr.bottom, w, h, nullptr, nullptr, dllInstance(), nullptr);
    if (g_dropPopup) {
        comboLog(L"ShowDropPopup: created hwnd=%p at (%d,%d) %dx%d items=%zu",
                 (void*)g_dropPopup, cr.left, cr.bottom, w, h,
                 g_drop.items.size());
        // Same Win11 rounded corners + border colour as the settings panel.
        ui::apply(g_dropPopup);
        RedrawWindow(g_dropPopup, nullptr, nullptr,
                     RDW_INVALIDATE | RDW_UPDATENOW | RDW_ERASE);
        ShowWindow(g_dropPopup, SW_SHOWNOACTIVATE);
        SetCapture(g_dropPopup);
        g_dropSuppressKillFocus = false;
    } else {
        g_dropSuppressKillFocus = false;
        comboLog(L"ShowDropPopup: CreateWindowExW FAILED err=%lu",
                 (unsigned long)GetLastError());
    }
}

LRESULT CALLBACK dropPopupProc(HWND hwnd, UINT msg, WPARAM wParam,
                               LPARAM lParam) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;   // painted fully in WM_PAINT

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        comboLog(L"dropPopup WM_PAINT hwnd=%p %dx%d items=%zu", (void*)hwnd,
                 rc.right, rc.bottom, g_drop.items.size());
        HBRUSH bg = CreateSolidBrush(RGB(0x2D, 0x2D, 0x2D));
        FillRect(dc, &rc, bg);
        DeleteObject(bg);
        HPEN border = CreatePen(PS_SOLID, 1, RGB(0x4A, 0x4A, 0x4A));
        HGDIOBJ oldPen = SelectObject(dc, border);
        HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
        MoveToEx(dc, 0, 0, nullptr);
        LineTo(dc, rc.right, 0);
        LineTo(dc, rc.right, rc.bottom - 1);
        LineTo(dc, 0, rc.bottom - 1);
        LineTo(dc, 0, 0);
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(border);

        POINT pt;
        GetCursorPos(&pt);
        ScreenToClient(hwnd, &pt);
        const int rowH = 24;
        const ComboStyle st = comboStyle(true);
        for (size_t i = 0; i < g_drop.items.size(); ++i) {
            RECT rr = {1, 4 + static_cast<int>(i) * rowH,
                       rc.right - 1, 4 + static_cast<int>(i + 1) * rowH};
            const bool cur = static_cast<int>(i) == g_drop.selIndex;
            const bool hot = static_cast<int>(i) == g_drop.hotIndex;
            if (cur || hot) {
                HBRUSH rb = CreateSolidBrush(cur ? RGB(0x2A, 0x5D, 0x8F)
                                               : RGB(0x38, 0x38, 0x38));
                FillRect(dc, &rr, rb);
                DeleteObject(rb);
            }
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, cur || hot ? RGB(0xFF, 0xFF, 0xFF) : st.listText);
            HGDIOBJ oldF = g_dropFont ? SelectObject(dc, g_dropFont) : nullptr;
            DrawTextW(dc, g_drop.items[i].c_str(),
                      static_cast<int>(g_drop.items[i].size()), &rr,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            if (oldF) SelectObject(dc, oldF);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_MOUSEMOVE: {
        POINT pt = {static_cast<short>(LOWORD(lParam)),
                    static_cast<short>(HIWORD(lParam))};
        const int rowH = 24;
        int idx = (pt.y - 4) / rowH;
        if (idx < 0 || idx >= static_cast<int>(g_drop.items.size()))
            idx = -1;
        if (idx != g_drop.hotIndex) {
            g_drop.hotIndex = idx;
            InvalidateRect(hwnd, nullptr, TRUE);
        }
        return 0;
    }

    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP: {
        POINT pt = {static_cast<short>(LOWORD(lParam)),
                    static_cast<short>(HIWORD(lParam))};
        RECT rc;
        GetClientRect(hwnd, &rc);
        const bool inside = PtInRect(&rc, pt) != FALSE;
        if (!inside) {
            // Opening click is released on the combo (above the popup) while
            // we already have capture - that must not dismiss the list.
            if (!g_dropReadyForOutside) {
                if (msg == WM_LBUTTONUP) g_dropReadyForOutside = true;
                return 0;
            }
            HWND owner = g_drop.ownerCombo;
            if (GetCapture() == hwnd) ReleaseCapture();
            CloseDropPopup(owner);
            return 0;
        }
        if (msg == WM_LBUTTONDOWN) {
            g_dropReadyForOutside = true;
            return 0;   // select on release
        }
        g_dropReadyForOutside = true;
        const int rowH = 24;
        int idx = (pt.y - 4) / rowH;
        if (idx >= 0 && idx < static_cast<int>(g_drop.items.size())) {
            SendMessageW(g_drop.ownerCombo, CB_SETCURSEL, (WPARAM)idx, 0);
            const int id = (int)(INT_PTR)GetWindowLongW(g_drop.ownerCombo,
                                                        GWL_ID);
            SendMessageW(GetParent(g_drop.ownerCombo), WM_COMMAND,
                         MAKEWPARAM(id, CBN_SELCHANGE),
                         (LPARAM)g_drop.ownerCombo);
        }
        if (GetCapture() == hwnd) ReleaseCapture();
        CloseDropPopup(g_drop.ownerCombo);
        return 0;
    }

    case WM_CAPTURECHANGED:
        // Lost capture without a choice (Alt-Tab etc.) -> close.
        if ((HWND)lParam != hwnd && g_dropPopup == hwnd) {
            PostMessageW(hwnd, kMsgDropClose, 0, 0);
        }
        return 0;

    case kMsgDropClose:
        CloseDropPopup(g_drop.ownerCombo);
        return 0;

    case WM_KILLFOCUS:
        // Ignored during ShowDropPopup; otherwise a deferred close so the
        // opening click cannot instantly dismiss the list.
        if (!g_dropSuppressKillFocus) PostMessageW(hwnd, kMsgDropClose, 0, 0);
        return 0;

    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE) {
            if (GetCapture() == hwnd) ReleaseCapture();
            CloseDropPopup(g_drop.ownerCombo);
            return 0;
        }
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// The popup class proc must be registered before the first CreateWindow.
// dropPopupProc is defined below this function; register lazily in
// ShowDropPopup by pointing at the real proc through a trampoline: the
// registration there sets lpfnWndProc = dropPopupTrampoline, which simply
// forwards to dropPopupProc once it is linked.
LRESULT CALLBACK dropPopupTrampoline(HWND hwnd, UINT msg, WPARAM wParam,
                                     LPARAM lParam) {
    return dropPopupProc(hwnd, msg, wParam, lParam);
}

} // namespace

// Bring the popup down when the user clicks anywhere else or the combo
// itself closes. The popup is a child-less TOPMOST window of the same
// thread, so it can close itself on WM_KILLFOCUS; the extra hooks below
// handle the "combo clicked again" case.
void ensureDropPopupClosed(HWND combo) {
    if (g_dropPopup && g_drop.ownerCombo == combo)
        CloseDropPopup(combo);
}

bool showControlPanel(HWND owner) {
    PanelState state;
    state.settings = Settings::load();

    // comctl32 v6: modern themed controls. In the tray exe this already ran
    // at startup; when the panel is opened from inside a host DAW the DLL
    // does it here instead.
    ui::ensureModernControls();
    // The panel runs on its OWN thread (TrayApp panelThread). The comctl32
    // v6 activation context is per-thread: calling this on the panel thread
    // BEFORE the first control is created is what makes comctl32 load v6.
    // Without it every control here is v5: white field, white list, no dark
    // subthemes - exactly the "everything went light" symptom.
    ui::ensureModernControls();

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
    wc.hbrBackground = nullptr;   // surface painted in WM_PAINT
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    // Modal over whatever the host has active. Hosts call controlPanel() from
    // their GUI thread without passing a window, so take the active one.
    if (!owner) owner = GetActiveWindow();

    // Window size: plain client size (the custom title bar lives inside the
    // client area now; the 40 px strip was added to the height). Extra height
    // covers the looser section spacing under Output / Input / Buffer titles.
    RECT rc = {0, 0, 560, 632 + kCaptionH};
    const int ww = rc.right - rc.left;
    const int wh = rc.bottom - rc.top;

    // Centre on the owner, or on the primary work area.
    RECT anchor;
    if (!owner || !GetWindowRect(owner, &anchor))
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &anchor, 0);
    const int x = anchor.left + ((anchor.right - anchor.left) - ww) / 2;
    const int y = anchor.top + ((anchor.bottom - anchor.top) - wh) / 2;

    state.hwnd = CreateWindowExW(WS_EX_CONTROLPARENT, kClassName,
                                 L"new_ASIO - Settings",
                                 WS_POPUP, x, y, ww, wh, owner, nullptr,
                                 inst, nullptr);
    if (!state.hwnd) {
        UnregisterClassW(kClassName, inst);
        if (coOwned) CoUninitialize();
        return false;
    }
    SetWindowLongPtrW(state.hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));
    state.font = createUiFont();
    state.titleFont = createTitleFont();

    // Windows 11 chrome: follow the system light/dark mode, drop shadow,
    // rounded corners. The palette is decided BEFORE the window shows so
    // the first paint is already right.
    state.pal = ui::systemDark() ? kDark : kLight;
    state.offsetMs = state.settings.recordOffsetMs;
    comboLog(L"panel: systemDark=%d pal.bg=%06X comctl32=%p",
             (int)state.pal.dark, (unsigned)state.pal.bg,
             (void*)GetModuleHandleW(L"comctl32.dll"));
    ui::apply(state.hwnd);
    resetComboStyleState();

    PanelState* s = &state;
    const int m = 24;
    const int fullW = 560 - m * 2;
    // Custom dark title bar (see WM_PAINT/WM_NCHITTEST in panelProc):
    // borderless window, 40 px caption strip at the top of the client area.
    // All controls below are shifted down by kCaptionH so none hides under
    // the strip (the old white gap was the old caption; now the strip is
    // drawn over them unless we move them).
    const DWORD combo = WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST;
    // Output section (header 24 → combo 50, info 88).
    makeControl(s, L"COMBOBOX", L"", combo, m, 50 + kCaptionH, fullW, 300, kIdRender);
    makeControl(s, L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, m, 88 + kCaptionH, fullW, 20,
                kIdRenderInfo);

    // Input section (header 130 → checkbox 156, mic 190, loopback 228, info 266).
    makeControl(s, L"BUTTON", L"Record what is playing (loopback) instead of a microphone",
                WS_TABSTOP | BS_AUTOCHECKBOX, m, 156 + kCaptionH, fullW - 8, 22, kIdLoopback);
    makeControl(s, L"STATIC", L"Microphone", SS_LEFT, m, 190 + kCaptionH, 112, 20, 0);
    makeControl(s, L"COMBOBOX", L"", combo, m + 114, 186 + kCaptionH, fullW - 114, 300, kIdCapture);
    makeControl(s, L"STATIC", L"Loopback source", SS_LEFT, m, 228 + kCaptionH, 112, 20, 0);
    // Info line under the input pickers. It describes BOTH states (micro
    // or loopback device), so it gets the full width and a taller box:
    // long device names ellipsized instead of overwriting the row below.
    makeControl(s, L"COMBOBOX", L"", combo, m + 114, 224 + kCaptionH, fullW - 114, 300, kIdLoopbackDevice);
    makeControl(s, L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, m, 262 + kCaptionH, fullW, 20,
                kIdCaptureInfo);

    // Buffer section (header 304 → row 330, force 362, latency 386).
    makeControl(s, L"STATIC", L"Buffer size", SS_LEFT, m, 330 + kCaptionH, 92, 20, 0);
    makeControl(s, L"COMBOBOX", L"", combo, m + 96, 326 + kCaptionH, 132, 300, kIdBuffer);
    makeControl(s, L"STATIC", L"Sample rate", SS_LEFT, m + 254, 330 + kCaptionH, 92, 20, 0);
    makeControl(s, L"COMBOBOX", L"", combo, m + 350, 326 + kCaptionH, 132, 300, kIdRate);
    makeControl(s, L"BUTTON", L"Force this buffer size (ignore the host's choice)",
                WS_TABSTOP | BS_AUTOCHECKBOX, m, 362 + kCaptionH, fullW - 8, 22, kIdForceBuffer);
    makeControl(s, L"STATIC", L"", SS_LEFT, m, 386 + kCaptionH, fullW, 22, kIdLatencyInfo);

    // Recording offset: a slider, because the amount is a feel-and-listen
    // number, not a value anyone wants to type. Signed, -100..+100 ms in 5 ms
    // steps, with zero in the middle: the offset a take needs follows the
    // buffer size, so it has to be reachable in both directions from one
    // resting point. The trackbar works in unsigned positions, so the range is
    // 0..200 and kOffsetCenter is subtracted on the way in and added on the way
    // out (see the WM_HSCROLL handler and refreshInfo).
    makeControl(s, L"STATIC", L"Recording offset", SS_LEFT, m, 436 + kCaptionH, 200, 20, 0);
    HWND slider = makeControl(s, L"msctls_trackbar32", L"",
                              WS_TABSTOP | TBS_HORZ | TBS_AUTOTICKS | TBS_BOTH,
                              m, 458 + kCaptionH, fullW, 32, kIdOffset);
    if (slider) {
        SendMessageW(slider, TBM_SETRANGE, TRUE,
                     MAKELPARAM(0, 2 * kOffsetCenter));
        SendMessageW(slider, TBM_SETTICFREQ, kOffsetStep, 0);
        SendMessageW(slider, TBM_SETPAGESIZE, 0, 10);
        SendMessageW(slider, TBM_SETLINESIZE, 0, kOffsetStep);
        SendMessageW(slider, TBM_SETPOS, TRUE,
                     state.settings.recordOffsetMs + kOffsetCenter);
    }
    makeControl(s, L"STATIC", L"", SS_LEFT, m, 496 + kCaptionH, fullW, 22, kIdOffsetInfo);

    // Footer note.
    makeControl(s, L"STATIC",
                L"Applied when the host restarts the driver. Hosts that support it are "
                L"asked to restart automatically after OK.",
                SS_LEFT, m, 528 + kCaptionH, fullW, 34, 0);

    // Button row: owner-drawn accent OK, secondary Cancel, plain sound button.
    makeControl(s, L"BUTTON", L"", BS_OWNERDRAW, m, 576 + kCaptionH, 184, 32, kIdSoundCpl);
    SetWindowTextW(item(state.hwnd, kIdSoundCpl), L"Windows sound settings...");
    makeControl(s, L"BUTTON", L"OK", WS_TABSTOP | BS_OWNERDRAW, 560 - m - 186, 576 + kCaptionH, 92,
                32, kIdOkBtn);
    makeControl(s, L"BUTTON", L"Cancel", WS_TABSTOP | BS_OWNERDRAW, 560 - m - 88, 576 + kCaptionH, 88,
                32, kIdCancelBtn);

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

    // The controls only exist now; give them the system mode as well.
    ui::applyModeToChildren(state.hwnd);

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
    if (state.titleFont) DeleteObject(state.titleFont);
    UnregisterClassW(kClassName, inst);
    if (coOwned) CoUninitialize();
    return state.accepted;
}

} // namespace new_asio