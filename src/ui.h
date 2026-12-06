// ui.h - Windows 11 look: runtime theming via uxtheme private entry points.
//
// Resolved at runtime (GetModuleHandleW("uxtheme.dll") + GetProcAddress), so
// the DLL/tray keep loading on Windows versions without these entry points:
// every function degrades to plain defaults.
#pragma once
#include <windows.h>

namespace new_asio {
namespace ui {

// Orders comctl32 v6 (the modern controls) into this process so common
// controls are themed. Call once at startup, before any window is created.
// A static manifest resource cannot be used here: MinGW objects and the CRT
// already embed manifests, and ld drops ours when merging. This is the same
// effect, done at runtime instead.
void ensureModernControls();

// True when the system runs apps in dark mode (Settings > Personalise >
// Colours > "Choose your mode" = Dark, per-user setting).
bool systemDark();

// Pushes the current light/dark mode onto an existing window and all its
// child controls. Call after the controls are created, then again whenever
// the user changes the system theme (WM_SETTINGCHANGE).
void applyModeToChildren(HWND hwnd);

// Themes one window (top-level or child) light or dark. Standard controls
// need this on themselves: the parent's mode is not inherited by children
// created before the parent was themed. Combo boxes get the dedicated
// comctl32 dark subtheme; everything else gets DarkMode_Explorer.
void applyMode(HWND hwnd, bool dark, bool combo = false);

// True when visual styles are active.
bool themed();

// Applies the app-wide theme: match the system light/dark mode, enable drop
// shadows, and give the top-level window its rounded corners.
void apply(HWND hwnd);

} // namespace ui
} // namespace new_asio