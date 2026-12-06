// TrayApp.cpp - new_ASIO_tray.exe: the driver's control panel in the tray.
//
// Why a separate EXE: the panel used to live only inside the DLL, so it could be
// opened only from a running ASIO host (ASIOControlPanel). That meant "configure
// the driver" required launching a DAW first. This program keeps an icon in the
// notification area and opens the SAME panel on demand, with no host running.
//
// It shares ControlPanel.cpp and Settings.cpp with the DLL, so there is exactly
// one implementation of the settings window. Settings live in
// HKCU\SOFTWARE\new_ASIO, which is what the driver reads on its next start, so
// the tray and the driver never need to talk to each other.
//
// Everything here runs as the logged-in user: no elevation, no service.
#include <windows.h>
#include <shellapi.h>
#include <commctrl.h>
#include <string>
#include <cmath>
#include <cstdint>

#include "ControlPanel.h"
#include "Settings.h"
#include "ui.h"

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")

namespace {

const wchar_t* kWindowClass = L"new_ASIO_TrayHost";
const wchar_t* kWindowTitle = L"new_ASIO tray";
const wchar_t* kMutexName   = L"Local\\new_ASIO_tray_singleton";
const wchar_t* kRunKey      = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const wchar_t* kRunValue    = L"new_ASIO_tray";

const UINT kTrayMessage = WM_APP + 1;

enum : int {
    kIdSettings  = 1001,
    kIdLoopback  = 1002,
    kIdSoundCpl  = 1003,
    kIdAutostart = 1004,
    kIdAbout     = 1005,
    kIdExit      = 1006,
};

HINSTANCE g_instance = nullptr;
HWND      g_window   = nullptr;
HICON     g_icon     = nullptr;
HANDLE    g_panelThread = nullptr;

// ---------------------------------------------------------------- icon

// The tray icon is the whole visible presence of this program, so it is drawn
// rather than borrowed from a system resource: a filled circle with a waveform
// through it. Built as a 32-bit ARGB DIB and handed to CreateIconIndirect.
HICON makeIcon(int size) {
    BITMAPV5HEADER bi = {};
    bi.bV5Size        = sizeof(bi);
    bi.bV5Width       = size;
    bi.bV5Height      = -size;          // negative = top-down rows
    bi.bV5Planes      = 1;
    bi.bV5BitCount    = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask     = 0x00FF0000;
    bi.bV5GreenMask   = 0x0000FF00;
    bi.bV5BlueMask    = 0x000000FF;
    bi.bV5AlphaMask   = 0xFF000000;

    HDC screen = GetDC(nullptr);
    void* bits = nullptr;
    HBITMAP color = CreateDIBSection(screen, reinterpret_cast<BITMAPINFO*>(&bi),
                                     DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!color || !bits) return nullptr;

    auto* px = static_cast<uint32_t*>(bits);
    for (int i = 0; i < size * size; ++i) px[i] = 0;

    const double cx = (size - 1) / 2.0;
    const double cy = (size - 1) / 2.0;
    const double half = size / 2.0;
    const double corner = size * 0.24;   // Windows 11 tile corner radius

    // Background: a Windows 11 style rounded-square tile in the system accent
    // blue, with a one-pixel alpha ramp so the edge is not jagged.
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const double qx = std::fabs(x - cx) - (half - corner);
            const double qy = std::fabs(y - cy) - (half - corner);
            const double ox = qx > 0.0 ? qx : 0.0;
            const double oy = qy > 0.0 ? qy : 0.0;
            const double outside = std::hypot(ox, oy);
            const double mn = qx < qy ? qx : qy;
            const double inside = mn > 0.0 ? 0.0 : mn;
            double a = corner - (outside + inside);
            if (a <= 0.0) continue;
            if (a > 1.0) a = 1.0;
            const uint32_t alpha = static_cast<uint32_t>(a * 255.0);
            px[y * size + x] = (alpha << 24) | (0x00 << 16) | (0x67 << 8) | 0xC0;
        }
    }

    // Waveform: three cycles across the tile, two pixels thick.
    const double left  = size * 0.18;
    const double right = size * 0.82;
    const double amp   = size * 0.22;
    const int thickness = size >= 24 ? 2 : 1;

    for (int x = static_cast<int>(left); x <= static_cast<int>(right); ++x) {
        const double t = (x - left) / (right - left);
        const double yf = cy + amp * std::sin(t * 6.0 * 3.14159265358979);
        for (int dy = -thickness; dy <= thickness; ++dy) {
            const int y = static_cast<int>(yf + 0.5) + dy;
            if (y < 0 || y >= size || x < 0 || x >= size) continue;
            px[y * size + x] = 0xFFFFFFFF;
        }
    }

    // The mask is unused when the colour bitmap carries alpha, but
    // CreateIconIndirect still requires one.
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);

    ICONINFO ii = {};
    ii.fIcon    = TRUE;
    ii.hbmColor = color;
    ii.hbmMask  = mask;
    HICON icon = CreateIconIndirect(&ii);

    DeleteObject(color);
    DeleteObject(mask);
    return icon;
}

// ---------------------------------------------------------------- autostart

std::wstring exePath() {
    wchar_t buf[MAX_PATH * 2] = {0};
    GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
    return buf;
}

bool autostartEnabled() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return false;
    wchar_t buf[1024] = {0};
    DWORD size = sizeof(buf);
    DWORD type = 0;
    const LONG r = RegQueryValueExW(key, kRunValue, nullptr, &type,
                                    reinterpret_cast<LPBYTE>(buf), &size);
    RegCloseKey(key);
    if (r != ERROR_SUCCESS || type != REG_SZ) return false;
    return buf[0] != L'\0';
}

void setAutostart(bool on) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_WRITE,
                        nullptr, &key, nullptr) != ERROR_SUCCESS)
        return;

    if (on) {
        std::wstring cmd = L"\"" + exePath() + L"\"";
        RegSetValueExW(key, kRunValue, 0, REG_SZ,
                       reinterpret_cast<const BYTE*>(cmd.c_str()),
                       static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(key, kRunValue);
    }
    RegCloseKey(key);
}

// ---------------------------------------------------------------- panel

// The panel runs its own modal message loop, so it gets its own thread: the
// tray keeps responding while the window is open, and clicking the icon twice
// does not stack two panels.
DWORD WINAPI panelThread(LPVOID) {
    new_asio::showControlPanel(nullptr);
    return 0;
}

void openPanel() {
    if (g_panelThread) {
        DWORD code = 0;
        if (GetExitCodeThread(g_panelThread, &code) && code == STILL_ACTIVE) {
            // Already open: bring it to the front instead of opening a second one.
            HWND panel = FindWindowW(L"new_ASIO_ControlPanel", nullptr);
            if (panel) {
                SetForegroundWindow(panel);
                return;
            }
        }
        CloseHandle(g_panelThread);
        g_panelThread = nullptr;
    }
    g_panelThread = CreateThread(nullptr, 0, panelThread, nullptr, 0, nullptr);
}

// ---------------------------------------------------------------- tray

void addIcon() {
    NOTIFYICONDATAW nid = {};
    nid.cbSize           = sizeof(nid);
    nid.hWnd             = g_window;
    nid.uID              = 1;
    nid.uFlags           = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = kTrayMessage;
    nid.hIcon            = g_icon;

    const new_asio::Settings s = new_asio::Settings::load();
    const wchar_t* mode = s.captureLoopback ? L"loopback" : L"microphone";
    wsprintfW(nid.szTip, L"new_ASIO - input: %s", mode);

    Shell_NotifyIconW(NIM_ADD, &nid);
}

void removeIcon() {
    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd   = g_window;
    nid.uID    = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
}

void balloon(const wchar_t* title, const wchar_t* text) {
    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd   = g_window;
    nid.uID    = 1;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO;
    wcsncpy(nid.szInfoTitle, title, ARRAYSIZE(nid.szInfoTitle) - 1);
    wcsncpy(nid.szInfo, text, ARRAYSIZE(nid.szInfo) - 1);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

// Runs one menu command. Both the popup menu and WM_COMMAND go through here, so
// a command means the same thing however it arrives (menu click, or a message
// from outside such as a shortcut or a test).
void runCommand(UINT cmd) {
    switch (cmd) {
    case kIdSettings:
        openPanel();
        break;

    case kIdLoopback: {
        new_asio::Settings cur = new_asio::Settings::load();
        cur.captureLoopback = !cur.captureLoopback;
        cur.save();
        addIcon();   // refresh the tooltip
        balloon(L"new_ASIO",
                cur.captureLoopback
                    ? L"Input now records what is playing (loopback). Restart the host to apply."
                    : L"Input now records the microphone. Restart the host to apply.");
        break;
    }

    case kIdSoundCpl:
        ShellExecuteW(nullptr, L"open", L"control.exe", L"mmsys.cpl", nullptr, SW_SHOWNORMAL);
        break;

    case kIdAutostart: {
        const bool on = !autostartEnabled();
        setAutostart(on);
        balloon(L"new_ASIO", on ? L"Starts with Windows." : L"Will not start with Windows.");
        break;
    }

    case kIdAbout:
        MessageBoxW(nullptr,
                    L"new_ASIO - ASIO driver on the Windows shared-mode engine.\n\n"
                    L"Settings are stored in HKCU\\SOFTWARE\\new_ASIO and are picked up\n"
                    L"the next time a host starts the driver.\n\n"
                    L"Recording what the browser plays: tick\n"
                    L"\"Record what is playing (loopback)\".",
                    L"About new_ASIO", MB_OK | MB_ICONINFORMATION);
        break;

    case kIdExit:
        DestroyWindow(g_window);
        break;

    default:
        break;
    }
}

void showMenu() {
    new_asio::Settings s = new_asio::Settings::load();

    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kIdSettings, L"Settings...");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (s.captureLoopback ? MF_CHECKED : MF_UNCHECKED),
                kIdLoopback, L"Record what is playing (loopback)");
    AppendMenuW(menu, MF_STRING, kIdSoundCpl, L"Windows sound settings...");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (autostartEnabled() ? MF_CHECKED : MF_UNCHECKED),
                kIdAutostart, L"Start with Windows");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kIdAbout, L"About");
    AppendMenuW(menu, MF_STRING, kIdExit, L"Exit");

    // Required so the menu closes when the user clicks elsewhere.
    SetForegroundWindow(g_window);

    POINT pt;
    GetCursorPos(&pt);
    const UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                                    pt.x, pt.y, 0, g_window, nullptr);
    DestroyMenu(menu);

    // A zero return means the user dismissed the menu; anything else is a choice.
    if (cmd) runCommand(cmd);
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case kTrayMessage:
        switch (LOWORD(lParam)) {
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK:
            openPanel();
            return 0;
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU:
            showMenu();
            return 0;
        }
        return 0;

    case WM_COMMAND:
        // Same dispatcher as the popup menu: a command from outside behaves
        // exactly like the menu item, which is what makes the tray scriptable.
        runCommand(LOWORD(wParam));
        return 0;

    case WM_TIMER:
        // Explorer restarted: the icon is gone, put it back.
        if (wParam == 1) { addIcon(); KillTimer(hwnd, 1); }
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, 1);
        removeIcon();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR, int) {
    g_instance = instance;

    // Pull comctl32 v6 in before anything creates a control, so every window
    // (tray menu balloons, settings panel) renders with the modern theme.
    new_asio::ui::ensureModernControls();

    // One tray icon per user session. A second launch just exits quietly.
    HANDLE mutex = CreateMutexW(nullptr, TRUE, kMutexName);
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        // Someone already runs: open their panel instead of adding a second icon.
        HWND existing = FindWindowW(kWindowClass, kWindowTitle);
        if (existing) PostMessageW(existing, WM_COMMAND, kIdSettings, 0);
        return 0;
    }

    INITCOMMONCONTROLSEX icc = {};
    icc.dwSize = sizeof(icc);
    icc.dwICC  = ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icc);

    g_icon = makeIcon(32);
    if (!g_icon) g_icon = LoadIconW(nullptr, reinterpret_cast<LPCWSTR>(IDI_APPLICATION));

    WNDCLASSEXW wc = {};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = wndProc;
    wc.hInstance     = instance;
    wc.hIcon         = g_icon;
    wc.hCursor       = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&wc)) return 1;

    // A normal top-level window that is never shown. NOT HWND_MESSAGE: a
    // message-only window cannot be brought to the foreground, so TrackPopupMenu
    // would open a menu that never dismisses, and it does not receive broadcast
    // messages such as TaskbarCreated. Both are required here.
    g_window = CreateWindowExW(WS_EX_TOOLWINDOW, kWindowClass, kWindowTitle,
                               WS_POPUP, 0, 0, 0, 0,
                               nullptr, nullptr, instance, nullptr);
    if (!g_window) return 1;

    addIcon();

    // Explorer can restart (crash, update) and drop every tray icon. Registering
    // for the broadcast and re-adding on a timer keeps the icon present.
    const UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    if (taskbarCreated) {
        // The broadcast is handled in the message loop below; the timer is a
        // cheap safety net for the case where the broadcast is missed.
        SetTimer(g_window, 1, 5000, nullptr);
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (taskbarCreated && msg.message == taskbarCreated) {
            addIcon();
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_panelThread) {
        WaitForSingleObject(g_panelThread, 2000);
        CloseHandle(g_panelThread);
    }
    if (g_icon) DestroyIcon(g_icon);
    if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
    return 0;
}
