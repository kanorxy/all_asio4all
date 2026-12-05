// ControlPanel.h - the driver's settings window (the ASIO4ALL-style panel).
#pragma once

#include <windows.h>

namespace new_asio {

// Shows the modal settings dialog. Returns true when the user pressed OK
// (settings already saved), false on Cancel/close.
bool showControlPanel(HWND owner);

} // namespace new_asio
