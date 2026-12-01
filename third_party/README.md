# Third-Party Source Snapshots

This repo vendors the native sources needed to rebuild the current headset
companion and native tests.

## libsurvive

Path: `third_party/libsurvive`

Upstream: `https://github.com/collabora/libsurvive.git`

Base commit: `f1e6eddb669320f2a30760f4b42936bdb4306da0`

Local changes:

- Android USB file-descriptor adoption for UsbManager-authorized devices.
- Deferred close and cancellation paths for wrapped USB descriptors.
- Bounded libusb poll-failure handling for recoverable headset sleep/wake.
- Android plugin naming with `lib*.so`.
- Watchman radio-state validation for live controller reports.

## libusb

Path: `third_party/libusb`

Upstream: `https://github.com/libusb/libusb.git`

Commit: `a45bb163a603ac5ae3499806b151509848b0065c`

The copied libusb tree is clean relative to upstream. The original `.private`
folder was not copied.

## OpenXR headers

Path: `third_party/openxr`

Upstream: `https://github.com/KhronosGroup/OpenXR-SDK`

Commit: `f2448a8797c85814aa892efc1ab8707900fbcc78`

Only the generated headers required by the experimental Windows OpenXR layer
are included, with their Apache-2.0 license. See `openxr/README.md`.

## Prebuilt Android Libraries

The Android companion currently packages these ARM64 prebuilts from
`headset/app/src/main/jniLibs/arm64-v8a`:

- `libsurvive.so`
- `libdriver_vive.so`
- `libdriver_global_scene_solver.so`
- `libdisambiguator_statebased.so`
- `libposer_mpfit.so`
- `libusb1.0.so`
- `libpimax_lighthouse_airlink_agent.so`

Keep the prebuilts and their source snapshots in sync when changing native
tracking behavior.
