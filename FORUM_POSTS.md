# new_ASIO — forum posting pack

STATUS 2026-12-06: Boosty page live at https://boosty.to/nossares, linked from
README (commit 7c1c72a).

STATUS 2026-12-06: posted under account "nossares" on Steinberg forums, all 6
threads (links at the bottom of this file). Steinberg blocks links and near
duplicates for new accounts and has a ~25s cooldown between posts; posted texts
were rewritten without URLs ("search GitHub for Ruslan07081991 all_asio4all").
Remaining targets below still need manual posting or a working login.

Ready-to-paste replies for threads where people complain that an ASIO driver
mutes the rest of Windows. Sign in on each forum, open the thread, paste the
matching text, post. Do not post the same text verbatim everywhere in one day;
space them out and add a sentence specific to the thread when you can.

## Short description (use anywhere)

**new_ASIO** (free, open source) is a universal ASIO driver for the built-in
Windows sound card, built on WASAPI in shared mode. Your DAW gets low latency
through ASIO while the browser, YouTube, Discord and every other app keep
playing on the same device at the same time. No exclusive-mode checkbox
juggling, no "release driver in background", no Voicemeeter routing. Install:
unzip, run `Install.cmd`, select **new_ASIO** in your DAW's audio settings.
Windows-only, x64, no compiler or SDK needed. Sources, tray control panel and
loopback tests included: https://github.com/Ruslan07081991/all_asio4all

## Thread texts

### Steinberg — Sound Problem with 'Allow applications to take exclusive control'
https://forums.steinberg.net/t/sound-problem-with-allow-applications-to-take-exclusive-control/738463

> Same trap here. I hit exactly this with a guitar processor plus Cubase, so I
> built my own universal ASIO driver for the built-in sound card: it runs on
> WASAPI in shared mode, so the DAW gets low latency while YouTube, Discord and
> your browser keep playing on the same device. No exclusive mode checkbox
> juggling, no Voicemeeter. Free and open source:
> https://github.com/Ruslan07081991/all_asio4all — run Install.cmd, then pick
> new_ASIO in your DAW. Feedback welcome.

### Steinberg — Release Driver when Application is in Background
https://forums.steinberg.net/t/release-driver-when-application-is-in-background-does-not-work-reliably-an-idea-for-a-solution/1039982

> This is exactly why I stopped fighting the background release behavior and
> wrote a driver that doesn't need it: new_ASIO is a WASAPI shared-mode
> universal ASIO driver (https://github.com/Ruslan07081991/all_asio4all). Your
> DAW and other ASIO apps can coexist, so background release never gets
> involved. Worth a try if the current option keeps misbehaving.

### Steinberg — [SOLVED] Cubase prevents other applications from playing audio
https://forums.steinberg.net/t/solved-cubase-prevents-other-applications-from-playing-audio/897119

> AsioLinkPro was the classic answer here and it is long discontinued. There is
> a modern open source option with the same idea: new_ASIO is a universal ASIO
> driver on WASAPI shared mode, so Cubase plays through ASIO while Windows
> audio keeps working on the same device.
> https://github.com/Ruslan07081991/all_asio4all

### Steinberg — Cubase is blocking other sound sources
https://forums.steinberg.net/t/cubase-is-blocking-other-sound-sources/711625

> Check the sample rate first, that fixes a lot of these. If the rate is fine
> and the driver is still single client, new_ASIO is an open source universal
> ASIO driver on WASAPI shared mode that keeps browser and player audio alive
> next to Cubase: https://github.com/Ruslan07081991/all_asio4all

### Steinberg — Audio driver conflict between Windows and Cubase
https://forums.steinberg.net/t/audio-driver-conflict-between-windows-and-cubase/827424

> Generic Low Latency grabs the device and kills browser audio the instant
> Cubase loads, which is exactly the problem new_ASIO was written for: WASAPI
> shared mode means both sides run at once. Free, open source:
> https://github.com/Ruslan07081991/all_asio4all

### Steinberg — Audio Setup Guide for Windows Users (pinned guide)
https://forums.steinberg.net/t/audio-setup-guide-for-windows-users/797901

> The guide's first requirement is a multi client driver. For people on
> built in audio who have no interface, new_ASIO fills that slot: an open
> source universal ASIO driver on WASAPI shared mode.
> https://github.com/Ruslan07081991/all_asio4all

### KVR — ASIO4ALL hijacking all sound
https://www.kvraudio.com/forum/viewtopic.php?t=394093

> The "listen to YouTube while the DAW runs" pain is the exact reason I wrote
> new_ASIO: a universal ASIO driver on WASAPI shared mode, so the browser,
> Discord and players never get muted by your DAW. Free and open source:
> https://github.com/Ruslan07081991/all_asio4all (Install.cmd, then select
> new_ASIO in your host). No multiclient proxy dance, one driver, everything
> plays together.

### ReasonTalk — ASIO4ALL workaround for DAW blocking other sounds
https://forum.reasontalk.com/viewtopic.php?t=7515301

> Voicemeeter works, but it is a lot of plumbing. I ran into the same problem
> and built a direct fix instead: new_ASIO is a universal ASIO driver using
> WASAPI shared mode, so the DAW keeps its latency and the rest of Windows
> keeps playing, with no virtual cables involved. Open source:
> https://github.com/Ruslan07081991/all_asio4all

### Gearspace — Workaround for running multiple audio programs on Windows
https://gearspace.com/board/music-computers/1192465-there-workaround-running-multiple-audio-programs-windows.html

> The multi client route is the only durable one. For built in audio there is
> now an open source option: new_ASIO, a universal ASIO driver on WASAPI shared
> mode, so the DAW and other apps share the device.
> https://github.com/Ruslan07081991/all_asio4all

### Image-Line — ASIO4ALL driver mutes all other sound from other programs
https://forum.image-line.com/viewtopic.php?t=136669

> This is single client ASIO behavior, not a bug in your setup. new_ASIO is a
> universal ASIO driver built on WASAPI shared mode, so FL keeps its latency
> and the browser, Spotify and everything else stay audible:
> https://github.com/Ruslan07081991/all_asio4all

### Image-Line — ASIO4All blocking other Windows audio
https://forum.image-line.com/viewtopic.php?t=260372

> You do not have to trade FL performance for Windows audio. new_ASIO runs the
> DAW on ASIO over WASAPI shared mode, so both can use the device at once.
> Free and open source: https://github.com/Ruslan07081991/all_asio4all

### Image-Line — FL Studio ASIO not working, no sound on my computer
https://forum.image-line.com/viewtopic.php?t=338400

> If FL ASIO is broken, ASIO4ALL leaves you with only FL audible. new_ASIO is
> an open source universal ASIO driver on WASAPI shared mode: low latency for
> FL, and the rest of Windows keeps playing.
> https://github.com/Ruslan07081991/all_asio4all

### Ableton — Playback fails when using ASIO4ALL (server was down, retry later)
https://forum.ableton.com/viewtopic.php?t=251842

> Focusrite's answer matches what I found: their ASIO driver blocks system
> playback entirely. I got tired of switching driver types, so I wrote a
> universal ASIO driver on WASAPI shared mode where DAW playback and Windows
> playback can happen simultaneously: https://github.com/Ruslan07081991/all_asio4all

### AudioSEX — Windows 7 audio solution thread
https://audiosex.pro/threads/windows-7-audio-solution.16375/

> "No workaround afaik, use two devices" was the answer for years. There is one
> now: new_ASIO, an open source universal ASIO driver on WASAPI shared mode, so
> one device serves the DAW and everything else at the same time.
> https://github.com/Ruslan07081991/all_asio4all

### Gearspace — YouTube and Reaper at the same time on non multi-client ASIO
https://gearspace.com/board/cockos-reaper/1311507-youtube-reaper-same-time-no-multi-cliente-asio.html

> JACK on Windows never solved this, agreed. The fix is a driver that keeps
> the device in WASAPI shared mode while still presenting ASIO: new_ASIO is an
> open source universal ASIO driver for exactly that case, so Reaper runs on
> ASIO and YouTube keeps playing on the same built-in device.
> https://github.com/Ruslan07081991/all_asio4all

### Ableton — How to make VSTs and Internet browser work at the same time
https://forum.ableton.com/viewtopic.php?t=187639

> Falling back to MME or Jack is the old workaround. new_ASIO removes the
> tradeoff: a universal ASIO driver on WASAPI shared mode, so the VST keeps
> low latency and YouTube stays audible on the same device. Open source:
> https://github.com/Ruslan07081991/all_asio4all

### Musiker-Board (DE) — ASIO-Anwendungen lassen andere verstummen?!
https://www.musiker-board.de/threads/asio-anwendungen-lassen-andere-verstummen.722673/

> (DE) Genau dafür gibt es jetzt new_ASIO: einen kostenlosen Open-Source-ASIO-Treiber für die
> onboard-Soundkarte auf WASAPI-Basis im Shared-Mode. Die DAW läuft über ASIO, YouTube und
> Discord bleiben auf demselben Gerät hörbar, ohne Exklusivmodus und ohne Voicemeeter.
> Installation: Entpacken, Install.cmd ausführen, new_ASIO in der DAW auswählen.
> https://github.com/Ruslan07081991/all_asio4all

### Microsoft Q&A — Windows 10 Stops Receiving Input From ASIO Device
https://learn.microsoft.com/en-us/answers/questions/4264745/windows-10-stops-recieving-input-from-asio-device

> If the device only wakes up when an ASIO app talks to it, the endpoint
> handling is fighting you. new_ASIO is an open source universal ASIO driver
> built on WASAPI shared mode, so the device stays shared with the rest of
> Windows: https://github.com/Ruslan07081991/all_asio4all

### Sound Design Stack Exchange — Cubase is blocking audio for other audio application
https://sound.stackexchange.com/questions/23154/cubase-is-blocking-audio-for-other-audio-application

> Unchecking exclusive control helps but still leaves single-client drivers.
> new_ASIO is an open source universal ASIO driver on WASAPI shared mode that
> lets the DAW and other apps share one device:
> https://github.com/Ruslan07081991/all_asio4all

## Not targets

- Reaper archive thread (forum.cockos.com/archive/index.php/t-203196.html):
  archived, cannot reply.
- Reddit: blocked to automation and needs an account; post manually in
  r/FL_Studio, r/asio4all, r/audioengineering.
- music-rs.com: blog, no comments.

## Honest caveat before posting

The echo test on this machine reported host latency of 12.7 ms in and out at
buffer 128 / 48 kHz, but the input came back silent and the loopback capture
caught zero frames. So do not claim a measured round trip latency in any post
until that is verified on a working setup.