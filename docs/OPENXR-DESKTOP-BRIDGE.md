# Desktop OpenXR bridge direction

## Why the path changed

Two headset shutdowns followed loading both the Airlink position adapter and the
read-only upload probe. The second happened while mode was 0 and before the
native-offset experiment began. That pair of in-process hooks is retired from
live testing. The offset implementation remains diagnostic source only; it is
not a validated or deployable feature.

The Windows Pimax OpenXR runtime already exposes controller poses and actions to
PC applications. Local binary evidence names its underlying calls:

- `pvr_getTrackedDevicePoseState` supplies HMD and left/right controller poses.
- `pvr_getInputState` supplies cached controller input.
- Pimax Home reports `/interaction_profiles/oculus/touch_controller` for the
  stock controller profile.

## Proposed architecture

1. The existing desktop process receives Lighthouse HMD, left/right controller
   poses and Index input from the companion over the authenticated ADB-forwarded
   connection.
2. It publishes a versioned, fixed-size snapshot to a local Windows shared-memory
   block. Use an atomic sequence counter, hardware timestamps, monotonic receive
   timestamps, connection flags and one pose/input record per source. Never block
   an OpenXR application thread on ADB or a socket.
3. A 64-bit OpenXR API layer reads only this shared-memory snapshot. It tracks
   OpenXR instances, sessions, paths, actions and spaces. It calls the next layer
   or runtime first and preserves native results unless bridge data is enabled,
   fresh and fully identified.
4. Pose interception maps only left/right pose action spaces. It observes the
   Pimax VIEW pose relative to the application's base space and pairs it with the
   companion's Lighthouse HMD pose to establish a fixed rigid transform. It then
   supplies Index grip/aim poses in that same base space. HMD output remains
   native during the controller milestone.
5. Input interception maps verified OpenXR actions to Index buttons/axes and
   preserves inactive/unmapped actions. Haptics are forwarded from OpenXR to the
   desktop service, then to the companion only after pose and button handling are
   stable.

## Safety and activation

- Develop as an explicit API layer first, enabled only for a launched test
  process. Do not install it system-wide during initial tests.
- The layer has a process-local kill switch and defaults to pure passthrough if
  shared memory is absent, stale, malformed, disabled or from an incompatible
  protocol version.
- An implicit layer may later be registered per-user with mandatory disable and
  enable controls in the desktop UI. Installation and removal must be reversible.
- Initial tests use a PC-side constant offset on one tracked action space. If the
  Pimax Home model moves, replace the offset with Lighthouse poses. No headset
  agent, root access or Pimax signature is required for this path.

## Implementation milestones

1. Shared snapshot protocol and deterministic reader/writer tests. **Built and
   passing.** The desktop publishes a 768-byte seqlock snapshot; the layer checks
   magic, version, size, connection, validity and a 250 ms freshness limit.
2. Passthrough OpenXR layer: loader negotiation, create-instance chaining,
   dispatch tables, action/space tracking, and diagnostics. **Built and passing
   deterministic tests.**
3. Explicit-layer harness test through the real Pimax Home loader. **Passing:**
   discovery from the packaged directory, negotiation, instance creation and
   clean teardown; no session was created. The harness also rejects a DLL loaded
   accidentally from the application's directory.
4. Pimax Home live passthrough and constant-offset tests. **Visually passing:**
   a temporary explicit environment on the actual Pimax runtime launcher loaded
   the layer in the Airlink-owned Home process. After an operator-confirmed
   passthrough gate, both virtual controller models visibly moved upward during
   the bounded +25 cm window and normal runtime was restored afterward. Earlier
   activation diagnostics created two OpenXR instances and seven action spaces.
   Pimax's
   six controller spaces omit subaction paths; their action names identify three
   left and three right grip/aim/palm spaces.
5. Controller pose alignment using paired native-view/Lighthouse-HMD samples.
   **Implemented behind an opt-in process environment switch and tested with
   deterministic poses; not visually exercised.**
6. Left/right grip and aim validation, tracking loss and reconnection behavior.
7. Trigger, grip, joystick, menu, touches and release semantics.
8. Desktop UI controls for activation, status, center, floor and forward; then
   optional full Lighthouse HMD tracking as a separate milestone.

## Bounded Pimax Home test launcher

`scripts/run-openxr-pimax-home-test.ps1` temporarily registers the bounded
implicit manifest for the current Windows user, verifies that the DLL is loaded
from the packaged directory, follows Pimax Home's multiple worker processes,
and restores the exact prior registry state afterward. Offset and bridge modes
can pause in passthrough at an operator gate, then wait for an actual controller
pose call before beginning their visual timer.
`Passthrough`, `Offset`, and `Bridge` modes are explicit; the first live change
must be `Offset`, before trying `Bridge`.

Airlink's off-screen Home process is launched by `pi_server.exe`, which is a
child of the long-running `PiPlayService.exe`, not of the Pimax EVO UI. For an
Airlink-owned visual test, use `-RestartPimaxRuntime`: the runner restarts that
runtime under a temporary explicit-layer environment, leaves EVO open for the
operator to reconnect Airlink, and restores the normal runtime afterward. This
does not modify the saved user environment or create a machine-wide registry
entry.

## Limits

This path affects Windows OpenXR applications that load the layer. It does not
by itself change headset-local menus, SteamVR applications, Pimax's non-OpenXR
overlay, or the firmware's controller battery reporting. Those require separate
integration paths or graceful fallbacks.
