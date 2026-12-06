# new_ASIO

[![☕ Buy Me a Coffee](https://img.shields.io/badge/☕_Buy_Me_a_Coffee-Boosty-FFDD00?style=for-the-badge&logo=buymeacoffee&logoColor=black)](https://boosty.to/nossares)
[![Boosty](https://img.shields.io/badge/Boosty-nossares-F15C2C?style=for-the-badge)](https://boosty.to/nossares)

[GitHub repo](https://github.com/kanorxy/all_asio4all)

An ASIO driver for the built-in Windows sound card that **does not take exclusive
control of the device**. While your guitar processor runs through ASIO, the
browser, Discord and media players keep playing.

It is a self-contained package: ready-built DLL, installer and sources. Move it to
another machine by copying the folder; nothing else needs to be installed.

---

## Install on a new system

1. Unzip the archive to any folder (USB stick, network share, cloud - whatever suits).
2. Double-click **`Install.cmd`**.
3. Windows will ask for administrator permission - approve it.
4. Open the audio settings in your program and select the **`new_ASIO`** device.
5. If the program was already running - restart it.

That's it. No compiler, SDK or anything else to install: the DLL is built
statically and depends only on system libraries.

### Tray control panel

After installation, a **new_ASIO** icon (blue circle with a wave) appears in the
notification area. It works **always**, whether the program is running or not:
you don't need to open the DAW.

- **Left click** or double-click - open the driver settings.
- **Right click** - menu:
  - `Settings...` - the settings panel;
  - `Record what is playing (loopback)` - quick input toggle;
  - `Windows sound settings...` - system sound settings;
  - `Start with Windows` - start the tray at login;
  - `About`, `Exit`.

The icon is installed to `%LOCALAPPDATA%\new_ASIO\new_ASIO_tray.exe` and started
by the installer. A second instance never starts: running it again just opens the
panel of the already-running tray.

**Windows 11 hides new icons.** Right after install, the icon may end up in the
hidden area - click `^` next to the clock and drag it onto the taskbar to keep it
visible. That is Windows behaviour, not the program's.

If you don't want the tray, close it via `Exit` in the menu; autostart is turned
off in the same place. It is removed together with the driver by `Uninstall.cmd`.

### Record audio from the browser

Open the settings from the tray (left-click the icon) and tick
**`Record what is playing (loopback) instead of a microphone`**. Details in the
"Recording what is playing: loopback" section.

The same checkbox can be toggled from the tray menu without opening the panel.

### Verify the install

Run **`Check.cmd`**. It shows whether the DLL is in place, whether it is
registered, what the settings are, and which ASIO drivers the system sees.

### Uninstall

Run **`Uninstall.cmd`**.

---

## What's inside

```
Install.cmd        double-click install (asks for admin rights)
Uninstall.cmd      uninstall
Check.cmd          status check, no admin rights needed
install.ps1        install logic, called by Install.cmd
uninstall.ps1      uninstall logic
check.ps1          check logic
build.ps1          rebuild from sources and install (optional)
new_ASIO64.dll     ready-built 64-bit DLL
new_ASIO_tray.exe  notification-area control panel
README.md          this file
tone_test.html     page with a 1 kHz test tone for checking loopback
src\               sources
  AsioInterface.h    ASIO 2.3 ABI, checked against SDK asio.h
  AsioDriver.h/.cpp  IASIO implementation, buffers, callback thread
  WasapiEngine.h/.cpp shared-mode engine, IAudioClient3, MMCSS, loopback capture
  ControlPanel.h/.cpp panel: devices, loopback, buffer, sample rate
  TrayApp.cpp        tray icon, menu, autostart
  Settings.h/.cpp    settings in HKCU\SOFTWARE\new_ASIO
  RingBuffer.h       lock-free SPSC ring
  Resampler.h        polyphase resampler with a Kaiser window
  AsioDebug.h        optional tracing (only with -DASIO_DEBUG_LOG)
  Exports.cpp        ASIOInit and COM registration
  new_ASIO.def       export list
  asio_capture_only_test.cpp     test: listens to the input, plays nothing
  asio_loopback_capture_test.cpp test: plays a tone and reads it back from the input
  asio_echo_test.cpp             test: input-to-output latency through the driver
  endpoint_echo_test.cpp         test: the device's own echo, without ASIO
  loopback_gain_test.cpp         test: loopback level, without ASIO
  list_endpoints.cpp             list devices with ids and state
```

SHA256 of the DLL in this package: `B61EF24284E7C941DCD343AD7CBDBA1E8B1C263F10F8F5FF1226D7A0C93C2166`
SHA256 of the tray:                `60CA65F6BE283C56DB9422EAD1F67B431315C5AF24E35366D034268895EC5888`

---

## Requirements

- **64-bit Windows** (10 or 11). 32-bit is not supported: x64 builds only.
- Administrator rights during install.
- Nothing else.

The driver installs to `C:\Program Files\Common Files\ASIO\new_ASIO64.dll` and
registers under `HKLM\SOFTWARE\ASIO\new_ASIO`. These are the standard places every
ASIO host scans.

---

## How devices are chosen

The driver takes the **default render and default capture devices** from Windows
settings (`GetDefaultAudioEndpoint`). Input and output are independent: you can
capture from a Realtek line-in and render to a USB interface at the same time.

If you need a different input or output - change the default device in
`Control Panel -> Sound`, then restart the program. Or open the driver panel
(`Configure` in the host) and pick a device from the list.

---

## Recording what is playing: loopback

This is the main scenario the whole thing was built for. The driver panel has a
checkbox **`Record what is playing (loopback) instead of a microphone`**.

When it is on, the ASIO input carries **whatever is playing on the selected
render device**: a browser tab, a player, YouTube, Discord, another program. No
microphone needed, no cable needed, no "Stereo Mix" to enable.

When it is off, the input works like a normal microphone, as before.

```
Input
  [x] Record what is playing (loopback) instead of a microphone
      Microphone        [ Stereo Mix (Realtek(R) Audio)  v ]   <- inactive
      Loopback source   [ Default (follow Windows)           v ]
      Speakers (USB Audio Device) - 2 ch, 48000 Hz  [loopback: records what is playing]
```

`Loopback source` is a **render device**, not a capture one. You must capture from
the output where the browser actually plays. If the browser plays through
headphones while the driver captures from `Default` and the default is speakers -
you will record silence. Pick the same headphones in the list.

What matters:

- **Only sound going to this device is recorded.** If the browser outputs to
  another device, loopback will not see it.
- **Silence is recorded as silence.** When nothing plays, the input returns zeros
  rather than stalling. The track will be empty, but the recording won't break.
- **Input latency is about 14 ms** at buffer 128 and a 44100 project. That is the
  buffer plus one engine period of Windows. The host sees it via `getLatencies()`
  and aligns the track accordingly.
- **Do not enable monitoring on a track recording loopback.** This is the main
  trap. The browser plays by itself, and if the track also listens to its input,
  you hear the original plus a delayed copy - that is echo. Monitoring is for
  live microphone input; when capturing from an output, turn it off
  (`Monitor Off`).
- **Loopback level can be higher than the source.** On Realtek, loopback returns
  about 1.94x (roughly +5.8 dB) of what is fed to the device. That is Windows/
  Realtek behaviour, not the driver's: measured with an ordinary WASAPI client
  without ASIO (`src\loopback_gain_test.cpp`). The driver neither adds nor removes
  anything. If the recording clips, lower the device volume or the track's input
  gain.
- **The project rate does not have to match** the device rate. A 44100 project
  with a 48000 device works: the input is resampled by the same polyphase filter
  as the output.

### Verify loopback works

The package has ready-made tests; they need to be built (the compiler is only
needed for them, not for the driver):

```powershell
g++ -std=c++17 -O2 -o asio_capture_only_test.exe src\asio_capture_only_test.cpp -lole32 -luuid -lksuser -static
g++ -std=c++17 -O2 -o asio_loopback_capture_test.exe src\asio_loopback_capture_test.cpp -lole32 -luuid -lksuser -static
g++ -std=c++17 -O2 -o asio_echo_test.exe src\asio_echo_test.cpp -lole32 -luuid -lksuser -static
g++ -std=c++17 -O2 -o endpoint_echo_test.exe src\endpoint_echo_test.cpp -lole32 -luuid -static
g++ -std=c++17 -O2 -o loopback_gain_test.exe src\loopback_gain_test.cpp -lole32 -luuid -static
g++ -std=c++17 -O2 -o list_endpoints.exe src\list_endpoints.cpp -lole32 -luuid -static
```

Then: open `tone_test.html` in a browser, press `Play 1 kHz`, and run

```
asio_capture_only_test.exe "C:\Program Files\Common Files\ASIO\new_ASIO64.dll" 4 44100 1000
```

Expected result - `VERDICT: PASS` and a level around `-9.1 dBFS` at 1000 Hz.
This test plays nothing itself: it only listens to the input, so it proves exactly
the browser path.

The full test that plays the tone and reads it back from the input:

```
asio_loopback_capture_test.exe "C:\Program Files\Common Files\ASIO\new_ASIO64.dll" 3 44100
```

---

## Latency

**~21 ms** round trip. That is a Windows limitation, not the driver's.

On the test machine `IAudioClient3::GetSharedModeEnginePeriod` returns
`min = fundamental = max = 480` frames (10 ms) on both Realtek and USB Audio
Device. The hardware can do 3 ms, but Windows does not allow a shared client to
ask for shorter. `AUDCLNT_STREAMOPTIONS_RAW`, `MATCH_FORMAT` and
`SetClientProperties` were checked - the period does not move.

| Mode | Latency | Sound everywhere |
|---|---|---|
| new_ASIO (shared) | ~21 ms | yes |
| ASIO4ALL (exclusive) | ~6 ms | no |

The choice is: either sound everywhere, or 6 ms. Both at once only through a
kernel-mode miniport signed by Microsoft, which is a separate project.

---

## Troubleshooting

**The driver does not appear in the program's list.**
Run `Check.cmd`. If it says `Registered: no`, the install did not complete, most
likely admin rights were not granted. Run `Install.cmd` again.

**The driver is in the list, but the program says "No device" or resets the choice.**
Restart the program. The ASIO device list is read once at startup.

**It does not start, no sound.**
Check whether ASIO4ALL is holding the device. While a host is attached to
`asio4all64.dll`, even a plain `IAudioClient::Initialize` returns `0x8889000A`
(`AUDCLNT_E_ENGINE_PERIODICITY_LOCKED`). Close such a process and try again.

**No input, although a microphone is plugged in.**
The driver works without a microphone: if there are no capture devices or they
are disabled in Windows, it comes up as a render-only device and the input
buffers are filled with silence. Enable the capture device in Windows sound
settings.

**Loopback is on, but silence is recorded.**
Only what plays to the **selected** render device is recorded. Check two things:
that `Loopback source` in the panel points at the device where the browser
actually plays, and that the browser has not switched to another device (this
happens when headphones are plugged in). If unsure - set `Default (follow Windows)`
and make sure the right output is the Windows default.

**Browser sound doubles, echo is audible.**
First check whether the driver is to blame. The test talks to WASAPI directly,
without ASIO, without a DAW and without a browser: it plays one 2 ms click and
counts how many copies come back.

```
endpoint_echo_test.exe 1.2
```

- `ONE copy` - the device is clean, it is not the cause.
- `N COPIES` - **the device itself makes the echo**; the driver is not involved.

Checked on this machine: `Speakers (Realtek)` returned 16 copies, while
`Speakers (USB Audio Device)` returned exactly one with correlation 1.000. The
cause is Realtek's enabled "sound enhancements" (APO: `RltkAPOU64.dll`,
`RltkAPOU642.dll`, Realtek Audio Console app).

Fixes, in order:

1. Switch output to another device (in the test - USB). The echo disappears at once.
2. Or turn off the enhancements: `Settings -> Sound -> device -> Advanced ->
   Sound enhancements -> Off`, or disable the effects in Realtek Audio Console.
3. Check that "Listen to this device" is not enabled in the capture device
   properties, and that "Stereo Mix" is not needed.

If the echo only happens when recording into a DAW, but `endpoint_echo_test`
shows `ONE copy`, then the track's monitoring is to blame:

- right-click the monitor button on the track -> `Monitor Off`, or
- select the track and set monitoring to `Off` (the shortcut cycles
  `Auto / On / Off`).

Note: `Monitor Auto` does NOT help. Auto means "an armed track plays its input",
and the track is exactly armed - so the echo stays. You need `Off`.

To check that the driver adds no extra copy and reports reasonable latency:

```
asio_echo_test.exe "C:\Program Files\Common Files\ASIO\new_ASIO64.dll" 4 44100
```

Expected result - `exactly ONE copy` and `host-reported latency` around 14 ms.
If it says `MULTIPLE COPIES`, that is a driver bug - send the output.

**Loopback records, but lags behind the transport.**
This is expected: loopback delivers data in Windows engine periods, so the input
lags by about 14 ms. The host aligns the track to the transport when recording;
if you need it manually - shift the clip by that amount.

**Crackles or clicks.**
Increase the buffer size in the program's settings (e.g. from 128 to 256 or 512).
A smaller buffer demands a more stable scheduler.

---

## What was fixed

The first version stuttered. There turned out to be five causes, all in the
driver code, each found by measurement:

| # | Bug | What you hear |
|---|---|---|
| 1 | Ring smaller than what `GetBuffer` asks for at once | dropouts |
| 2 | `sleep_until` with 15.6 ms granularity | ragged audio |
| 3 | `serviceRender` consumed the whole buffer at once | clicks |
| 4 | Callback thread without MMCSS | dropouts under load |
| 5 | `-static_cast<LONGLONG>(ns/100)` produced `-1` | callbacks 19x more often than normal |

The fifth was the nastiest: the timer got `due = -1` (fire immediately) instead of
`-26632`, and the driver ran callbacks at 230,000 Hz instead of 48,000.

### Second wave: the transport did not move

Symptom: real-time audio works, but MIDI does not play and recording creates an
empty file.

| # | Bug | Why |
|---|---|---|
| 6 | `ASIOTime` not declared per SDK | `samplePosition` was `long long` instead of `ASIOSamples {hi, lo}`. The host read the halves in the wrong order and got garbage instead of the transport position |
| 7 | `bufferSwitchTimeInfo` was never called | Cubase takes the transport only from there. Only direct monitoring via `bufferSwitch` worked |
| 8 | `setSampleRate` returned `ASE_InvalidMode` while the driver was running | A 44100 project rate was not applied; the engine stayed at 48000 |
| 9 | The input ring was too small for recording | The endpoint delivers in packets of 480 frames; ASIO drains 128. The ring overflowed on every packet |
| 10 | The output resampler was written but never called | 44100 frames/s went into the ring; the endpoint ate 48000. The ring drained in ~0.7 s |

### Third wave: noise

| # | Bug | Why |
|---|---|---|
| 11 | The resampler was cubic Hermite with a one-sample window | THD+N −55 dB: aliasing on every sample. Replaced with a polyphase filter with a Kaiser window (32 taps); now −123 dB |
| 12 | Allocation in the real-time path | `clear()`/`push_back()` inside the audio callback. Vectors are now allocated once in `createBuffers()` |

### Measurements after the fixes

Callback rate (must be exactly 48,000 Hz):

| Buffer | Callbacks per 5 s | Rate |
|---|---|---|
| 32 | 7502 | 48000 Hz |
| 64 | 3752 | 48011 Hz |
| 128 | 1879 | 48013 Hz |
| 256 | 939 | 48046 Hz |
| 512 | 470 | 48051 Hz |

Gaps (a pause longer than two periods): 0% at buffers 64, 128, 256, 512;
0.05% at 32.

ABI and timing check (`asio_probe`): `timeInfo` is called, the fields are correct,
`badSpeed=0 badFlags=0 nonMonotonic=0 badStep=0`, the position is accurate within 0.7%.

Output check (1 kHz tone through WASAPI loopback): harmonics −107 dBFS,
residual after subtracting the tone −62 dBFS, which matches the endpoint's own
noise floor (−62.7 dBFS without the driver). The driver adds no noise.

Input check (raw capture vs ASIO buffers at 44100): level difference −0.1 dB,
HF/total 0.11 in both cases. The capture path matches the source.

---

## Rebuilding from sources

Only needed if you edit the code. The ready-built DLL is already in the package.

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

The script looks for a compiler in this order: `cl.exe` (MSVC), `g++.exe` (MinGW),
`clang++.exe`, portable MinGW in `tools\`, standard MinGW install paths.

If no compiler is found, it tells you where to get one and does not break anything.

### Debug build

Compile with `-DASIO_DEBUG_LOG` and the driver starts writing a trace to
`%TEMP%\new_asio_debug.log`: every entry into ASIO methods, the host's answer
about time info, underrun/overrun counters. In a normal build all this code
compiles into empty macros and does no file I/O.

---

## Architecture

```
ASIO host (Cubase, TONE3000, guitar processor)
        │  bufferSwitchTimeInfo, float32, 2 channels
        ▼
   AsioDriver          high-res waitable timer + MMCSS "Pro Audio"
        │
   RingBuffer ×2       lock-free SPSC, separate sizes for input and output
        │
   Resampler           polyphase, Kaiser window, skipped if rates match
        │
   WasapiEngine        SHARED mode, IAudioClient3, MMCSS
        │
   render endpoint (required) + capture endpoint (optional)
```

Key decisions:

- `AUDCLNT_SHAREMODE_SHARED` - this is precisely what prevents taking the device
  exclusively, and therefore why the browser keeps playing.
- `IAudioClient3::InitializeSharedAudioStream` with a fundamental period -
  the only way to get a short period while staying in shared mode.
- MMCSS `Pro Audio` + `AVRT_PRIORITY_CRITICAL` on both threads.
- `CreateWaitableTimerExW` with `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` - to wake
  up without rounding to the system tick.
- No real-time path allocates memory or takes a mutex.

---

## Limitations

- 64-bit builds only.
- Devices are taken from Windows defaults unless picked in the panel.
- Two channels in, two channels out.
- Loopback records only what plays to the selected render device. Sound going to
  another device is not captured.
- Loopback does not use the `IAudioClient3` short period: that path is only
  available to ordinary capture. The input lags by about one Windows engine period.
- Loopback does not compensate device volume: the recorded level depends on what
  the endpoint returns (about 1.94x on Realtek).

---

## Русский

Краткая версия на русском: [README.ru.md](README.ru.md)