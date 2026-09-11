# Architecture

The bridge has three active parts.

## Desktop App

Path: `src/PimaxBridge.Desktop`

The Windows app manages ADB, first-run USB setup, trusted Wi-Fi reconnects,
room profile editing, companion install/start/stop, live packet counters, and
experimental Airlink adapter attach.

The room profile stores:

- center X/Z offset
- floor height offset
- forward yaw

The desktop app saves user settings under the current Windows user's local app
data. The repo does not contain those local settings.

## Headset Companion

Path: `headset/app`

The Android app runs on the Crystal OG standalone OS. It uses Android USB
permission prompts to open the Lighthouse faceplate devices, passes authorized
file descriptors into libsurvive, and streams versioned packets through a local
socket. The desktop app reaches that socket with an authenticated ADB forward.

The companion reads:

- HMD Lighthouse and IMU reports
- Valve Watchman receiver reports
- solved HMD and Index controller poses
- Index controller input state

## Airlink Adapter

Path: `headset/airlink-agent`

The adapter is a native ARM64 agent for the verified debuggable Pimax Airlink
process. It reads the companion stream and tries to substitute controller state
on the upload side.

This path is not production-ready. Mode 13 caused a live rendering freeze.
Mode 14 is the next alignment experiment, but it still needs validation.

## Native Dependencies

Path: `third_party`

`libsurvive` carries project-specific Android USB patches. `libusb` is a clean
upstream snapshot. The Android app also keeps current ARM64 prebuilts under
`headset/app/src/main/jniLibs/arm64-v8a` so the APK can be built immediately.
