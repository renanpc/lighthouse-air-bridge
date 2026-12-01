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
2. The companion and desktop exchange monotonic clock probes over the packet
   connection. The desktop uses a conservative estimate of capture time and
   discards stale poses, including poses buffered in ADB or TCP. The version 2
   shared snapshot stores that capture time and a stream epoch for reconnects.
   The OpenXR layer reads the snapshot independently of ADB and the socket.
3. A 64-bit OpenXR API layer reads only this shared-memory snapshot. It tracks
   OpenXR instances, sessions, paths, actions and spaces. It calls the next layer
   or runtime first and preserves native results unless bridge data is enabled,
   fresh and fully identified.
4. Pose interception maps left/right pose actions so applications can query
   each hand, including actions created with both subaction paths. For a
   stationary application reference space, it establishes one rigid transform
   from a short window of fresh, nearby samples while both headset poses stay
   still. It keeps that transform until the stream reconnects, the base space
   is destroyed, or the runtime announces a tracking-origin change. When
   alignment is pending, hold the headset still briefly. The layer applies the
   room profile in Lighthouse Y-up coordinates and composes the application's
   action-space offset. Headset rendering continues to use native tracking.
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
5. Controller pose alignment using a fixed transform from a stationary
   sampling window. **Implemented behind opt-in bridge mode and covered by
   deterministic tests. Headset validation is pending.**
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

Build and install companion `0.5.5-test7` or later and rebuild both Windows
components together. The desktop requires clock probe support and the layer
requires the version 2 snapshot. Room profiles captured by older desktop
builds may contain incorrect axes. Recapture center, forward and floor with
the updated desktop app. These settings adjust bridged controllers relative
to native headset tracking.

This path affects Windows OpenXR applications that load the layer. It does not
by itself change headset-local menus, SteamVR applications, Pimax's non-OpenXR
overlay, or the firmware's controller battery reporting. Those require separate
integration paths or graceful fallbacks.
