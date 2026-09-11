# Roadmap

## Next Milestones

1. Keep Airlink image stable with the adapter attached but not overriding poses.
2. Validate mode 14 controller alignment in the Airlink headset world.
3. Lock durable left/right controller identity instead of relying on WM0/WM1
   discovery order.
4. Stop stock Pimax controller motion from leaking into the Index controller
   slots.
5. Validate trigger, grip, joystick, trackpad, buttons, touches, and finger
   sensor mapping through Pimax/OpenXR.
6. Report controller battery in a form Pimax EVO accepts.
7. Add haptics if the Pimax input path exposes a usable feedback channel.
8. Investigate full Lighthouse headset pose replacement after controller use is
   stable.

## Current Risks

- Raw Index pose jumps were observed when tracking coverage was uncertain.
- Airlink render freezes can happen when the adapter writes unsafe controller or
  timestamp data.
- Pimax stock controllers can still affect the visible controller models.
- USB prompts can reappear after Android forgets app permission or devices
  re-enumerate.
- Pimax firmware updates can change the debuggable Airlink process or native
  state layout.

## Test Order

Use this order before trying full gameplay:

1. Companion starts and sees the three Lighthouse USB devices.
2. Index controllers send stable solved poses while resting in good base station
   coverage.
3. Airlink stays animated with the adapter attached and passthrough mode active.
4. Controller pose override works without image freeze.
5. Room center, floor, and forward settings align the controller world.
6. Input mapping works in Pimax Home and then in a SteamVR/OpenXR app.
