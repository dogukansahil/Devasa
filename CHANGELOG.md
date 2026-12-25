# Changelog

All notable changes to Devasa are documented in this file. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## Versioning

Devasa uses [Semantic Versioning](https://semver.org/) in the form `MAJOR.MINOR.PATCH`:

- **PATCH** (`1.0.0` to `1.0.1`): bug fixes only, no new behaviour.
- **MINOR** (`1.0.1` to `1.1.0`): new features that keep existing settings, command line options and open pages working.
- **MAJOR** (`1.4.2` to `2.0.0`): changes that break something users rely on.

Every change that reaches `main` is listed under *Unreleased* first. A release moves those entries under a new version heading, bumps the number in `src/version.h` and the manifest, and is tagged `vMAJOR.MINOR.PATCH`; the CI then publishes `Devasa.exe` for that tag, with this file's section for that version as the release notes.

## [Unreleased]

## [1.0.0] - 2026-12-26

First release.

### Added

- Live screen of the PC in any modern browser on a phone or tablet: DXGI Desktop Duplication, GPU scaling, hardware H.264 through Media Foundation (software encoder as a fallback), fragmented MP4 over one WebSocket, played with Media Source Extensions. 1080p at 30 fps by default, with peak-constrained VBR so still screens cost little.
- Smooth playback on tablet browsers that are strict about their video buffer: live-edge steering, a watchdog for stuck playback, a keyframe every two seconds and buffer trimming that stays well behind the playhead.
- Touch mode and trackpad mode, with clicks, right click, drag, momentum scrolling, pinch zoom and pan, two and three finger taps.
- The phone's keyboard in any language with autocorrect followed on the PC, a separate special-keys bar (Esc, Tab, Ctrl, Alt, Shift, Win, arrows, F1 to F12, sticky and locked modifiers) and a shortcut panel. Physical keyboards, mice and pens on the tablet work too.
- Draggable floating buttons for the mode, the keyboard and the special keys.
- The PC's sound on the page (WASAPI loopback), on request.
- The mouse pointer drawn by the page from the PC's own pointer shape.
- Monitor choice, quality levels, stats and a full-screen view.
- A QR code with the PC's address in the window, a network list for PCs with several adapters, start with Windows, hide when a device connects.
- Self-installer (Program Files, Start menu, *Installed apps*) or portable use.
