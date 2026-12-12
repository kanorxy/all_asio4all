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

### Settings propagation

The panel can run in two places: the Control Panel button inside the host (in
process, on the driver itself) and the tray app, which is a separate process with
no channel to the driver instance inside a DAW. The registry is therefore the
only shared state, and the driver polls it: a watcher thread reads
`HKCU\SOFTWARE\new_ASIO` every 500 ms and compares it with the last settings it
acted on.

What the host is told depends on what changed:

- **Offset only** -> `kAsioLatenciesChanged`. Cheap, and it is exactly what the
  host needs to re-read `getLatencies()`. The new value applies to the next
  recording pass, not to material already captured, because the offset only
  changes what the driver *reports*; the audio path is untouched.
- **Device, buffer size, rate, loopback or force-buffer** ->
  `kAsioResetRequest`, because the host owns the buffer layout and has to stop,
  dispose and re-create the buffers itself. The buffer thread also reconfigures
  the engine from the new settings.

A single OK in the panel writes every value, so the watcher waits one poll tick
before acting: a burst of registry writes collapses into one notification.
`kAsioLatenciesChanged` is deliberately not sent on a fresh `start()` - Audition
answers that with `stop()` + reopen in a loop, which is why the watcher only
reports a change once the value has been stable.

`src/settings_watch_test.cpp` stands in for a host: it loads the driver, starts
it, writes the registry from outside the driver and checks both that the
notification arrives and that `ASIOGetLatencies()` reports the new value without
a stop/start cycle. `check.ps1` runs it when the binary is present.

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

### Development loop (rebuild on save)

Installing into `C:\Program Files` needs admin, so a rebuild-on-change loop that
copied the DLL there would raise a UAC prompt on every save. It does not have to:
Windows resolves a COM class in `HKCU\Software\Classes\CLSID` before
`HKLM\Software\Classes\CLSID`, so a per-user key overrides the machine-wide one
without any privileges. The driver's ASIO registration in
`HKLM\SOFTWARE\ASIO\new_ASIO` only stores the CLSID, not a path, so it keeps
working unchanged and a host loads whatever DLL the per-user key names.

- `dev-link.ps1` writes that per-user override and points it at the DLL built in
  this repo. `-Status` prints which DLL a host would load, `-Unlink` removes the
  override so the machine-wide `Program Files` copy is used again. HKLM is never
  touched.
- `dev-watch.ps1` polls `src\` and rebuilds with `-NoInstall` when a `.cpp`,
  `.h`, `.rc`, `.manifest` or `.def` file changes. A burst of saves collapses
  into one rebuild. `-Run` also restarts the tray app after each build, which is
  what makes a control-panel change visible. `-Once` builds and exits.
- `Dev.cmd` is the whole loop in one step: it links the repo DLL and starts the
  watcher. `Dev.cmd -Run` adds the tray restart, `Dev.cmd -Status` and
  `Dev.cmd -Unlink` map to the link script.

A running ASIO host keeps the DLL mapped, and Windows refuses to delete a mapped
file. `build.ps1` removes the old DLL before linking, so a host holding it fails
the build; `dev-watch.ps1` detects that case, names the process holding the file
and keeps watching instead of reporting a false success. Close the host, or point
it at another ASIO driver, and the next save rebuilds.

### Live reload (`dev-reload.ps1`)

The watcher above stops at "the file on disk is new". Getting the *running*
host onto that file is a separate problem, because a DLL is not a process: the
driver has no process of its own, it is an image mapped into whatever host
loaded it. `dev-reload.ps1` is the live-server equivalent and it handles the
three cases that actually occur:

| Situation | What it does |
| --- | --- |
| Nothing has the DLL mapped | Rebuild. The next host start picks it up. |
| A host has it mapped | Rename the old image aside, write the new one in its place, then ask the driver to reload. |
| `-RestartHost` | Stop the host, rebuild into the freed name, start the host again. |

Two Windows facts drive that design, both verified on a live process:

- A mapped image **cannot be deleted or overwritten**, but it **can be renamed**.
  So the swap is rename-then-write, never delete-then-write. A host that is
  still running keeps the old image in memory; that is unavoidable and the
  script says so rather than pretending the reload happened.
- The driver's settings watcher is the only channel to a host in another
  process. Nudging `BufferFrames` in `HKCU\SOFTWARE\new_ASIO` makes the driver
  answer with `kAsioResetRequest`, which is the documented way to make a host
  re-create its buffers. That is the closest thing to a live reload an ASIO
  driver has.

Reloads are serialised with the named mutex `Global\new_ASIO_dev_reload`: two
hooks can fire in quick succession, and two reloads racing each other fight over
the same files (one kills the tray while the other rebuilds it, and the build
then fails on "Access to the path ... is denied").

- `dev-reload.ps1` reloads once; `-Watch` keeps polling `src\` like
  `dev-watch.ps1` but with the swap logic; `-NoBuild` swaps the published copy
  from `dist\` without compiling; `-Process <name>` limits a restart to named
  hosts.
- `tools\hooks\post-commit` and `tools\hooks\post-merge` run it detached, but
  only when the commit or merge actually touched `src/*.cpp|h|rc|manifest|def`.
  A docs-only commit must not trigger a rebuild. The shared body is
  `tools\hooks\reload.sh`; results land in `dev-reload.log`.
- `tools\dll_holder.ps1` maps the DLL and holds it, so the swap path can be
  exercised without a DAW. `tools\lock_test.ps1` demonstrates the three Windows
  file operations above.

### Cleaning the working tree (`clean.ps1`)

Build output, logs and scratch files pile up in the repo root and make the folder
look like it is not a repository. `clean.ps1` removes them.

The rule that makes it safe: **it only ever touches files git does not track.**
Every candidate is checked against `git ls-files` before it is touched, so a
tracked source file, doc, or the tracked release binaries in `dist\` cannot be
deleted even if a pattern matches them. `.git`, `.perch` and `dist` are skipped
outright.

- `clean.ps1` is a dry run: it lists what would go and deletes nothing.
- `-Apply` deletes. `-Logs` limits it to `*.log` (the safest subset).
- `-All` also removes the root `new_ASIO64.dll` and `new_ASIO_tray.exe`. They are
  kept by default because the per-user override points hosts at the root DLL and
  the tray runs from the root exe; deleting them breaks the dev loop until the
  next build.
- A file that is in use is skipped with a reason, never forced. A mapped DLL (the
  driver inside a host) and a running exe (the tray) both count.

Categories: `scratch` (`det_*.dll`, `probe*`, `*.inuse`, `*.old_*`, `rsrc*.bin`),
`intermediates` (`*.o`, `*.obj`, `*.pdb`, `*.ilk`, `*.exp`, `*.lib`, `obj/`),
`logs` (`*.log`, including `combo_debug.log`, which the control panel writes into
whatever directory it is started from), and `built-tools` (the hand-built
`list_sessions.exe` / `list_endpoints.exe` diagnostics).

- Source: `clean.ps1`, `.gitignore`.

### Published binaries (`dist\`)

The root `new_ASIO64.dll` and `new_ASIO_tray.exe` are build output and stay in
`.gitignore`: a tracked binary in the root turns every rebuild into a dirty
tree, which is why `e7baf67` stopped tracking them. The tracked release copies
live in `dist\` instead, and `install.ps1` prefers the root build and falls back
to `dist\`.

That split is not cosmetic. The root DLL is exactly the file the per-user
override points at, and Windows will not let a checkout overwrite a mapped
image, so a tracked copy in the root would make `git checkout` fail whenever a
host was running. Keeping the tracked copy in `dist\` means a branch switch
never has to replace a file a running host holds.

`publish.ps1` copies the current build into `dist\` (`-Build` rebuilds first,
`-Check` reports whether `dist\` matches). Publishing is an explicit act because
the build is **not** byte-for-byte reproducible: `.text` is identical between two
builds, but `.rdata` and the debug sections differ (linker-generated values), so
a rebuild always produces a different SHA-256. `-frandom-seed` and
`--no-insert-timestamp` do not close that gap; `-s` (strip) does not either.

- Source: `publish.ps1`, `dev-reload.ps1`, `tools\hooks\`, `tools\dll_holder.ps1`,
  `tools\lock_test.ps1`, `.gitignore`, `install.ps1`.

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
| 2026-12-13 | `clean.ps1` added: removes untracked build output, logs and scratch, never touching tracked files or `dist\`; skips files that are in use. |
| 2026-12-13 | Published binaries tracked in `dist\`; root binaries stay ignored. `publish.ps1` publishes explicitly because the build is not byte-for-byte reproducible. |
| 2026-12-13 | `dev-reload.ps1` added: swaps a mapped DLL by rename, asks the host to reload through the settings watcher, and serialises concurrent reloads with a named mutex. `post-commit` and `post-merge` hooks run it when `src\` changed. |
| 2026-12-13 | `verify.ps1` runs on Windows PowerShell 5.1: it uses the running shell instead of `pwsh`, and probes exports with `LoadLibraryExW`/`GetProcAddress` because `NativeLibrary` is .NET Core only. |
| 2026-12-11 | Recording offset reworked to a signed −100 … +100 ms range in 5 ms steps, slider centred on zero; driver clamps reported latency at zero; negative values now survive the registry round trip. |
| 2026-12-11 | Panel vertical rhythm fixed: tighter headers, looser rows, hairline no longer cuts through the Input info line. |
| 2026-12-11 | `post-checkout` hook added so switching branches always rebuilds. |
| 2026-12-11 | DWM corner/border attributes actually applied (`LoadLibraryW` instead of `GetModuleHandleW`). |
| 2026-12-11 | Recording offset applied after the latency assignment instead of being overwritten by it. |
