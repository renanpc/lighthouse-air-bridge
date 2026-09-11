# Lighthouse Air Bridge

Experimental Pimax Crystal OG standalone Lighthouse bridge.

This repo contains the Windows desktop app, Android headset companion, native
Airlink adapter, tests, tools, and the exact native source snapshots used during
the September 11, 2026 investigation.

## Current State

The project can read the Crystal OG Lighthouse faceplate USB hardware from an
Android companion app and stream solved libsurvive poses to the desktop. Valve
Index controllers reached Pimax Airlink in supervised tests, but normal use is
not validated yet.

Known limits:

- Airlink injection is experimental and firmware-specific.
- Mode 13 caused a live rendering freeze. Mode 14 is not validated.
- Stable controller alignment to the Airlink headset world is still in progress.
- Full Pimax/OpenXR button mapping, haptics, and battery reporting are pending.
- Full Lighthouse headset pose replacement through Airlink is not proven.

Keep the diagnostic baseline as companion test3 or newer with Airlink injection
off unless you are running a supervised test.

## Layout

```text
src/PimaxBridge.Desktop/          Windows desktop app
headset/app/                      Android companion app
headset/airlink-agent/            Native Airlink adapter source and prebuilt
tests/PimaxBridge.Desktop.SmokeTests/
tests/native/                     Native replay and USB lifecycle tests
tools/                            Capture and replay helper tools
docs/                             Investigation notes and project docs
third_party/libsurvive/           Vendored libsurvive with Android fd patches
third_party/libusb/               Vendored libusb source snapshot
```

Generated captures and old published bundles are intentionally not copied into
this repo. Keep bulky live-test artifacts outside Git and copy in only a small
sanitized sample when a test needs it.

## Build

See [docs/BUILD.md](docs/BUILD.md).

Quick desktop check:

```powershell
.\scripts\build-desktop.ps1
```

Android companion check:

```powershell
.\scripts\build-headset.ps1
```

## Graphify

Run Graphify after this organization pass. Suggested excludes:

```text
.git
.code-review-graph
bin
obj
build
.gradle
.cxx
third_party
```

Include `third_party` only when you want the graph to inspect libsurvive or
libusb internals.

## Safety

The app must keep Android RSA ADB authentication enabled. Use TCP ADB only on a
trusted private LAN. Do not forward port 5555 through the router.

Do not enable Pimax global Lighthouse mode while using Airlink. That route
switch disconnects standalone streaming.

## Status Notes

- [docs/STABILITY-2026-09-11.md](docs/STABILITY-2026-09-11.md) records the live
  test results and failure boundaries.
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) describes the moving parts.
- [docs/ROADMAP.md](docs/ROADMAP.md) lists what remains before normal use.
