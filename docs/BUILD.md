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
