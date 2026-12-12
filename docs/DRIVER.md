# new_ASIO — driver capabilities

A short, ordered reference for what this driver actually does. Most important
first. Every statement here is traceable to a file in `src/`.

> **Keep this file current.** Any change to driver behaviour, the control panel,
> the tray, the settings schema, the latency model, or the build must be
> recorded here in the same commit that makes the change. A feature that is not
> in this document does not exist as far as anyone reading the repo is
> concerned. If you add, remove, or retune something, edit the matching section
> and note the change under [Change log](#change-log).

---

## 1. ASIO driver on top of WASAPI shared mode

`new_ASIO64.dll` is a 64-bit ASIO driver that implements the ASIO host
interface over Windows shared-mode WASAPI. It does not own the audio device and
does not take exclusive control, so other applications keep playing while a
host is open.

- Exports: 21 ASIO entry points (`ASIOInit` … `ASIOOutputReady`) plus
  `DllGetClassObject`, `DllCanUnloadNow`, `DllRegisterServer`,
  `DllUnregisterServer`. See `src/new_ASIO.def`.
- Registration is COM-based through `DllRegisterServer`; no manual registry
  editing is needed to make a host see the driver.
- Source: `src/Exports.cpp`, `src/AsioDriver.cpp`, `src/AsioInterface.h`.

## 2. Duplex capture and playback

The engine runs a capture stream and a render stream at the same time, each
with its own ring buffer and preroll, and hands frames to the host through the
ASIO buffer callbacks. This is the reason the driver exists: record and monitor
simultaneously through one device.

- Source: `src/WasapiEngine.cpp` (`WasapiEngine::start`, the pump threads),
  `src/RingBuffer.h`.

## 3. Loopback capture — record what is playing

Instead of a microphone, the input can be attached to a **render** endpoint and
receive exactly what that endpoint is playing: a browser, a player, anything.
This is what makes "record the sound from the browser" work.

- Implemented with `AUDCLNT_STREAMFLAGS_LOOPBACK` on a render endpoint.
- Loopback cannot use the `IAudioClient3` short-period path, so it always asks
  for a shallow shared-mode period instead.
- A loopback stream only produces data while something is actually playing; a
  silent endpoint delivers no frames, which is expected behaviour and not a
  hang.
- Selectable in the control panel (checkbox plus a loopback source combo) and
  toggleable from the tray menu.
- Source: `src/WasapiEngine.cpp` (loopback branch), `src/ControlPanel.cpp`
  (`kIdLoopback`, `kIdLoopbackDevice`), `src/TrayApp.cpp`.

## 4. Band-limited resampling

Sample-rate conversion uses a windowed-sinc polyphase filter with its cutoff at
the lower of the two Nyquist frequencies, so content above the destination
Nyquist cannot fold back as aliasing.

This replaced a 4-point cubic Hermite interpolator evaluated on a one-sample
history window, which aliased on every sample: a 1 kHz tone measured THD+N of
0.0 dB, meaning as much noise energy as signal. On guitar it sounded like a wall
of hiss. The current filter is not cosmetic polish; it is the difference between
usable and unusable.

- Source: `src/Resampler.h`.

## 5. Buffer size and sample rate

- Buffer: 32 … 2048 frames, granularity 16, preferred 128. The panel offers
  32, 64, 128, 256, 512, 1024, 2048.
- Sample rate: 8000 … 192000 Hz accepted by the driver. The panel offers 44100,
  48000, 88200, 96000, 176400, 192000.
- "Force this buffer size" pins a single legal size so the host has no choice,
  the same behaviour ASIO4ALL uses when stability matters more than flexibility.
- Settings are re-read on every `getBufferSize` call, so a change made in the
  panel is visible to a host that re-queries after `kAsioResetRequest`.
- Source: `src/AsioDriver.cpp` (`kMinBuffer`, `kMaxBuffer`, `kGranularity`,
  `getBufferSize`), `src/ControlPanel.cpp` (`kBufferSizes`, `kRates`).

## 6. Latency reporting and the recording offset

`getLatencies` reports an honest budget rather than a flattering one:

```
inputLatency  = bufferSize_ + max(capturePeriod, captureStreamLatency)
                             + capturePreroll (+ capturePeriod again for loopback)
outputLatency = bufferSize_ + max(renderPeriod,  renderStreamLatency)
                             + renderPreroll
```

Period and `GetStreamLatency` overlap, so the larger of the two is used instead
of summing them.

On top of that sits the **recording offset**, a manual calibration trim:

- Range **−100 … +100 ms in 5 ms steps**, slider centred on zero.
- Positive pulls the take **earlier** on the host timeline; negative pushes it
  **later**. Both directions are needed because the offset a take requires
  tracks the buffer size, so one resting point has to serve both ways.
- It changes only the number reported to the host. The audio path is never
  touched.
- The reported input latency is clamped at zero: a negative offset can only give
  back latency that actually exists. At a 256-frame buffer there is roughly
  5 ms of ASIO block to give back, so a large negative setting is limited by
  reality, and the panel label says so.
- Stored as a DWORD in the registry and reinterpreted as signed on load; the
  previous range check silently discarded every negative value.
- Source: `src/AsioDriver.cpp` (`getLatencies`), `src/Settings.cpp`
  (`RecordOffsetMs`), `src/ControlPanel.cpp` (`kOffsetCenter`, `kOffsetStep`,
  `WM_HSCROLL`).

## 7. Control panel

A custom-drawn Win11-style panel, opened from the tray.

- Three sections: **Output**, **Input**, **Buffer and sample rate**, then the
  recording offset slider and the footer.
- Rounded corners and a 1 px border drawn through DWM
  (`DWMWA_WINDOW_CORNER_PREFERENCE`, `DWMWA_BORDER_COLOR`), with the DLL loaded
  through `LoadLibraryW` — `GetModuleHandleW` never loads it, which is why the
  attributes silently failed before.
- Light and dark palette follow the system setting, decided before the window is
  shown so the first paint is already correct.
- Owner-drawn accent OK button, secondary Cancel, plain "Windows sound
  settings…" shortcut.
- Layout is a fixed vertical rhythm: header to first control ~10 px, rows ~38 px
  apart, hairline between the last text of a section and the next header. The
  hairline is positioned per section; it used to be a fixed y that cut through
  the Input info line.
- Source: `src/ControlPanel.cpp`, `src/ui.cpp`.

## 8. Tray application

`new_ASIO_tray.exe` is the always-available entry point.

- Menu: Settings…, loopback toggle, Windows sound settings…, autostart toggle,
  About, Exit.
- Autostart writes `new_ASIO_tray` under
  `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`.
- The tray must run **non-elevated**: an elevated tray cannot post window
  messages to a non-elevated panel (UIPI blocks it), so the settings window
  would never open.
- Source: `src/TrayApp.cpp`.

## 9. Settings storage

Everything lives under `HKCU\SOFTWARE\new_ASIO`, so the panel works without
elevation and every host on the machine sees the same configuration.

| Value | Type | Meaning |
| --- | --- | --- |
| `RenderDevice` | REG_SZ | output endpoint id; empty = Windows default |
| `CaptureDevice` | REG_SZ | input endpoint id; empty = Windows default |
| `LoopbackDevice` | REG_SZ | render endpoint tapped in loopback mode |
| `CaptureLoopback` | REG_DWORD | 1 = record what is playing |
| `BufferFrames` | REG_DWORD | 32 … 2048 |
| `SampleRate` | REG_DWORD | 8000 … 192000 |
| `ForceBufferSize` | REG_DWORD | 1 = pin the buffer size |
| `RecordOffsetMs` | REG_DWORD | signed −100 … +100, stored as two's complement |

- Source: `src/Settings.h`, `src/Settings.cpp`.

## 10. Tooling and build

- `build.ps1` builds both targets with MinGW g++ and can install the DLL into
  `C:\Program Files\Common Files\ASIO` (needs elevation; `-NoInstall` skips it).
  It tolerates the Microsoft Store Python stub, which exits 9009 and used to
  kill the build.
- A `post-checkout` git hook rebuilds after a branch switch so the binaries on
  disk always match the checked-out source. It runs `-NoInstall` because a hook
  cannot answer a UAC prompt, skips file-only checkouts, and is disabled with
  `ASIO_NO_HOOK=1`. The hook lives in `tools/hooks/` and is installed by
  `tools/install-hooks.ps1`, because `.git/hooks` is not cloned.
- Five test binaries exercise the engine: `asio_echo_test`,
  `asio_capture_only_test`, `asio_loopback_capture_test`, `endpoint_echo_test`,
  `loopback_gain_test`, plus `list_endpoints` for enumerating devices.
- Source: `build.ps1`, `tools/`, `src/*_test.cpp`.

## Known limits

- Shared mode only. No exclusive-mode or kernel-streaming path, so the floor on
  latency is set by the Windows shared-mode engine period, not by this driver.
- A negative recording offset cannot exceed the real input latency; the driver
  clamps at zero rather than reporting a negative sample count.
- Loopback delivers nothing while the tapped endpoint is silent.
- The panel cannot know the engine period or preroll (the engine lives in the
  host process), so it never quotes a sample budget for the offset.

---

## Change log

One line per behaviour change, newest first. Add an entry in the same commit as
the change.

| Date | Change |
| --- | --- |
| 2026-12-11 | Recording offset reworked to a signed −100 … +100 ms range in 5 ms steps, slider centred on zero; driver clamps reported latency at zero; negative values now survive the registry round trip. |
| 2026-12-11 | Panel vertical rhythm fixed: tighter headers, looser rows, hairline no longer cuts through the Input info line. |
| 2026-12-11 | `post-checkout` hook added so switching branches always rebuilds. |
| 2026-12-11 | DWM corner/border attributes actually applied (`LoadLibraryW` instead of `GetModuleHandleW`). |
| 2026-12-11 | Recording offset applied after the latency assignment instead of being overwritten by it. |
