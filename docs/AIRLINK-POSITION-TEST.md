# Supervised controller positioning test

Work from `D:\Code\lighthouse-air-bridge`. Source changes, build scripts and
documentation belong here; generated logs and captures go under the ignored
`test-artifacts/` directory.

## Preparation

Companion `0.5.3-test5` (versionCode 12) routes both poses and inputs by the
controller's model subtype: Knuckles Left -> source 1, Knuckles Right -> source
2. Receiver names such as WM0/WM1 are diagnostic labels, not physical hands.
Unknown models are not assigned by guesswork. Status includes the last seen
model/serial binding alongside pose ages; old identity text alone is not proof
of a current connection. The test4 radio-state fix is included.

Build from the repository:

```powershell
.\scripts\build-headset.ps1
.\scripts\build-native-tracking-tests.ps1
.\scripts\build-native-usb-tests.ps1
.\scripts\build-airlink-agent.ps1 -OutputPath artifacts\native\libpimax_lighthouse_airlink_position_test.so
python -m unittest discover -s tests -p 'test_*.py'
```

The two tracking/identity test executables and the USB test executable run on
Android ARM64. They test actual C implementations with simulated data/USB calls;
passing them does not establish live rendering safety or tracking accuracy.

The explicit adapter output keeps this diagnostic separate from the legacy
bundled `.so` files. It is not automatically attached by the companion. Leave
the desktop app closed during this test to avoid its legacy auto-attach path.

## Live sequence

1. Keep the headset awake and worn. Connect Pimax Airlink and verify its image
   is animated and responsive. Wake both Index controllers in base-station
   coverage. Start with stock Pimax controllers off.
2. Check reader status. It must show three USB devices, `poll=0`, fresh HMD/left/
   right poses and model-based hand identities.
3. Attach the diagnostic in mode 0. Confirm the image still moves normally.
4. Run a bounded position window. Hold the headset still for its first two
   seconds to register the two tracking spaces, then move each Index controller
   slowly. Check left/right, distance, direction, and height.
5. Confirm the image stayed animated and compare the virtual controller motion
   with the physical Index controllers. Read logs before calling the test a pass.

```powershell
python tools\airlink_position_test.py status --endpoint 192.168.50.242:5555
python tools\airlink_position_test.py attach --endpoint 192.168.50.242:5555
python tools\airlink_position_test.py position --endpoint 192.168.50.242:5555 --seconds 20
```

Use the headset's actual Wi-Fi ADB address. Each command saves before/after
status, actions and device logs to its own timestamped artifact directory.
The attach/position commands check the exact supported Airlink version and
APK hash. The adapter refuses to replace unexpected existing import hooks;
its log acknowledges the loaded library path. Android's system-UID Airlink
package cannot be inspected with `run-as`, so hook acknowledgement comes from
inside that process, not a claimed external memory-map read.
After acknowledgement, the tool saves an attachment receipt bound to the
endpoint, adapter hash, kernel boot ID, Airlink PID and process start tick.
This survives Android log rotation and is rejected after process reuse/reboot.
It also prevents repeated attachment over an already loaded diagnostic.

## Meaning and limits of mode 15

Mode 15 is a position diagnostic: it replaces only the 12 position bytes in a
usable native controller state. Headset poses, orientation, motion fields,
buttons, connection flags and timestamps are returned unchanged. It uses a
nonblocking controller-state read. No full state is zeroed or synthesized.

The same stationary HMD registration experiment as mode 14 transforms solved
Lighthouse positions into Pimax's current headset world. This assumes matching
physical HMD reference frames; faceplate/head origin or orientation offsets are
still uncalibrated. A registration log is not a visual alignment pass.

With stock controllers off, native states may have no timestamp or valid
connection. In that case mode 15 intentionally changes nothing. Check
`position-only ... calls=... applied=... stock-time=... stock-connection=...
stock-valid=...` and `HMD registration ready` in `device.log`. Zero applied
counts cannot validate positioning. A follow-up test may require stationary
stock controllers as native-state providers, but that does not establish
Index-only operation or stock-input isolation. Mode 15 never creates handles.

Room center/floor/forward settings are not applied independently to controllers
during registration because the unchanged Pimax HMD would then occupy a
different world. Coherent room configuration remains a separate validation gate.
After Pimax recenter/relocalization, return to 0 and start a new registration.

Mode 15 requires an expiry using Android boottime, at most 60 seconds ahead.
The command accepts 5–45 second windows. Both the controller hook and the
profile reader enforce expiry, including after loss of the desktop connection.
The command also writes mode 0 in its cleanup path. Missing/invalid mode files
default to passthrough. Mode 0 restores overridden handles once, then stops
writing to them. A lease is a containment measure, not a guarantee that a frozen
Airlink process can recover without a restart.

## Recovery

```powershell
python tools\airlink_position_test.py stop --endpoint 192.168.50.242:5555
```

This requests passthrough but does not unload installed hooks. If the image is
frozen, black or streaming has failed, unload all hooks by stopping Airlink:

```powershell
python tools\airlink_position_test.py recover --endpoint 192.168.50.242:5555
```

Then reopen Airlink on the headset and reconnect; the tool does not reattach.
Keep the companion's saved base-station calibration and Android USB grants.
Do not switch Pimax's global Lighthouse route during an active Airlink session.
