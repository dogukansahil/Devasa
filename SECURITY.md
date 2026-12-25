# Security policy

Devasa lets a device on your network see the screen of your PC and use its mouse and keyboard. Please read this page before you use it.

## The most important point

**Devasa has no password, no access code and no encryption.** The QR code holds only the PC's address and port. Anyone who can reach that port, which normally means anyone on the same network, can open the page, see everything on the screen, hear the PC's sound and type and click as you.

So:

- Use Devasa only on a network you trust and control, such as your home network.
- Do not use it on public, shared, guest, school, office or hotel networks unless you are sure no one else can reach the PC.
- Allow Devasa in Windows Defender Firewall on **private** networks only, and keep the rule limited to the local subnet (see the README).
- Never forward the port on your router or expose it to the internet.
- Quit Devasa (tray icon > *Quit*) when you are not using it.

## What Devasa does to limit the risk

- It serves only the page (`/`), its icon (`/icon.png`), the web app manifest (`/manifest.json`) and the WebSocket (`/ws`). No files on the PC can be read or written through it.
- It never connects anywhere on its own: no telemetry, no update checks, no downloads, no cloud service.
- It runs with your normal user rights and never asks to run as administrator (only installing and uninstalling do). Windows therefore keeps it out of windows that run as administrator and out of the secure desktop: UAC prompts and the lock screen can be neither seen nor controlled through Devasa.
- Request headers are limited to 8 KB and messages from the page to 4 KB. At most 4 pages watch at once and at most 32 connections are open. A connection that has not finished its handshake within 10 seconds, or has been silent for 20 seconds, is closed, and so is a page that sends too many invalid messages.
- Input from the page is checked before it reaches Windows: every message must have its exact size, absolute positions lie on a fixed grid over the shown monitor, only known keys and mouse buttons are accepted, and typed text must be valid UTF-8 of at most 1 KB per message. When a page disconnects or loses focus, every key and button it held is released.
- The page loads nothing from other servers and carries a strict Content Security Policy.
- The parsers in `src/core/` and the server in `src/engine/` are covered by tests that run on every build.

These measures limit mistakes and misuse of the protocol. They do **not** stop a person on your network who opens the address: by design, that person can use the PC.

## Reporting a vulnerability

Please do not open a public issue. Use GitHub's private vulnerability reporting on this repository (*Security > Report a vulnerability*) and describe how to reproduce the problem. You can expect a first answer within a week.

Crashes, memory errors, ways to reach anything on the PC beyond the screen, sound, mouse and keyboard, and ways to affect the PC from outside the local network are treated as security issues. The missing access code itself is a documented design choice, not a vulnerability.
