# Architecture

The bridge has three active parts and one retired diagnostic path.

## Desktop App

Path: `src/PimaxBridge.Desktop`

The Windows app manages ADB, first-run USB setup, trusted Wi-Fi reconnects,
room profile editing, companion install/start/stop, live packet counters, and a
versioned local shared-memory publisher. It automatically restores a missing
bundled companion after a battery reboot and keeps a PC-side calibration backup
when the headset copy is available.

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

Cold-boot faceplate preparation uses Pimax's private `pmx_hw`
`enableLightHouse(true)` operation only when the USB devices are otherwise
absent. Before that operation, companion `0.5.4-test6` durably records that the
normal route must be restored. Explicit Stop, service teardown, and a later
service start after an interrupted session call the matching
`enableLightHouse(false)` operation. The desktop reads the stopped companion's
status file and treats an unconfirmed restoration as an error. Installing or
automatically restoring the companion also performs this verified normalization
so an older build cannot leave the route selected silently.

## Windows OpenXR Layer

Path: `src/OpenXrLayer`

The 64-bit API layer chains through the standard OpenXR loader. It tracks
sessions and action spaces, reads the desktop snapshot without blocking, rejects
stale or malformed data, and aligns Lighthouse controllers to Pimax's native
VIEW pose while preserving the native HMD. Explicit loader chaining and bounded
temporary Pimax Home activation pass; Pimax's named grip/aim/palm spaces are
identified for each hand. Persistent installation, visual pose validation and
input-action substitution are not implemented yet.

## Retired Airlink Adapter

Path: `headset/airlink-agent`

The adapter is a native ARM64 agent for the verified debuggable Pimax Airlink
process. It reads the companion stream and tries to substitute controller state
on the upload side.

This path is not production-ready and must not be attached during normal or live
visual tests. Two full-loss events followed loading its position hook together
with the upload probe. The second reboot was battery-related, so causality is not
proven, but the Windows OpenXR path removes this risk entirely.

## Native Dependencies

Path: `third_party`

`libsurvive` carries project-specific Android USB patches. `libusb` is a clean
upstream snapshot. The Android app also keeps current ARM64 prebuilts under
`headset/app/src/main/jniLibs/arm64-v8a` so the APK can be built immediately.
