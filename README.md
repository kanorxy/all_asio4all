# new_ASIO

[![☕ Buy Me a Coffee](https://img.shields.io/badge/☕_Buy_Me_a_Coffee-Boosty-FFDD00?style=for-the-badge&logo=buymeacoffee&logoColor=black)](https://boosty.to/nossares)
[![Boosty](https://img.shields.io/badge/Boosty-nossares-F15C2C?style=for-the-badge)](https://boosty.to/nossares)

[GitHub repo](https://github.com/kanorxy/all_asio4all) · [Русский](README.ru.md)

## What it is

An ASIO driver for the built-in Windows sound card that **does not take exclusive
control of the device**. While your guitar processor runs through ASIO, the
browser, Discord and media players keep playing.

- Runs on WASAPI in shared mode - low ASIO latency for your DAW, everything else
  keeps playing on the same device.
- Self-contained: ready-built DLL, installer and sources in one package. Copy the
  folder to another machine, no compiler or SDK needed.
- Tray control panel, optional browser audio recording (loopback), autostart.

## Install

1. Unzip the archive to any folder (USB stick, network share, cloud - whatever suits).
2. Double-click **`Install.cmd`**.
3. Windows will ask for administrator permission - approve it.
4. Open the audio settings in your program and select the **`new_ASIO`** device.
5. If the program was already running - restart it.

Check the install with **`Check.cmd`**, remove it with **`Uninstall.cmd`**.
No other setup is needed: the DLL is built statically and depends only on system
libraries.

## Requirements

- 64-bit Windows 10 or 11 (x64 only).
- Administrator rights during install.