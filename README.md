<p align="center">
  <img src="docs/images/cover.png" width="100%" alt="Devasa: your PC, at your fingertips. See the screen live and control it from a phone or tablet, written in plain C">
</p>

<p align="center">
  Control your Windows PC from a phone or tablet. Scan a QR code, and the PC's screen and sound play live in the browser; touch, a trackpad mode and the keyboard drive the PC. Nothing is installed on the phone or tablet.
</p>

<p align="center">
  <a href="LICENSE"><img alt="License: GPL-3.0" src="https://img.shields.io/badge/license-GPL--3.0-blue.svg"></a>
  <a href="https://github.com/dogukansahil/Devasa/actions/workflows/build.yml"><img alt="Build status" src="https://github.com/dogukansahil/Devasa/actions/workflows/build.yml/badge.svg?branch=main"></a>
  <img alt="Platform: Windows 10 and 11" src="https://img.shields.io/badge/Windows-10%20%7C%2011-0a7bbb">
  <img alt="Language: C" src="https://img.shields.io/badge/language-C11-555555">
  <img alt="Dependencies: none" src="https://img.shields.io/badge/dependencies-none-brightgreen">
</p>

> **Read this first.** Devasa has no password or access code. Anyone on the same network who opens the address can see the screen and use the mouse and keyboard of the PC. Use it only on a network you trust, such as your home network, and read [DISCLAIMER.md](DISCLAIMER.md) and [SECURITY.md](SECURITY.md).

## How it works

The PC captures its screen with DXGI Desktop Duplication, scales it on the GPU and encodes it to H.264 with the graphics card's encoder (Media Foundation, with the software encoder as a fallback). The video is packed as fragmented MP4 and sent over one WebSocket on your local network, together with the PC's sound (WASAPI loopback). The phone or tablet opens `http://<your-pc>:8770` by scanning the QR code in the window, plays the video with Media Source Extensions, and sends touches, clicks and keys back, which the PC replays with `SendInput`.

The mouse pointer is not drawn into the video: the page draws it from the PC's own pointer shape, so it stays sharp and moves without waiting for the next frame.

## Features

- **Live screen** at 1080p and 30 fps by default, with other quality levels in the settings. On a home network the picture typically trails the PC by well under a tenth of a second.
- **Two ways to control.** *Touch* mode: tap where you want to click. *Trackpad* mode: move the pointer like on a laptop. Right click, drag, scroll with momentum, zoom and pan, two and three finger taps. See [docs/CONTROLS.md](docs/CONTROLS.md).
- **Keyboard.** Type with the phone's keyboard in any language, with autocorrect followed on the PC. A separate special-keys bar has Esc, Tab, Ctrl, Alt, Shift, Win, arrows and F1 to F12. A physical keyboard on the tablet works too.
- **Floating buttons** you can drag anywhere: switch mode, open or close the keyboard, show the special keys.
- **The PC's sound** on the phone or tablet, on request.
- **Several monitors**: choose which one to show.
- **One small program.** `Devasa.exe` is a single file of about 600 KB. There is no framework, runtime or browser engine inside, and the page is served by the program itself.
- **Written from scratch.** The HTTP and WebSocket server, the MP4 writer, the H.264 parser, SHA-1, the QR code encoder, the PNG writer, the logo and the installer are original C code in this repository. Devasa uses only the operating system and the C standard library.
- **Private.** No accounts, no cloud, no telemetry. Devasa never connects anywhere on its own; it only answers devices on your network that open its address.

## Install

1. Download `Devasa.exe` from the [latest release](https://github.com/dogukansahil/Devasa/releases/latest).
2. Run it. Devasa asks whether to install itself:
   - **Install Devasa** copies it to `C:\Program Files\Devasa`, adds a Start menu shortcut and registers it in *Settings > Apps > Installed apps*. Windows asks for administrator approval once.
   - **Run without installing** keeps using the downloaded file as a portable app.

To remove it, use *Settings > Apps > Installed apps* or **Uninstall Devasa** in the menu.

The first time Devasa runs, Windows Defender Firewall asks whether to allow it on networks. Allow it on **private** networks only, or the tablet cannot reach it (see [Troubleshooting](#troubleshooting)).

### Command line

```text
Devasa.exe [--portable] [--minimized]
Devasa.exe --install [--quiet]      install for all users (asks for elevation)
Devasa.exe --uninstall [--quiet]    remove an installation
```

`--portable` skips the install offer, `--minimized` starts in the taskbar. The port (8770 by default) is the `Port` value under `HKEY_CURRENT_USER\Software\Devasa`.

## On the phone or tablet

Scan the QR code with the camera, or type the address shown under it. Both devices must be on the same network. Most phones and tablets can add the page to the home screen from the browser's share or menu button; that gives a full-screen icon that reconnects by itself. Any current browser with Media Source Extensions works; Devasa has been tested on a tablet and on a desktop browser.

## Troubleshooting

### The PC shows an address, but the tablet cannot connect

Almost always the firewall. Check on the PC first:

```powershell
Invoke-WebRequest http://127.0.0.1:8770/ -UseBasicParsing | Select-Object StatusCode
```

`200` means Devasa is fine and the problem is the path to it. In an **administrator** PowerShell, allow the port from your local network only:

```powershell
New-NetFirewallRule -DisplayName "Devasa" -Direction Inbound -Action Allow `
  -Protocol TCP -LocalPort 8770 -Profile Private -RemoteAddress LocalSubnet
```

If Windows filed your home network as *Public*, change it to *Private* in *Settings > Network & internet* rather than opening the port on public networks. Undo with `Remove-NetFirewallRule -DisplayName "Devasa"`.

### The firewall is open, still nothing

- **Wrong address:** a PC with both Ethernet and Wi-Fi has two. Pick the network the tablet is on in the *Network* list.
- **AP or client isolation** on the router stops Wi-Fi devices from seeing each other. It is always on for guest networks.
- **A VPN** on either device sends local traffic elsewhere.

### The picture is black or frozen during a UAC prompt or on the lock screen

Windows does not let ordinary programs see or control the secure desktop. The picture comes back when the prompt closes or the PC is unlocked at the PC itself.

### Clicks do nothing in some windows

Windows blocks input from a normal program into windows that run as administrator (for example Task Manager or an elevated command prompt). This is a Windows protection, not a bug.

## Build from source

Requirements: Windows 10 or 11 and Visual Studio 2019 or later (or the free *Build Tools for Visual Studio*) with the *Desktop development with C++* workload. Nothing else.

```bat
build.bat release    rem build\windows\Devasa.exe, after the tests pass
build.bat test       rem tests only
build.bat cover      rem redraws docs\images\cover.png
build.bat clean
```

The build is warning-free at `/W4`.

## Project layout

```text
src/version.h            name, version, default port
src/core/                portable C: HTTP, WebSocket, SHA-1, QR, PNG, MP4, H.264, protocol, icon
src/engine/              the server and small OS helpers
src/platform/win32/      window, capture, GPU scaling, H.264 encoder, sound, input, installer
web/client.html          the page served to the phone or tablet (embedded into the exe)
tests/                   unit and socket tests, run by every build
tools/                   build helpers: page embedder, icon and cover drawers
docs/                    controls and wire protocol
```

## Security

Devasa is a remote control program, so please read [SECURITY.md](SECURITY.md). In short: there is **no access code and no encryption**; anyone on the same network who opens the address can control the PC. It never connects anywhere on its own, the page loads nothing from the internet, requests and messages are size-limited, and it runs with your normal user rights, never as administrator.

## Disclaimer

Devasa is provided as is, without any warranty. You are responsible for how and where you use it. See [DISCLAIMER.md](DISCLAIMER.md).

## License

Devasa is free software: you can redistribute it and/or modify it under the terms of the [GNU General Public License version 3](LICENSE) (`GPL-3.0-only`). It comes with no warranty.

Copyright (C) 2026 Dogukan Sahil and Devasa contributors.

**Third-party material:** none is included. The source code, the web page, the application icon (drawn by `src/core/icon.c` from simple geometry), the cover image (drawn by `tools/mkcover.c`) and the interface icons are original to this project. Devasa uses system components that ship with Windows (for example DXGI, Direct3D 11, Media Foundation, WASAPI, Winsock and the Segoe UI font) without redistributing them. The compiler's C runtime is linked statically as a system library.

Windows and GitHub are trademarks of their respective owners and are named only to describe where Devasa runs and where it is hosted. Devasa is an independent project and is not affiliated with or endorsed by any operating system, device or browser maker.

## Credits

Developed and maintained by Dogukan Sahil, with the help of the project's [contributors](https://github.com/dogukansahil/Devasa/graphs/contributors). Parts of the server, QR and PNG code come from the author's earlier project Dospeka, and the capture and encoder approach from the author's DONC.
