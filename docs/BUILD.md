# Build

Run commands from the repo root:

```powershell
cd D:\Code\lighthouse-air-bridge
```

## Requirements

- Windows
- .NET SDK with `net10.0-windows` support
- Android SDK with platform 35
- Android NDK r27
- CMake 3.22.1 from the Android SDK
- JDK 17
- Gradle wrapper from `headset\gradlew.bat`

On this machine the known working Android paths are:

```text
C:\Android\android-sdk
C:\Program Files\Java\jdk-17
```

Do not commit `headset/local.properties`. If Android Studio needs it, copy the
example and edit it locally.

## Desktop

```powershell
.\scripts\build-desktop.ps1
```

This builds the WPF desktop app and runs the smoke tests.

## Android Companion

```powershell
.\scripts\build-headset.ps1
```

Output:

```text
headset\app\build\outputs\apk\debug\app-debug.apk
```

The desktop publish step includes this APK when it exists.

## Airlink Agent

```powershell
.\scripts\build-airlink-agent.ps1
```

Output:

```text
headset\airlink-agent\libpimax_lighthouse_airlink_agent.so
```

This adapter is experimental. Do not attach it during hardware diagnostics.

## Native Android Test Binary

```powershell
.\scripts\build-native-usb-tests.ps1
```

Output:

```text
artifacts\native\usb_lifecycle_radio_tests
```

This creates an Android ARM64 test binary. Push and run it on the headset only
when a live native test is intended.

## Controller identity and position diagnostics

```powershell
.\scripts\build-native-tracking-tests.ps1
.\scripts\build-airlink-agent.ps1 -OutputPath artifacts\native\libpimax_lighthouse_airlink_position_test.so
python -m unittest discover -s tests -p 'test_*.py'
```

This builds `artifacts/native/tracking_tests` and
`artifacts/native/controller_identity_tests` for Android ARM64, and a separate
diagnostic adapter. The Python tests run on the desktop without contacting a
headset. Follow [AIRLINK-POSITION-TEST.md](AIRLINK-POSITION-TEST.md) for the
supervised live test and recovery sequence.

## Windows OpenXR layer

```powershell
.\scripts\build-openxr-layer.ps1
```

This builds the 64-bit explicit API layer, runs deterministic dispatch,
shared-snapshot, alignment and passthrough tests, and packages the DLL and JSON
manifest under `artifacts\openxr\package`.

To verify real discovery and instance chaining through Pimax Home's OpenXR
loader without creating a VR session:

```powershell
.\scripts\build-openxr-layer.ps1 `
  -LoaderPath 'C:\Program Files\Pimax\PVRHome\Engine\Binaries\ThirdParty\OpenXR\win64\openxr_loader.dll'
```

This does not register the layer or change system-wide OpenXR settings.

The packaged explicit manifest is in `artifacts\openxr\package`; the bounded
implicit manifest is isolated under `artifacts\openxr\package\implicit` so an
explicit-directory scan cannot discover the same layer twice. Both manifests
use paths relative to their manifest files.

For a supervised Pimax Home test:

```powershell
.\scripts\run-openxr-pimax-home-test.ps1 `
  -Mode Offset -OffsetYCentimetres 25 `
  -RestartExistingHome -RestartPimaxRuntime `
  -WaitForHomeSeconds 300
```

Disconnect and reconnect Airlink in the already-open EVO window while the
runner waits. `-RestartPimaxRuntime` supplies explicit activation to
`PiPlayService.exe`/`pi_server.exe`, which actually launch the streamed Home
process; it does not alter the saved Windows environment. Offset and bridge
modes do not start their visual timer until an active controller pose reaches
the layer. The runner stops its test processes and restores the normal Pimax
runtime on every success or failure path.
