# Roadmap

## Next Milestones

1. Validate the shared-memory Lighthouse controller path visually: correct hand,
   distance, direction and height. The first implementation aligns fresh
   Lighthouse controller/HMD samples to Pimax's native VIEW pose and leaves the
   native HMD output unchanged.
2. Make companion reinstall and calibration restoration survive real battery
   reboots. The desktop recovery implementation is built but not yet exercised
   against a rebooted headset.
3. Stop stock Pimax controller input and pose from leaking into Index actions.
4. Validate trigger, grip, joystick, trackpad, buttons, touches, and finger
   sensor mapping through Pimax/OpenXR.
5. Report controller battery in a form Pimax EVO accepts.
6. Add haptics if the Pimax input path exposes a usable feedback channel.
7. Investigate full Lighthouse headset pose replacement after controller
   positioning and essential controls work. Finish sleep/wake, reconnect,
   battery and haptics reliability after this integration milestone.

## Current Risks

- Raw Index pose jumps were observed when tracking coverage was uncertain.
- Two full-loss events followed loading both in-headset diagnostic hooks. The
  second boot was recorded as `reboot,battery`; causality is not established,
  but that hook path is retired from live testing.
- Pimax stock controllers can still affect the visible controller models.
- A battery reboot removed the ADB-installed companion package on the tested
  firmware, so desktop recovery and calibration backup are required.
- A physical short was subsequently found in the headstrap power cable near the
  battery case and repaired. It is the leading explanation for the prior power
  losses. Charging and standalone stability still need an extended observation
  pass before normal-use reliability is considered complete.
- Older companion builds did not call the inverse Pimax Lighthouse route on
  Stop. Companion `0.5.4-test6` persists restoration intent and the desktop now
  verifies the `enableLightHouse(false)` result. Keep this invariant covered as
  route and startup behavior evolves.
- USB prompts can reappear after Android forgets app permission or devices
  re-enumerate.
- Pimax firmware updates can change the debuggable Airlink process or native
  state layout.

## Test Order

Use this order before trying full gameplay:

1. Companion starts and sees the three Lighthouse USB devices.
2. Index controllers send stable solved poses while resting in good base station
   coverage.
3. Airlink stays animated with no agent attached to its headset process.
4. An Airlink-owned Pimax Home process loads the temporarily registered Windows
   OpenXR layer and visibly responds to the bounded native controller offset.
   **Passed:** both models visibly moved upward during the +25 cm test.
5. Lighthouse controller pose override works from fresh shared-memory data; a
   missing/stale snapshot returns exactly to native passthrough.
6. Validate coherent center, floor and forward settings with the Pimax HMD.
7. Essential input mapping works through Pimax/OpenXR. Exhaustive button mapping
   does not block the earlier positioning test.
