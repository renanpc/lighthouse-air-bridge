# Airlink bridge agent

This experimental ARM64 JVMTI agent targets the verified debuggable
`com.pimax.vrstreaming` build. It reads solved Lighthouse poses and Index input
from the companion's local Android socket and attempts to substitute Airlink's
upload-side controller state. Full Pimax/OpenXR input compatibility is unproven.

Mode 13 failed a live rendering test on September 11. Keep injection off during
hardware diagnostics and use a fresh Airlink process without this agent. Merely
setting mode 0 does not remove already-installed hooks. Restarting the process
unloads the agent; the desktop must not automatically reattach it.

Legacy modes differ in stock-controller fallback, timestamps and motion fields.
Modes 13/14 implement corrected motion-field assignments and tracking-loss
ownership; mode 14 additionally attempts rigid registration to the Pimax HMD.
Neither mode is validated for normal use. Their native-domain timestamp mapping
is not the same as preserving every original timestamp exactly. Headset poses
are intended to pass through, but that does not establish rendering safety.

Room center, floor height and forward-direction transforms exist in source.
Headset/controller alignment, raw pose stability, stock-controller isolation,
button semantics and battery/haptics all still need end-to-end validation.
See [the investigation notes](../../docs/STABILITY-2026-09-11.md) and the saved
recording replays; smoothing alone did not remove the large raw-pose jumps.
