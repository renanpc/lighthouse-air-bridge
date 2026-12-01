# Lighthouse Air Bridge

Experimental Lighthouse tracking for the **Pimax Crystal OG in standalone mode**, with Valve Index controllers and the Lighthouse faceplate.

The goal is to run tracking entirely on the headset, including during wireless PC streaming through Pimax Airlink, without a separate desktop tracking bridge. **That goal is not achieved yet.** The headset companion can enable the faceplate and capture live Lighthouse tracking data in standalone mode; making Pimax's runtime use those poses and controller inputs remains the central blocker.

This is an independent research project, unaffiliated with Pimax, Valve or Khronos. It is a development snapshot, not a finished driver or a ready-to-play replacement for wired Lighthouse support. Work is currently paused pending a viable runtime integration path.

## What works, and what does not

| Capability | Status |
| --- | --- |
| Enable the Lighthouse faceplate from an Android companion in standalone mode | Demonstrated on the test Crystal OG |
| Access the faceplate tracking device and its two Watchman receivers | Demonstrated |
| Read and solve Lighthouse headset and Index controller poses using libsurvive | Demonstrated; tracking stability still needs validation |
| Identify left/right Index controllers across receiver reordering | Tested |
| Send tracking data from the headset to a Windows desktop bridge | Demonstrated |
| Change application-facing controller positions through a Windows OpenXR API layer | Visually confirmed with a bounded +25 cm offset in streamed Pimax Home |
| Use Index controllers reliably in Pimax Home with stock controllers off | **Unresolved:** models remained hidden in the final tests |
| Align Lighthouse controllers with the headset's native tracking origin | Implemented experimentally; not validated end to end |
| Center, floor height and forward-direction configuration | Implemented; complete Airlink behavior remains unvalidated |
| Full button/axis mapping, stock-controller isolation, battery and haptics | Incomplete |
| Replace headset tracking with Lighthouse while preserving rendering/prediction | Unproven |
| System-wide standalone Lighthouse support with no desktop bridge | **Blocked on headset runtime integration** |

Reading tracking data is a separate milestone from having Pimax's runtime recognize connected controllers and use their poses and buttons. A successful build, a fresh pose counter, or an active OpenXR action does not establish that the headset displays a usable tracked controller.

## Why standalone integration is blocked

In the support correspondence for this project, Pimax stated that AIO tracking does not support Lighthouse by design and that it provides no interface for injecting 6DoF tracking data. We can already access the hardware from standalone Android; the missing integration is between that tracking provider and the system runtime.

A supported implementation would need a way to:

- Run a headset service with durable faceplate/receiver access across startup and sleep.
- Register left/right controllers and their connection/tracking state with the runtime.
- Submit timestamped poses and button/analog inputs, with battery and haptic feedback.
- Align tracking origins, floor height, forward direction and recenter events; optionally provide headset tracking too.

Engineering access, a privileged service interface or development firmware could make further investigation possible. Root or an unlocked bootloader alone would not establish that the runtime can accept another tracking provider. The follow-up request to Pimax asks whether such a development path exists; no solution is established here.

## Components

The current PC-assisted experiment has this data flow:

```text
Lighthouse faceplate + Watchman receivers
    -> Android companion + libsurvive
    -> authenticated ADB transport (USB or Wi-Fi)
    -> Windows desktop bridge + shared-memory snapshot
    -> experimental Windows OpenXR API layer
    -> PC OpenXR application using the Pimax runtime
```

The desktop app manages device connection, companion deployment, tracking diagnostics and room configuration. Its USB setup flow can request persistent authenticated ADB over TCP; devices already reachable over Wi-Fi can connect directly. Persistence across firmware behavior and cold boots is not guaranteed.

The Windows layer is a research fallback for PC OpenXR applications that load it. It does not provide system-wide standalone tracking, change headset-local menus, or automatically add SteamVR support. The initial controller milestone leaves the headset's native tracking unchanged.

An earlier experiment modified the headset's Airlink process. **Those hooks are retired from live testing** and retained only as research history. Do not follow old attachment instructions as the current setup procedure.

## Hardware and development requirements

Live experiments used a Crystal OG with its Lighthouse faceplate, compatible SteamVR base stations, and Valve Index controllers. Other Pimax models and firmware versions have not been validated.

For builds:

- Windows and .NET SDK 10 for the WPF desktop app.
- Android SDK platform 35, Android NDK r27, CMake 3.22.1 and JDK 17 for the companion/native Android work.
- CMake 3.24 or newer and Visual Studio C++ build tools for the Windows OpenXR layer.
- Python 3 for capture/replay tools and their tests.
- Android platform tools (`adb`) for device deployment and communication.

Use the included Gradle wrapper. See [the build guide](docs/BUILD.md) for SDK paths, outputs and optional loader checks. Native tracking libraries are currently included as ARM64 prebuilts alongside their source snapshots; the companion build does not rebuild every vendored dependency.

## Build and check

From the repository root in PowerShell:

```powershell
# Build the desktop app and run its smoke tests.
.\scripts\build-desktop.ps1

# Build the Android companion APK; this does not install or start it.
.\scripts\build-headset.ps1

# Build/package the Windows OpenXR layer and run deterministic tests.
# This does not register or activate the layer.
.\scripts\build-openxr-layer.ps1

# Run desktop-side diagnostic tool tests without contacting a headset.
python -m unittest discover -s tests -p 'test_*.py'
```

The companion APK is generated at `headset/app/build/outputs/apk/debug/app-debug.apk`. The OpenXR package is generated under `artifacts/openxr/package/`.

There is no validated install-and-play flow or production release. Read the current status and test boundaries before deploying to a headset or activating a layer. Build and automated-test success do not mean live tracking is validated.

## Live-test boundaries

- Keep Android ADB RSA authentication enabled. Use wireless ADB on a trusted private network; do not expose port 5555 to the internet.
- The vendor Lighthouse route can interrupt standalone streaming. Do not toggle Pimax's global Lighthouse mode during Airlink use.
- Companion `0.5.4-test6` records when route restoration is required. Stop must confirm `enableLightHouse(false)` and a normal faceplate route before returning to normal use.
- Use companion `0.5.5-test7` or later with the current desktop and OpenXR builds. This companion adds the clock probes used to reject delayed tracking and aborts route preparation if it cannot save recovery state.
- Windows OpenXR activation is for bounded, supervised tests with restoration afterward. Do not install the experimental layer globally as a normal gaming setup.
- Preserve calibration and USB permissions. Sleep, battery reboots and receiver re-enumeration still need broader reliability testing.

Some earlier sessions included freezes and power losses. A physical short in the test headset's headstrap power cable was later found and repaired. That explains a significant hardware fault, but does not establish the cause of every rendering failure.

## Repository layout

```text
src/PimaxBridge.Desktop/    Windows connection, diagnostics and room setup app
src/OpenXrLayer/            Experimental Windows OpenXR layer and manifests
headset/app/               Android companion and native tracking bridge
headset/airlink-agent/     Retired Airlink hooks and historical diagnostics
tests/                     Desktop, native, OpenXR and Python tests
scripts/                   Build scripts and bounded OpenXR test launcher
tools/                     Capture, replay and investigation helpers
docs/                      Design, build instructions and investigation notes
third_party/               libsurvive, libusb and OpenXR header snapshots
```

Generated builds, captures, local SDK settings and Graphify outputs are excluded from Git. For optional Graphify analysis, include `src`, `headset`, `tests`, `tools`, `scripts` and `docs`; leave `third_party` out unless you specifically need dependency internals.

## Documentation and next steps

- [Roadmap](docs/ROADMAP.md): remaining integration and reliability milestones.
- [Architecture](docs/ARCHITECTURE.md): components and data flow.
- [Build guide](docs/BUILD.md): build commands and test outputs.
- [Windows OpenXR bridge](docs/OPENXR-DESKTOP-BRIDGE.md): experimental application-level integration.
- [Stability investigation](docs/STABILITY-2026-09-11.md): chronological evidence and recovery findings.
- [Historical position test](docs/AIRLINK-POSITION-TEST.md) and [upload-boundary investigation](docs/AIRLINK-UPLOAD-BOUNDARY.md): retired headset-hook experiments.

The investigation documents contain historical plans that later tests superseded. The status above includes the final observation that Index-only controller models remained hidden and the subsequent decision to pause and seek Pimax engineering access.

If development resumes, the first decision is whether Pimax can expose a headset runtime integration path. The PC fallback still needs reliable controller presence, correctly aligned Index poses and essential inputs before full Lighthouse headset tracking is attempted.

## Contributions and licensing

Reproducible findings, firmware compatibility reports and runtime integration proposals are welcome in GitHub issues. Include firmware/runtime versions and distinguish logs from visually verified behavior. Remove credentials, ADB keys and personal data from shared captures.

No project-wide license has been selected for the original bridge code yet. Public source availability does not itself grant an open-source license.

Vendored dependencies retain their own licenses and notices: [libsurvive](third_party/libsurvive/LICENSE), [libusb](third_party/libusb/COPYING) and [OpenXR headers](third_party/openxr/LICENSE). See [third-party provenance](third_party/README.md) for source revisions and local changes.
