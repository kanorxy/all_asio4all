// ui.cpp - Windows 11 look: runtime theming via uxtheme/DWM entry points.
//
// Resolved at runtime (GetModuleHandleW + GetProcAddress), so the DLL/tray
// keep loading on Windows versions without these entry points: every
// function degrades to plain defaults.
#include "ui.h"

#include <dwmapi.h>

#pragma comment(lib, "dwmapi.lib")

namespace new_asio {
namespace ui {

// Diagnostic log shared with ControlPanel.cpp (written next to the exe).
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

namespace {

// uxtheme private entry point (stable since Windows 7).
typedef HRESULT(WINAPI* PFNSWTA)(HWND, int, const void*, DWORD);

// SetWindowThemeAttribute attributes used here.
enum : int {
    kTMA_DROPSHADOW = 2,   // BOOL value: drop shadow around the window
    kTMA_APPMODE    = 14,  // int value: 0 default, 1 light, 2 dark
};

PFNSWTA swta() {
    static PFNSWTA fn = []() -> PFNSWTA {
        HMODULE ux = GetModuleHandleW(L"uxtheme.dll");
        if (!ux) ux = LoadLibraryW(L"uxtheme.dll");
        if (!ux) return nullptr;
        return reinterpret_cast<PFNSWTA>(
            GetProcAddress(ux, "SetWindowThemeAttribute"));
    }();
    return fn;
}

// CREATEACTCTXW exactly as Windows 11 defines it (minwinbase.h, build
// 22000+): 80 bytes including the trailing dwCreationFlags. Passing a
// smaller cbSize makes CreateActCtxW fail with ERROR_INVALID_PARAMETER -
// verified with a standalone probe.
struct ActCtxInfo {
    DWORD   cbSize;                 // 0
    LPCWSTR lpAssemblyDirectory;    // 4
    LPCWSTR lpResourceName;         // 12
    LPCWSTR lpApplicationName;      // 20
    HMODULE hModule;                // 28
    DWORD   Flags;                  // 36
    BYTE*   pManifestBuffer;        // 40
    ULONG   cbManifestBuffer;       // 48
    ULONG   cbManifestBufferOwner;  // 52
    void*   pfnRefActCtx;           // 56
    DWORD   dwCreationFlags;        // 64, struct padded to 80
};

// A runtime manifest depending on comctl32 v6, the same XML every modern
// app ships as a static resource. A static resource is not usable here:
// MinGW objects and the CRT embed their own manifests and the linker drops
// ours ("multiple non-default manifests").
const wchar_t kCc6Manifest[] =
    L"<assembly xmlns='urn:schemas-microsoft-com:asm.v1' manifestVersion='1.0'>\n"
    L"  <dependency>\n"
    L"    <dependentAssembly>\n"
    L"      <assemblyIdentity type='win32' "
    L"name='Microsoft.Windows.Common-Controls' version='6.0.0.0' "
    L"processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'/>\n"
    L"    </dependentAssembly>\n"
    L"  </dependency>\n"
    L"</assembly>\n";

// Buffer and context must outlive every control; both are process-wide.
BYTE   g_manifestBytes[sizeof(kCc6Manifest)];
HANDLE g_actCtx = nullptr;

} // namespace

void ensureModernControls() {
    HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
    if (!kb) kb = GetModuleHandleW(L"kernel32.dll");
    if (!kb) return;

    typedef HANDLE(*PFNCREATE)(ActCtxInfo*);
    typedef BOOL(*PFNACTIVATE)(HANDLE, ULONG_PTR*);
    auto create = reinterpret_cast<PFNCREATE>(
        GetProcAddress(kb, "CreateActCtxW"));
    auto activate = reinterpret_cast<PFNACTIVATE>(
        GetProcAddress(kb, "ActivateActCtx"));
    if (!create || !activate) return;

    if (!g_actCtx) {
        memcpy(g_manifestBytes, kCc6Manifest, sizeof(kCc6Manifest));

        ActCtxInfo cci = {};
        cci.cbSize = sizeof(cci);              // 80 on Windows 11
        cci.pManifestBuffer = g_manifestBytes;
        cci.cbManifestBuffer = sizeof(kCc6Manifest);
        cci.cbManifestBufferOwner = sizeof(kCc6Manifest);

        g_actCtx = create(&cci);
    }
    if (!g_actCtx) return;

    // Activation contexts are per-thread. The panel runs on its own thread,
    // so activate on the CALLING thread every time; the call is refcounted.
    ULONG_PTR cookie = 0;
    activate(g_actCtx, &cookie);
}

bool systemDark() {
    // The per-user "Choose your mode" switch (Settings > Personalise >
    // Colours). 1 = light apps, 0 = dark.
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes"
                      L"\\Personalize",
                      0, KEY_READ, &key) != ERROR_SUCCESS)
        return false;
    DWORD value = 0;
    DWORD size = sizeof(value);
    DWORD type = 0;
    const LONG r = RegQueryValueExW(key, L"AppsUseLightTheme", nullptr, &type,
                                    reinterpret_cast<LPBYTE>(&value), &size);
    RegCloseKey(key);
    if (r != ERROR_SUCCESS || type != REG_DWORD) return false;
    return value == 0;
}

bool themed() {
    HMODULE ux = GetModuleHandleW(L"uxtheme.dll");
    return ux != nullptr;
}

// DarkMode_Combobox: comctl32 v6 exposes a dedicated dark subtheme for the
// combo box itself. "DarkMode_Explorer" themes the checkbox/button parts but
// comctl32's combo part ignores it and keeps the light (v5) palette, which
// is why the selects stayed white while checkboxes went dark. Verified with
// a running-process probe: comctl32 6.0 is loaded; the part subtheme is the
// remaining lever.
bool comboDarkTheme(HMODULE ux) {
    typedef HRESULT(WINAPI* PFNSWTH)(HWND, PCWSTR, PCWSTR);
    auto swth = reinterpret_cast<PFNSWTH>(
        GetProcAddress(ux, "SetWindowTheme"));
    return swth != nullptr;
}

void applyMode(HWND hwnd, bool dark, bool combo) {
    if (auto fn = swta()) {
        // Tell the theme engine which mode this window's controls use, so
        // combos, checkboxes and buttons render with the right palette.
        const int mode = dark ? 2 : 1;
        fn(hwnd, kTMA_APPMODE, &mode, sizeof(mode));
    }

    // APP MODE is inherited by children only when they are created under an
    // already-themed parent. These controls are created first and themed
    // after, so each one needs its own theme. SetWindowTheme is the public
    // uxtheme entry point and is what actually repaints a standard control
    // (combo, checkbox, static) with the dark palette.
    HMODULE ux = GetModuleHandleW(L"uxtheme.dll");
    if (!ux) ux = LoadLibraryW(L"uxtheme.dll");
    if (ux && comboDarkTheme(ux)) {
        typedef HRESULT(WINAPI* PFNSWTH)(HWND, PCWSTR, PCWSTR);
        auto swth = reinterpret_cast<PFNSWTH>(
            GetProcAddress(ux, "SetWindowTheme"));
        // DarkMode_Combobox: comctl32 v6 exposes a dedicated dark subtheme
        // for the combo box itself. "DarkMode_Explorer" themes the
        // checkbox/button parts but the combo part ignores it and keeps the
        // light (v5) palette, which is why the selects stayed white while
        // checkboxes went dark.
        // Dark: dedicated comctl32 subthemes. Light: explicit Explorer /
        // Combobox parts so a previous DarkMode_* stick does not linger when
        // the user switches the system theme while the tray stays running.
        const wchar_t* theme = dark
            ? (combo ? L"DarkMode_Combobox" : L"DarkMode_Explorer")
            : (combo ? L"Combobox" : L"Explorer");
        swth(hwnd, theme, nullptr);
    }
}

BOOL CALLBACK applyModeChildProc(HWND child, LPARAM dark) {
    applyMode(child, dark != FALSE);
    return TRUE;
}

void applyModeToChildren(HWND hwnd) {
    const BOOL dark = systemDark() ? TRUE : FALSE;
    EnumChildWindows(hwnd, applyModeChildProc, dark);
}

void apply(HWND hwnd) {
    const bool dark = systemDark();

    // GetModuleHandleW only reports what is ALREADY loaded. Nothing else in
    // the tray process pulls dwmapi in, so the handle came back null on every
    // run and the whole block below was skipped: no dark caption, no rounded
    // corners, and combo_debug.log filled up with "dwmapi.dll NOT loaded".
    // Load it the same way uxtheme is loaded above.
    HMODULE dwm = GetModuleHandleW(L"dwmapi.dll");
    if (!dwm) dwm = LoadLibraryW(L"dwmapi.dll");
    if (dwm) {
        typedef HRESULT(*PFNDWMSET)(HWND, DWORD, const void*, DWORD);
        auto set = reinterpret_cast<PFNDWMSET>(
            GetProcAddress(dwm, "DwmSetWindowAttribute"));
        if (set) {
            // Dark title bar to match the system mode (attr 19 old builds,
            // 20 on 20H1+). Log the result: if this fails the caption stays
            // light and the failure is in DWM, not in our code.
            const DWORD darkMode = dark ? 1 : 0;
            const HRESULT h19 = set(hwnd, 19, &darkMode, sizeof(darkMode));
            const HRESULT h20 = set(hwnd, 20, &darkMode, sizeof(darkMode));
            // Win11 DWM attrs (dwmapi.h): 33 = WINDOW_CORNER_PREFERENCE
            // (2 = DWMWCP_ROUND), 34 = BORDER_COLOR. The old code wrote
            // "round=2" into attr 34, which set a near-black border colour
            // and never asked for rounded corners.
            const DWORD round = 2; // DWMWCP_ROUND
            const HRESULT h33 = set(hwnd, 33, &round, sizeof(round));
            const COLORREF border = dark ? RGB(0x5A, 0x5A, 0x5A)
                                        : RGB(0xB4, 0xB4, 0xB4);
            const HRESULT h34 = set(hwnd, 34, &border, sizeof(border));
            comboLogW2(L"dwm: dark=%d attr19=0x%08X attr20=0x%08X attr33=0x%08X attr34=0x%08X hwnd=%p",
                       (int)dark, (unsigned)h19, (unsigned)h20,
                       (unsigned)h33, (unsigned)h34, (void*)hwnd);
            // Force a non-client redraw so the caption picks up the new mode.
            SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                         SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE |
                         SWP_NOZORDER | SWP_NOOWNERZORDER);
            RedrawWindow(hwnd, nullptr, nullptr,
                         RDW_UPDATENOW | RDW_ALLCHILDREN | RDW_FRAME);
        }
    } else {
        comboLogW2(L"dwm: dwmapi.dll NOT loaded");
    }

    if (auto fn = swta()) {
        const int mode = dark ? 2 : 1;
        fn(hwnd, kTMA_APPMODE, &mode, sizeof(mode));
        const BOOL shadow = TRUE;
        fn(hwnd, kTMA_DROPSHADOW, &shadow, sizeof(shadow));
    }

    applyModeToChildren(hwnd);
}

} // namespace ui
} // namespace new_asio