# Controller stability investigation — 0.5.3-test1

## Evidence and limits

- User reported full Index motion, but twitching even when stationary, positions
  far from the headset, and apparent stock-controller interference. Image remained responsive.
- Native logs from the preceding session contain metre-scale changes and repeated
  global scene solves. A global solve can change the origin/floor; a saved
  calibration being present does not prove that calibration is accurate.
- The initial 15-second capture `test-artifacts/pose-baseline-20260911.json`
  contains **zero poses**. Device status subsequently confirmed no live USB
  devices and `mWakefulness=Asleep`. It is not a stationary-noise baseline.
- After installing/restarting the companion, all three USB devices opened again.
  `test-artifacts/pose-native-corrected-20260911.json` contains 5,855 HMD poses
  across 12 seconds, zero duplicate/reordered timecodes, maximum consecutive
  position step 2.08 mm, and 6.1/6.2/8.7 mm per-axis range. Neither controller
  produced poses during this recording. The user did not confirm a stationary
  setup, so this is a live-stream sanity check, not a controller jitter result.
- Startup log confirms `Runtime calibration locked to 3 saved base-station poses`.
- `survive_default_pose_process` was missing from the native observer. The
  upstream default updates `OutPose` and `OutPose_timecode`; the Kalman tracker
  uses that timecode when deciding whether to publish a pose.
- PLHB v1 carries raw libsurvive Z-up world coordinates; the room transform and
  Pimax state were treating them as Y-up.
- Legacy velocity used receive time even though frames can arrive in bursts.
  The payload already contains 48 MHz device ticks.
- Local decompilation of `ControllerState.java` and the Airlink
  `UploadControlDof` constructor agree on accel at 0x1c, gyro at 0x28,
  timestamp at 0x38 and linear velocity at 0x90. The older experiment put
  angular velocity in accel and linear velocity in gyro.
- Stopping all motion fields previously stopped visible motion. That alone does
  not prove source exclusivity or identify a particular validity gate.

## Implemented corrections

The companion preserves the libsurvive default pose bookkeeping and rejects
non-finite, invalid-quaternion and nonadvancing poses. When at least two saved
base-station poses have finite positions and plausible unit quaternions plus
OOTX calibration, runtime automatic recalibration is disabled in memory only.
The saved configuration is not rewritten to disable future calibration. With
fewer than two saved stations the normal calibration path remains enabled.
This freezes a known origin; it cannot repair bad base-station calibration.

The new `tracking_math.h` path uses hardware time for derivatives, rejects
published samples older than 150 ms, handles quaternion sign continuity,
attenuates small high-frequency noise, and rejects implausible single-sample
jumps. After a gap it requires eight consecutive plausible samples to reacquire,
resetting velocity. Velocity and angular-rate magnitudes are bounded. These
thresholds are experimental; fast-motion latency and rejection rates need live
measurement. PLHB remains raw Z-up; conversion happens at the adapter boundary.

### Mode 13 — corrected state, no HMD registration

- Convert world position `(x,y,z)` to `(x,z,-y)` and left-multiply the world
  quaternion by a -90-degree X rotation; device-local axes are not changed.
- Use filtered controller-local angular velocity for gyro and world-space
  linear velocity in its proper field. Acceleration is zero pending verification
  of Pimax's gravity convention. Gyro frame/units still require empirical confirmation.
- Start with a zero-initialized 208-byte controller state once Index ownership
  is established. Never copy stock position, rotation, velocity, buttons or axes.
- Anchor an independent advancing timestamp in the native time domain, continuing
  even if a stock controller's timestamp later becomes zero. Initial native
  timestamp availability and its offset still need testing with stock controllers off.
- Stale data becomes disconnected/untracked, not stock fallback. Mode 0 returns
  to original controller state. This is suppression, not hardware power-off.
- An existing room profile is applied after Z-up conversion. Legacy profiles
  captured before this conversion may be wrong and must be recaptured; do not
  interpret a remaining offset in mode 13 as a failure of the jitter filter.

### Mode 14 — optional registration to Pimax's current HMD space

Read-only observation of `sxrGetPredictedHeadPose` copies a fresh sample using
try-lock, never waits for the socket thread, and returns the original head state
unchanged. On the socket thread, at least one second / 60 samples of a stationary
headset in both tracking systems estimates and averages one rigid transform.
The transform is held, not recomputed every frame, and applies to controllers.
No HMD pose or rendering timestamp is replaced. On Lighthouse HMD reacquisition
or stream reconnection the registration must be reacquired.

Mode 14 intentionally does not apply the standalone room profile to controllers
alone, because Pimax's unchanged HMD would then be in another world. A later
room/recenter implementation must transform both sides coherently. Registration
assumes the libsurvive faceplate-to-head orientation is appropriate; any remaining
local-axis/extrinsic offset requires calibration. Pimax recenter/relocalization
detection and automatic registration invalidation are not implemented; switch
mode 0 then 14 and hold still to register again after a recenter.

## Testing and deployment

`tests/native/tracking_tests.c` includes the actual adapter so it exercises state
serialization and HMD passthrough, not just isolated math. It has passed on the
Crystal's ARM64 Android runtime with warnings-as-errors compilation. Checks cover
burst-arrival invariance, duplicate/invalid/stale data, outliers/reacquisition,
stationary noise attenuation, quaternion sign flips, basis conversion, rigid
registration, motion field offsets, independent timestamps, dropout suppression,
and byte-preserving/nonblocking HMD observation. These are synthetic tests, not
proof of live tracking quality. The companion APK also builds successfully.

Build artifacts for this experiment:

- `headset/app/build/outputs/apk/debug/app-debug.apk` — companion 0.5.3-test1.
- `test-artifacts/libpimax_lighthouse_airlink_agent_stable.so` — opt-in adapter;
  do not confuse it with the older bundled desktop adapter.
- `test-artifacts/companion-before-stability.apk` — pre-test companion backup.
- Headset app-private `files/libsurvive-config.pre-stability-20260911.json` — calibration backup.

Modes are selected by pushing the provided `mode-corrected.txt` (13),
`mode-aligned.txt` (14), or `mode-off.txt` (0) to
`/data/local/tmp/pimax_lighthouse_test_mode.txt`. Without a mode file the legacy
default still applies; the test modes are deliberately opt-in.

Do not attach different agent builds into one Airlink process. Restart Airlink,
verify the pinned APK version/hash as the desktop normally does, and attach only
the test library to the new PID. Leave the older desktop app closed during this
manual test to avoid its automatic attachment of the old bundled agent.

Next live test: stock controllers off; Index controllers awake on a firm visible
surface; establish a raw recording and inspect rejection counters in mode 13.
Then test slow and fast movements with rendering continuity. Only afterward
enable mode 14, hold the headset still for registration, and check hand position
relative to the headset. Do not run repeated unmeasured visual mode changes.

Latest device handoff: companion 0.5.3-test1 installed with calibration backup;
old Airlink PID 9115 stopped; new Airlink PID 9986 launched and the test library
attached once. Mode file is 13. The agent log says it is waiting for an active
Airlink streaming session (native streaming libraries are not loaded yet).
Mode 14 registration has not been enabled or visually validated. Temporary
diagnostic ADB forwards 56152 and 64740 were removed. The older Windows bridge
was not running during this setup; keep it closed to avoid a second adapter.

Battery reporting through Pimax's separate status channel, actual stock-controller
power-off, hand-identity mapping (currently WM0/WM1 discovery order), haptics and
all OpenXR button/axis semantics remain separate unresolved work.

## Live failure and rollback — 05:17–05:19 device time

The user connected with mode 13 and reported that the headset screen was off.
Android reported Awake, Display Power ON, external power and 90% battery.
Both Index sources were producing native poses at this point. Mode 0 was pushed
to disable injection, but no visual recovery was confirmed.

At 05:17:52.807, Airlink PID 9986 aborted in `WiFiService` with:
`FORTIFY: pthread_mutex_lock called on a destroyed mutex`. The stack runs through
ASIO's scheduler, `AsioUtil::blockRun`, `WiFi::blockRun`, and
`Transfer::blockRunWiFi`. Logs immediately before this show stream teardown,
display-vsync failures and internal USB disconnection. This is a confirmed
shutdown-path crash; it does **not** establish the trigger for the earlier black
image, nor exonerate the adapter. No adapter frame appears in that crash stack.

Preserved log: `test-artifacts/pimax-airlink-black-20260911.log`.
No tombstone file was readable with current permissions.

Airlink was stopped and relaunched cleanly as PID 10234, with **no adapter
attached** and the mode file left at 0. The desktop bridge was not running.
The companion hardware service remains installed/running; it does not inject
controller state into this fresh Airlink process. Await visual confirmation of
the unmodified Airlink baseline before any further injection. Mode 13 has failed
this live rendering test; synthetic-test success is not runtime validation.

## Baseline and stationary recording after rollback

The user confirmed the image returned without the adapter. Airlink remained PID
10234 throughout the subsequent recording work; mode stayed 0 and no agent was
attached. The companion hardware reader initially continued producing poses.

The first pre-confirmation capture (`pose-airlink-baseline-20260911-0522.json`)
had all sources but cannot be labelled stationary. After the user confirmed both
Index controllers resting still, the next recording had no samples: the native
reader had entered a `LIBUSB_ERROR_IO` log storm and then stopped with poll=-4.
Preserved log: `test-artifacts/pimax-usb-reader-failure-20260911.log`. Only the
companion was force-stopped/restarted; Airlink was left running. The user later
confirmed the controllers had powered off and that they turned them back on.

Several attempts were invalidated by headset sleep / internal USB detach or
controller startup. Specifically the confirmed-0523 and index-resumed recordings
are empty, confirmed-retry has HMD only, and wake-retry has only one controller
sample. Do not use them as noise measurements. One temporary KEYCODE_WAKEUP was
sent; no power-policy settings or global Lighthouse route were changed.

After the controllers resumed, `test-artifacts/pose-index-still-final-20260911.json`
contains a usable 15-second controller recording under the requested stationary
conditions: 1,894 source-1 poses and 2,876 source-2 poses, with zero duplicate or
reordered hardware timecodes. Source 1 spans 32.5/31.0/23.7 cm on its axes, with
maximum consecutive step 16.32 cm and three steps above 10 cm. Source 2 spans
18.3/29.0/25.1 cm, maximum step 11.73 cm and two steps above 10 cm. No HMD poses
were present (only the two Watchman receivers were open). These are **raw solver
outputs, before filtering or Airlink injection**. The twitch therefore is not
solely a Pimax/stock-controller mixing problem. The exact reason for raw solver
instability remains unresolved; calibration, optical observations and USB
reconnection lifetime need investigation before another visual injection test.

Source review also found a concrete USB lifetime mismatch: libusb's local
`core.c` documentation requires the descriptor passed to `libusb_wrap_sys_device`
to remain open until `libusb_close`. Our driver wraps the Java-owned descriptor
directly, while Java closes it on detach and before native shutdown. This is a
likely contributor to the reconnect errors, not yet a proven cause of the raw
pose jumps. Fix ownership/ordered teardown and test repeated disconnect/reconnect;
do not merely suppress the errors or keep reporting cumulative poses as live.

At handoff Airlink PID remains 10234, companion PID 10965, mode 0, no adapter;
two Watchman devices open but LHR not open. A USB permission activity exists in
the task history, which alone does not prove a currently unanswered permission
prompt. Temporary diagnostic forward 49806 has been removed. User may stop
holding controllers still; no further live test is running.

## Repeat with clear visibility to all three base stations

The user repositioned both controllers and confirmed visibility to all three
stations. Repeated the same 15-second, raw-pose capture with no injection, mode 0,
Airlink PID 10234 unchanged and the same native session (two USB devices,
five cumulative adoptions before/after; awake throughout both status checks).
Artifact: `test-artifacts/pose-index-clear-3stations-20260911.json`.

| Metric | Source 1 previous / clear view | Source 2 previous / clear view |
|---|---|---|
| Samples in clear-view capture | 1,850 | 2,421 |
| Largest consecutive step | 16.32 / 11.11 cm | 11.73 / 9.15 cm |
| Median consecutive step | 0.141 / 0.167 mm | 1.614 / 4.414 mm |
| Maximum single-axis range | 32.53 / 15.50 cm | 29.03 / 34.70 cm |
| Duplicate/reordered hardware ticks | 0 / 0 | 0 / 0 |

Repositioning reduced the largest isolated steps, but did not produce stable
stationary tracking; source 2's typical consecutive movement increased. This
weakens a simple visibility-only explanation. It does not distinguish faulty
base-station calibration, reflections, optical decoding/model errors or other
raw-solver faults. No USB reconnect occurred in this capture based on unchanged
adoption counts; prior USB lifetime failure remains a separate bug to address.
No HMD source was available, so headset/controller registration cannot be tested
from this recording. Diagnostic forward 50679 was removed; no settings changed.

### Requested second clear-view read

Artifact: `test-artifacts/pose-index-clear-3stations-repeat2-20260911.json`.
Another 15 seconds with injection off, PID 10234 unchanged, headset awake at
both checks and USB counts unchanged (2 live / 5 cumulative adoptions).

- Source 1: 1,835 samples, median step 0.120 mm, maximum step 1.647 mm,
  per-axis range 0.237/1.566/2.330 cm; no >10 cm steps. A major improvement
  in isolated jumps, but the centimetre-scale range still prevents calling
  this fully stable precision tracking.
- Source 2: 2,885 samples, median step 1.272 mm, maximum step 25.266 cm,
  per-axis range 12.289/29.412/12.770 cm; two >10 cm steps.
- Neither source has duplicate/reordered hardware times. No HMD samples.

In this recording severe jumps are concentrated on source 2. Do not generalize
this one run to a permanent hardware fault or equate source discovery order to
confirmed physical left/right hand identity. Diagnostic forward 55605 removed.

## USB lifecycle implementation — 0.5.3-test2, user away

The user left both Index controllers on a chair in the play area and authorized
continuing. Work stayed on the hardware reader and saved-data analysis. No new
Airlink adapter was attached, mode remained 0, and no global tracking-route or
power-policy setting was changed. The service's existing wake-lock behaviour
was not modified. Physical sleep can still remove the receivers and power off
the controllers; software recovery cannot promise to wake a powered-off Index.

Implemented in the companion and the sibling libsurvive source:

- Duplicate Android-authorized USB descriptors with CLOEXEC. Cancel native work
  before closing Java connections; retain each native duplicate until the
  libusb wrapper has closed. Never close a reused Java descriptor number.
- Keep an Android-wrapped Watchman receiver open during radio timeouts instead
  of reopening its temporary libusb device with unsupported libusb_open.
- Return after a successful failed-transfer resubmission; do not fall through
  into cancellation/free. Treat NO_DEVICE as terminal.
- Bound repeated libusb poll failures with a short delay and a stopped-reader
  result instead of a CPU/log spin. Release the context semaphore when polling
  ends; serialize JNI lifecycle operations and acquire it correctly on close.
- Check reader health every two seconds; rebuild stopped sessions with bounded
  retry backoff and rescan for Android-authorized devices. Suppress repeated USB
  permission prompts after an explicit denial until detach/new enumeration.
- Report per-source pose age, including -1 for no samples, separately from
  lifetime pose/adoption totals. Native-mode status no longer displays the
  unused Java packet counters as if they were native tracking activity.

Validation completed:

1. Android driver and companion APK built successfully. New release/has-fd
   entry points are exported. Companion version is 0.5.3-test2, versionCode 9.
2. Native fd-ownership test passed 1,000 cycles on the headset: close caller fd,
   reuse its number for an unrelated file, retain valid native I/O, idempotent
   cleanup, CLOEXEC, invalid acquisition and no descriptor leaks.
   This is a descriptor-ownership test, not a simulated libusb device.
3. Three clean service stop/start cycles completed in the same companion
   process (11415), each re-adopting all three USB devices. Airlink stayed PID
   10234 throughout. All three pose sources resumed after configuration settled.
   A right-controller config-read retry was logged, then recovered.
4. Final APK was installed with --no-streaming -r after a graceful service stop,
   matching this firmware's existing install workflow. The fresh companion
   process 11614 loaded three saved stations and resumed all three pose sources.
   Persistence across an actual headset reboot was not retested.
5. No physical detach/reattach, sleep/wake, induced fatal I/O recovery or
   visual/controller-motion test was performed in these stop/start cycles.
   These remain necessary; do not label automatic recovery fully validated.

Artifacts: usb-reader-restart-20260911.json,
usb-lifecycle-validation-20260911.log, usb_fd_tests and
companion-0.5.3-test2-usb-lifecycle.apk under test-artifacts.
The old test1 APK and pre-change driver are retained there for rollback.
Published desktop distributions and their bundled adapter were not updated.

### Stationary readings after the USB change

Both new captures are 15 seconds, raw output before filtering/injection, with
the controllers in the user-described resting position. The HMD now also had
fresh samples. No duplicate/reordered hardware times were recorded.

| Capture | Source 1 samples / max step | Source 2 samples / max step | HMD samples / max step |
|---|---|---|---|
| pose-after-usb-lifecycle-20260911.json | 1,881 / 0.066 mm | 2,811 / 12.57 mm | 7,122 / 0.126 mm |
| pose-after-usb-restart-cycles-20260911.json | 1,886 / 0.029 mm | 2,601 / 16.84 mm | 7,150 / 0.0067 mm |

In the second capture source 1's largest single-axis range is 0.192 mm; source
2's is 20.42 mm. This is substantial improvement over earlier captures, but
source 2 remains visibly noisy in principle and no moving-controller accuracy
or latency was measured.

Important confound: the first test2 startup logged zero usable saved stations
and allowed automatic calibration. Subsequent restarts loaded and locked three.
The current saved station poses differ from the older pre-stability backup.
No manual reset was issued; the reason for that initial zero-station load has
not been established. Changed calibration, receiver availability and controller
placement mean this is NOT a controlled causal test of the USB fix.
Both configurations are preserved as libsurvive-config-after-usb-lifecycle.cfg
and libsurvive-config-pre-stability.cfg in test-artifacts.

Startup also warns that controller firmware 1693638519 is newer than the
version verified by this pinned driver (1632556731). That is an investigation
lead, not proof of unsupported tracking or a recommendation to flash firmware.

### Offline replay result: smoothing is not the fix

tests/native/replay_tracking.c runs the actual tracking_math.h filter on saved
poses outside Airlink; tools/replay_poses.py measures its accepted output.
The replay supplies zero transport delay, so it is an optimistic filter test,
not live pipeline validation.

Across the older noisy captures, filtered maximum output steps remain
approximately 12–35 cm. In one recording the largest accepted output step
exceeds the largest raw consecutive step because accepted samples can be
farther apart after rejection; these are not equal sample intervals.
The latest old source-2 maximum drops from 25.27 cm to 17.80 cm, still unusable.
Do not tune away the symptom and call raw tracking fixed.

For the new cleaner captures, source-2 filtered maximum steps are 5.17 mm and
9.51 mm. The remaining centimetre-scale drift survives smoothing. No change to
the live filter or Airlink agent was deployed.
Reports: filter-replay-20260911.json and filter-replay-after-usb-20260911.json.

### Next validation gates

1. When the user returns, verify actual headset sleep/wake and receiver
   re-enumeration. Wake controllers physically if powered off; compare fresh
   pose ages and reader recovery rather than cumulative totals.
2. Map WM0/WM1 to physical controllers, verify calibration survives a fresh
   process/reboot, then record raw optical/IMU evidence and station residuals
   for the remaining source-2 jumps. Test changes one at a time.
3. Re-establish stationary and moving tracking before room/HMD registration.
   Native HMD data is now available, but no alignment was applied this turn.
4. Only then resume supervised Airlink testing. Mode 13's rendering failure,
   stock-controller isolation, full input semantics and battery reporting are
   unresolved; keep the desktop auto-attach path off during diagnostics.

Final observed state: companion 11614, Airlink 10234, mode 0, all three native
USB devices open with fresh HMD and controller poses. No diagnostic forwards
remain. The reader may continue until sleep, but no future monitoring or
unattended injection test has been scheduled.

## Physical sleep/wake: test2 failed cleanup; test3 deployed

User returned, connected Airlink, then confirmed sleep and wake. Mode remained 0
and Airlink PID 10234 was never restarted or injected during these checks.

At 06:24:07–06:24:28 device time, Android confirmed Asleep, power_button reason.
All three USB devices disappeared. Companion 11614 stayed running with native
USB count 0, poll=0, unchanged pose totals and steadily increasing pose ages.
No repeat of the earlier poll-error storm was seen. A late LHR permission-denied
message appeared after detach; this does not prove the user pressed Deny.
It cleared when the device successfully reopened on wake.
Artifact: physical-sleep-20260911-0624.log.

At 06:25:40, fresh HMD and both controller poses had resumed in the same
companion process, but Android had 3 sessions while native USB count was 6.
Later, HMD/right poses stopped advancing while left continued. Native HMD names
included T21 rather than only T20. The process retained descriptors pointing to
deleted USB nodes alongside current nodes, so this was not just a misleading
adoption-total display. Artifact:
physical-wake-orphan-handles-20260911-0626.log.
Do NOT mark the test2 physical sleep/wake check as passed.

Source investigation and deterministic reproduction:

- Closing a configuration packet between submissions used to resubmit it before
  cancellation. If the device was already gone, submission failed and no
  completion callback would ever release the packet's active-transfer count.
- Initial interrupt-transfer submission failure likewise left an allocated
  transfer and active count with no future callback.
- Android release called teardown concurrently with libusb configuration
  callbacks, which run outside the libsurvive context semaphore.

tests/native/usb_lifecycle_tests.c includes the actual driver implementation and
substitutes deterministic USB submission/cancellation results. The old source
failed its first assertion: detach-before-first-config-submit retained cfg_user
and active_transfers instead of acknowledging close. This demonstrates a
concrete cleanup defect consistent with the live orphan handles; it does not
prove every orphan in that live session followed precisely that path.

Test3 changes (versionCode 10):

- Track whether a config transfer is in flight. Free dormant packets directly;
  free active packets only after their callback. Never submit new work merely
  to cancel a removed device.
- Balance interrupt allocation/submission failure cleanup and return an error
  the caller actually recognizes. Do not attach readers after a NO_DEVICE
  configuration completion.
- Queue Java-requested cancellation to the native poll thread. The Java source
  fd is invalidated immediately; its native duplicate remains until teardown.
- Reap already-closed devices before waiting for USB callbacks on shutdown.

Six actual-driver fault-injection cases passed on the headset, compiled with
warnings-as-errors (existing upstream switch warnings disabled):
detach before initial config submission; active config cancellation ordering;
detach during config retry delay; NO_DEVICE config callback; config submission
failure; interrupt submission failure. These use mocked USB calls and do not
replace physical re-enumeration testing. The old failing executable is retained
as usb_lifecycle_tests_before; the fixed executable is usb_lifecycle_tests.

Built the upstream driver and companion successfully and saved the old bundled
driver as libdriver_vive-before-config-teardown.so. Preserved current calibration
as libsurvive-config-before-test3.cfg. The old companion did not report a
completed graceful stop before replacement; its installed update cleared that
old process. Installed test3 with --no-streaming -r and started companion 12481.
It loaded and locked three saved base stations, with three native USB devices.
Two clean stop/start cycles then passed in this same process, each returning
three native devices; Index controllers were not providing poses during those
cycles. Report: usb-reader-test3-restart-20260911.json.

At this handoff, HMD poses are fresh; Index controllers need waking again.
No new controller-noise or registration measurement was attempted. Next obtain
fresh poses from both Index controllers, repeat physical sleep/wake, and check
both native count and deleted-node descriptors before proceeding to motion.
Airlink remains 10234, mode 0, desktop distribution unchanged.

### Test3 physical sleep: cleanup confirmed, wake pending

At 07:00:30 both Index sources and the HMD had fresh poses in companion 12481,
native count 3/adoptions 3. Its USB descriptors were the expected Java/native
pairs for three current nodes, with no deleted nodes.

After the user's second physical sleep confirmation, at 07:01:46 Android
reported Asleep / power_button. Both Java and native device counts were 0 and
the process held no USB-node descriptors. The native reader remained running
with poll=0; pose ages were about 17.6 seconds, with no permission warning.
The retained log showed the expected device-loss event, not a poll-error storm.
Companion 12481 and Airlink 10234 remained unchanged, mode 0.
Artifact: physical-sleep-test3-20260911-0701.log.
This validates the sleep-side cleanup in this cycle only; wake/reacquisition
and absence of new orphan devices still need to be checked.

At 07:03:13 after the user's wake confirmation, all three cumulative pose
counts had advanced and adoptions increased from 3 to 6, in the same companion
12481. However Android had already gone back to sleep about 2.5 seconds before
the query, with reason p-sensor. Java/native counts were again 0 and no USB
node descriptors remained. This is evidence of reacquisition followed by clean
cleanup, not a sustained awake validation snapshot. Airlink 10234 and mode 0
were unchanged. Ask the user to wear the headset while the next check runs.
Artifact: physical-wake-test3-proximity-sleep-20260911-0703.log.

### Test3 awake confirmation: recovery check passed for this cycle

The user confirmed wearing the headset and green Index controller LEDs.
At 07:04:10 and 07:05:05, Android remained Awake/display ON; companion 12481 and
Airlink 10234 were unchanged, mode 0. All three pose sources were fresh at both
checks, native USB count stayed 3, lifetime adoptions stayed 9, poll stayed 0.
Six expected USB descriptors (Java/native pairs) pointed only to three current
nodes; none pointed to deleted nodes. The device paths changed on enumeration,
which the bridge handled without a service/process restart. The earlier
sleep-side zero-handle check plus this sustained awake check passes this
bounded physical sleep/wake cleanup/reacquisition test. It is not a long-term
stress test or proof of controller accuracy.

Captured 15 seconds of raw data in
pose-test3-awake-after-sleep-20260911-0704.json: source 1 has 1,706 samples,
source 2 has 2,618 and HMD has 7,382, with no duplicate/reordered source ticks.
Maximum steps: source 1 0.739 mm, source 2 159.99 mm, HMD 6.08 mm.
The user was wearing the headset but had NOT been instructed to keep the
controllers stationary for this capture. Do not label these movement ranges
as measured stationary noise. The source-2 steps warrant a controlled
stationary test next, and physical left/right source identity remains unverified.
Status/descriptors/log artifact: physical-wake-test3-confirmed-20260911-0704.log.
The temporary recording forward was removed; no adapter was injected.

### Confirmed stationary controller test after recovery

The user confirmed both Index controllers resting on a firm surface while
keeping the headset awake. Captured 15 seconds in
pose-test3-confirmed-still-20260911-0706.json. Both status checks (07:06:19 and
07:07:15 device time) showed Awake, companion 12481, Airlink 10234, mode 0,
native USB count 3/adoptions 9, poll=0 and fresh poses for all three sources.
No stream queue drops or USB re-adoptions were recorded between those checks.

- Source 1: 1,577 samples, maximum step 4.595 mm, median step 0.0104 mm,
  largest single-axis range 5.937 mm.
- Source 2: 2,093 samples, maximum step 275.726 mm, median step 1.279 mm,
  largest single-axis range 338.915 mm; 13 steps exceeded 10 cm.
- No duplicate/reordered hardware ticks in either controller source.
- HMD was worn, not declared stationary; its motion is not a noise benchmark.

This confirms severe source-2 raw tracking instability independent of the
recent USB-reconnect defect and Airlink injection. It does not distinguish
calibration, optical decoding, sensor geometry/IMU handling or hardware faults.
Do not call source 2 the physical right controller until its identity is tested.
Status artifact: confirmed-still-test3-status-20260911-0706.log.

Added optional --include-inputs to the existing read-only capture utility,
decoding the companion's type-4 144-byte button/axis frames. The first 3-second
input baseline attempt (input-identify-baseline-test3-20260911.json) returned
no samples and is invalid for identification. Physical left-trigger input
identification is the next user-assisted step. No headset code or agent was
changed during this stationary measurement turn.

User clarification after this capture: the controllers may have been outside
the tracking area, and the user requested deferring this variation for now.
The capture remains a record of raw output, but adequate optical coverage was
not established; do not use it to diagnose defective hardware or a solver bug.
Defer noise acceptance testing until confirmed coverage. Continue physical
left/right identification and input checks, with Airlink injection still off.

### Physical left-trigger identification — test3

User held only the physical left Index trigger. A 4-second input/pose capture
at 07:09:54 received 36 source-1 input records: buttons=1, touches=1 and axis[1]=1
(full trigger). Source 1 also supplied 489 poses; HMD supplied 1,900.
No source-2 input or poses arrived. Its reported pose age was about 140 seconds;
do not infer the physical right controller is actively transmitting yet.
This identifies physical left as source 1 / WM0 in THIS session; discovery-order
mapping is still not a permanent identity guarantee across re-enumerations.
Next confirm release and identify the physical right trigger separately.

The raw input record reported battery=37 and connected=0 despite fresh left
poses/input. Native publication uses object->ison for that flag; investigate
the reliability of this field before presenting it as physical connection
status or forwarding it as authoritative. Do not conflate that flag with
the observed fresh data stream.
Artifacts: input-left-trigger-held-test3-20260911.json and
input-left-trigger-held-status-20260911.log.
Companion 12481 / Airlink 10234, mode 0, native USB=3 / adoptions=12.

### Physical right-trigger identification and radio-status candidate — test4

User released the left trigger and held only the physical right trigger.
The four-second capture at 07:11:20 received 43 source-2 input records, all with
buttons=1, touches=1 and axis[1]=1. The 18 source-1 records all had buttons=0,
touches=0 and axis[1]=0. This confirms physical right as source 2 / WM1, and
left-trigger release, in this session. Both streams carried poses too.
Battery fields were 37 (left) and 32 (right); both still reported connected=0.
Artifacts: input-right-trigger-held-test3-20260911.json and
input-right-trigger-held-status-20260911.log.

Source inspection found the cause of this particular false radio-state flag:
the native publisher copies SurviveObject.ison, but the Watchman RF dispatch
only cleared it on shutdown, never set it when live RF reports arrived.
The Airlink adapter parses the connected field but does not currently consult
it. Therefore this is NOT an established cause of Pimax EVO's searching status,
nor evidence that fixing it resolves rendering or end-to-end OpenXR input.

Staged companion 0.5.3-test4 (versionCode 11), NOT installed:

- Validate each RF frame's length envelope before decoding or setting ison.
- Set ison before the decoder invokes synchronous input callbacks.
- Preserve RF shutdown handling and clear ison during libusb device teardown.
- A true flag means last-reported radio state, not timeless connectivity;
  consumers must still enforce input/pose freshness on silent loss.
- No pose math, hand routing, Airlink adapter or global tracking route changed.

Ten deterministic tests passed in the isolated native test executable: the six
test3 USB teardown cases plus malformed RF rejection, live/off/live recovery,
independent second-frame validation and disconnect status clearing. The first
new test run crashed because its simulated USB interface lacked a backing
buffer; correcting the test fixture resolved it. This was the standalone test
process (13378), not the companion or Airlink. The driver and APK builds passed.
Artifact: companion-0.5.3-test4-radio-status.apk. The installed test3 companion
and Airlink remained 12481 and 10234 with mode 0; no adapter was attached.
Test4 still requires a supervised installation and live input capture.

Hand identity remains a separate follow-up: source_for_object currently uses
WM0/WM1 discovery order. libsurvive already derives KNUCKLES_L/KNUCKLES_R from
the controller model configuration; use that identity for both poses and inputs,
with tests for reversed receiver enumeration and unknown models, before treating
this session's physical left/right mapping as durable. The user has deferred
tracking-variation assessment pending confirmed optical coverage. HMD/controller
world registration and safe Pimax/OpenXR input integration remain unvalidated.

## Repository continuation — test5 hand identity and bounded positioning

All new changes are in `D:\Code\lighthouse-air-bridge`. Companion test5
(`0.5.3-test5`, versionCode 12) was built and installed on September 11. The
previous test3 APK is preserved under `test-artifacts/before-test5/`, and the
headset's saved calibration is backed up as `files/libsurvive-config.before-test5.json`.
The old reader acknowledged a graceful stop before replacement. Airlink stayed
in PID 10234; the new companion is PID 14187. Startup locked three saved stations.

The same model-subtype routing function now serves both poses and inputs.
Discovery order actually reversed on installation: left was WM1 with subtype 5
and right WM0 with subtype 4. After a subsequent physical sleep/wake, the same
controller serials appeared as left WM0/right WM1 and retained their physical
source 1/source 2 assignments. Native USB count returned to three, lifetime
adoptions rose from three to six, `poll=0`, and all three sources were fresh.
This is a bounded observed reconnection, not long-term sleep/wake validation.

The first four-second input capture contained no samples because the headset
had slept; it is not a reader or tracking quality result. The next awake capture
(`test5-awake-inputs.json`) had 504 left poses, 658 right poses, 1,901 HMD poses,
and input frames for both hands reporting connected=1. Batteries were 33 and
28 in the bridge stream. This validates the previously staged radio-state fix
on live data, not Pimax EVO battery display or complete OpenXR input handling.
No controlled stationary/noise claim is made from this capture.

Native verification passed on the headset in isolated executables:

- Ten USB lifecycle/radio fault-injection cases.
- Physical hand routing under reversed/repeated discovery, pending/unknown
  models, non-controller objects and null input.
- Existing tracking math and state tests, plus position-only byte preservation,
  missing/stale native state, lock contention, lease expiry, HMD passthrough and
  restoration of native handles only when the adapter had overridden them.

The initial new position test asserted exact floating-point zero after a
rotation and failed in the isolated test executable. Using numeric tolerance
for position while retaining byte-exact checks for every other field passed.
No companion or Airlink process was crashed by that test. Builds also exposed
missing test compile declarations (`stdlib.h`, Android platform define), which
are fixed in the repository's native test build script. Six desktop Python
tests passed for diagnostic preconditions, hook stacking refusal and cleanup
after an Airlink PID change, plus attachment receipt invalidation on restart,
reboot or a different adapter binary.

### Passthrough and first mode 15 window

Mode 15 replaces only controller position bytes in a usable original native
state, retaining HMD output, controller orientation, timestamps, motion fields
and inputs. It requires a short device-boottime lease and returns to mode 0 on
expiry. Missing mode files now default to 0. Passthrough no longer continuously
overwrites Pimax's live handle values with remembered handles. Mode 15 has no
handle override or synthetic controller state. The test is deliberately narrow;
independent Index state and stock-input isolation remain unresolved.

The diagnostic build was attached once in mode 0 after checking the known
Airlink APK version/hash. Since Airlink runs under the system UID, neither
shell nor companion `run-as` could read its maps. The diagnostic instead checks
the actual import slots in-process and refuses to overwrite an existing hook;
its ready log includes its loaded library filename. The user confirmed an
animated, responsive image after this attachment.

First position window: host UTC 15:16:31, device log 08:16:34–08:16:54 (the
device wall clock differs; lease timing uses uptime). It returned to mode 0,
Airlink PID 10234 unchanged. HMD registration completed at 08:16:35.270 with 487
samples and translation approximately (-0.530, -3.168, 0.012) m. This is a computed
transform only, not established physical alignment.

Both native controller slots were called about 12,786 times during the window,
but `applied=0` throughout. With stock controllers off, native connection was 1,
validity byte was 1, and each native timestamp stayed constant. Mode 15 requires
connection 2, so it passed those states through unchanged. Fresh filtered Index
poses existed throughout. This window does not validate controller positioning;
it demonstrates the missing native state prerequisite with stock controllers off.

Artifacts: `airlink-attach-20260911T151546.326491Z/` and
`airlink-position-20260911T151631.648045Z/` under `test-artifacts/`.
Next repeat with stationary stock controllers providing valid native states,
then compare Index position and rendering. Do not call that Index-only support.

The user subsequently confirmed the first window remained animated/responsive
and turned on the stock controllers, leaving them stationary. The next attempt
at 15:19:58 UTC did not activate mode 15: Android had rotated away the startup
acknowledgement, so the original log-only preflight refused to proceed. The
tool now persists a confirmed attachment receipt bound to endpoint, binary hash,
kernel boot ID, PID and process start tick. This session's receipt was recorded
from the retained successful attach log and continuously observed same process;
future attaches write it automatically after acknowledgement. Native maps are
still not readable. No reattachment/restart was required.

Second active window: `airlink-position-20260911T152141.767438Z/`. Native
controller connection was now 2 with advancing timestamps for both hands.
Registration completed at device 08:21:48.755 with 469 samples and translation
approximately (-0.490, -2.908, 0.911) m. The last one-second heartbeat recorded
8,891 left and 8,887 right position substitutions. The script then returned to
mode 0; Airlink 10234 and companion 14187 were unchanged, all three pose sources
fresh, native USB count three/adoptions six, stream drops zero. These are
confirmed position writes. The user confirmed rendering remained responsive,
but controller models stayed still or followed the stock controllers, in Pimax
Home streamed from the PC. Positioning therefore failed this visual test; the
observed stability is limited to this bounded position-only window.

Native disassembly verifies that `TrackerService::threadLoop` passes the returned
state to `UploadControlDof`, whose constructor consumes XYZ at the modified
offsets and whose serializer includes the position vector. A separate read-only
upload-constructor probe has been built and its exact forwarding test passed on
Android. See [AIRLINK-UPLOAD-BOUNDARY.md](AIRLINK-UPLOAD-BOUNDARY.md). Its initial
attach attempt did not proceed because the headset was asleep; the mode remained
0. Awaiting a fresh awake/streaming baseline before that probe is attached.

### Upload probe attached; headset went offline before position repeat

At host UTC 15:46:09, with the user's responsive Airlink baseline, the upload
probe was attached to the same Airlink PID 10234 in mode 0. Companion 14187 had
three native USB devices/adoptions nine, fresh poses, and zero stream drops.
`PimaxLHUpload` confirmed successful attachment and logged both constructor
inputs and encoded XYZ. The user then confirmed that the image remained
responsive. Later read-only log retrieval showed both hands still producing
upload records at about 38 seconds after probe activation; these were stock
positions because the position override was off.

At host UTC 15:46:58, the attempt to rearm upload logging failed at its first
preflight property read with `adb: device offline`. No rearm or new mode 15
window was started. The user then reported that the headset had turned off.
The mode was last confirmed as 0 before the disconnect; its current value could
not be read. The read-only constructor hook was loaded, so it cannot be excluded
as a contributor without further evidence. No cause has been established.

Artifacts: `airlink-probe-20260911T154609.459310Z/` and
`airlink-probe-20260911T154658.744200Z/`. The latter's before/after snapshots
contain empty strings because the original snapshot helper suppressed nonzero
ADB exits. The helper now preserves those failures as explicit error objects,
with a regression test. The saved log ends before the power-off and is not
evidence that no later crash occurred.

Testing is paused. After power/wake recovery, inspect boot ID/uptime, boot reason,
battery/power state and available crash/DropBox logs before attaching anything
again. Distinguish a full reboot from sleep, loss of Wi-Fi, or an Airlink-only
restart. If the original process survived, unload the diagnostic hooks with a
clean Airlink stop before establishing the next visual baseline.

### Power recovery and cold-boot faceplate initialization

At approximately host UTC 15:50–15:53, the recovered headset had kernel boot ID
`39a0f2ee-b8cd-478b-92cd-5c8fc4414a18`, different from the preceding session's
`390d0aaf-daa9-4b9b-b0ce-1ff575c93845`. Initial uptime was about 79 seconds;
Airlink was PID 3616 and the companion PID 4166. This establishes a full reboot,
so hooks in the old Airlink PID 10234 did not survive. Mode was 0. The user
confirmed the new Airlink image was animated and responsive.

The boot-reason properties reported `shutdown,userrequested`. The user thinks
the shutdown happened by itself and replaced the battery before turning the
headset back on. The reason label does not establish the initiating actor, and
the replacement battery's 99–100% charge, external charging and 27–27.2 C
temperature cannot establish the previous battery's condition. The available
crash buffer and DropBox were empty; `/sys/fs/pstore` and `/proc/last_kmsg` were
absent. There is no captured evidence establishing the shutdown cause or
excluding the loaded upload probe as a contributor.

The companion was running but had zero Lighthouse USB devices and zero poses.
Android USB enumeration contained only the eye tracker, so this was not merely
missing bridge permission. After announcing a deliberate stream interruption,
the recovery command set mode 0 and stopped Airlink; absence of its PID was
checked before sending the companion's cold-boot `prepare` command. By 15:54,
both Watchman receivers and the LHR device were open and adopted, native USB
count was three, `poll=0`, and HMD poses were fresh. Both Index controllers had
not yet sent poses and need waking. Airlink appeared under new PID 4576 after
preparation; process presence is not a reconnected/visual validation. No
diagnostic library was attached during these recovery checks.

Artifacts: `airlink-status-20260911T155242.713918Z/`,
`airlink-recover-20260911T155345.799749Z/` and
`airlink-status-20260911T155359.870948Z/` under `test-artifacts/`.

### Test5 restoration before the post-reboot position repeat

At 15:55 UTC the user confirmed responsive Airlink, awake Index controllers and
stationary stock controllers. Poses were fresh, but status lacked test5's model
identity field. Package Manager reported test3/versionCode 10, and the installed
APK hash matched the saved test3 backup exactly
(`64370f2d0b236f653ac4ac16c73cb04aa8caf028af8060db6711c2237d2d4928`).
Why the previously installed test5 was no longer present is not established;
do not treat test5 persistence across reboot as verified.

The reader acknowledged a graceful stop. Calibration was copied to
`files/libsurvive-config.before-test5-reinstall-20260911.json`, then the verified
repository test5 APK was installed with replacement (no data clear/uninstall):
SHA-256 `7af22fe16085806f3c00ab4c584a06d364f5e5274604feb5bd97c8120931008a`.
Package Manager then confirmed versionCode 12 / `0.5.3-test5`. Original and
backup calibration hashes matched after restart. Companion PID 4932 adopted
all three devices, with fresh poses and correct identities: left WM1 /
LHR-C0E1EE14 subtype 5, right WM0 / LHR-84F50445 subtype 4. Airlink remained
PID 4576. No global Lighthouse-route change was made during this reinstall.

At 15:56:27 the same verified position adapter was attached in mode 0, followed
by the separate read-only upload probe at 15:56:29. Native logs confirmed probe
activation and records for both hands. This is attachment/logging evidence,
not a visual stability or positioning result. The position window is awaiting
the user's post-attachment responsive-image confirmation.

Artifacts: `airlink-status-20260911T155510.033963Z/`,
`airlink-status-20260911T155607.232990Z/`,
`airlink-attach-20260911T155627.394779Z/` and
`airlink-probe-20260911T155629.824236Z/`.

### Upload-boundary position windows after recovery

The user confirmed the post-attachment image was responsive. A continuous host
log capture was started before rearming the read-only probe and beginning each
position window. This preserves the full diagnostic interval despite rapid
device log rotation; each host log reader was stopped when its window ended.

First window (`airlink-position-20260911T155742.829513Z/`, 20 seconds): both
native controller states had connection 2, valid byte 1 and advancing timestamps.
All three Lighthouse streams remained fresh, but the stationary registration
kept resetting, with alignment=0. The last heartbeat showed 11,261 calls per
hand and zero position substitutions. Mode returned to 0. The user confirmed
responsive rendering. This is not a position-upload acceptance test because no
replacement was made. Continuous log:
`airlink-upload-live-20260911T155741.156Z/upload-live.log`.

Second window (`airlink-position-20260911T155921.411908Z/`, 30 seconds): the user
was asked to hold their head/controllers still until registration was confirmed.
At device 08:59:24.142, registration completed with 483 samples and translation
(-0.596, -2.886, 0.382) m. The user was then prompted to move the Index controllers.
The final active heartbeat recorded 17,415 left / 17,407 right substitutions.
Upload records now show substituted positions and corresponding encoded XYZ,
not merely increments in the controller hook's counters. For example, the left
upload at 08:59:28.070 was (-0.4739, -2.3979, -0.0815), encoded as
(b795, c0cc, ad37). Both hands' upload positions varied during the movement
portion. After lease expiry, upload positions returned to approximately
(-0.1555, 1.3131, -0.9635) left and (-0.0050, 1.3115, -0.9491) right, and mode 0
was confirmed. Airlink PID 4576 and companion PID 4932 remained unchanged;
three native devices, fresh poses and zero stream drops were retained.

This verifies that replacement XYZ reaches the constructor's encoded-vector
boundary. It does not verify transmission, PC acceptance, visible Index motion,
or correct registration. The large difference in vertical coordinates is a
coordinate-space/registration concern, not a validated floor correction. The
user confirmed the second window remained responsive throughout, but the visible
models stayed with the stationary stock controllers. Thus the replacement
encoded values did not establish visible Index control. The remaining boundary
is downstream of the observed constructor: serialization/transmission, PC
acceptance, or another controller source taking precedence. A large vertical
offset also remains unresolved, but changing room calibration alone is not yet
justified as the explanation for unchanged visible models.

Next discriminating check: a small, bounded constant position offset relative
to the original native stock state (without Lighthouse registration), with
the same upload logging and untouched HMD/timestamps/inputs. If even that does
not move the PC model, trace the PC receive/runtime path instead of tuning the
Lighthouse room transform. This offset test is proposed, not implemented or run.
Continuous log: `airlink-upload-live-20260911T155919.703Z/upload-live.log`.

### Second shutdown after the dual in-process hooks

A native-only control mode was implemented to add exactly +0.25 m to the native
stock-controller Y field for a short lease. Unlike mode 15, it has no dependency
on the Lighthouse reader, HMD registration, room profile or pose mutex. Native
tests passed on the headset for byte-exact preservation outside Y, both handles,
non-cumulative output, rejection of missing/invalid native state, unchanged HMD,
no forced handles and lease expiry. The built-but-unexercised adapter is
`artifacts/native/libpimax_lighthouse_airlink_offset_test.so`, SHA-256
`9e010937300d189a26db332cd843b9a6014201fe4d35463bea9c27012030c752`.

After a deliberate Airlink restart, the user confirmed a responsive baseline in
new PID 6034. At device 09:08:21 the new position adapter attached in mode 0; at
09:08:23 the same read-only constructor probe attached and logged both native
stock states. The user then reported that the headset turned off before any
mode-16 lease was requested. Last confirmed mode was 0. ADB subsequently showed
the endpoint offline and could not reconnect. Therefore no offset was applied
and the control experiment was not run.

This is the second full-loss event after the position adapter and constructor
probe were both loaded in one Airlink process. The first event's shutdown reason
was `shutdown,userrequested`, without a retained crash. The repetition is enough
to classify this dual-hook configuration as unsafe for further live use even
though neither hook deliberately changes data in mode 0. Do not reattach either
headset-process diagnostic pending a different isolation strategy. The current
evidence does not identify which hook, their interaction, Airlink's attach-agent
mechanism, or an unrelated power condition caused the shutdown.

The subsequent boot materially narrows that uncertainty. It used new boot ID
`f76ec003-c8ee-4550-82c1-f4e43170c564`, and `ro.boot.bootreason`,
`sys.boot.reason` and the persistent history all reported `reboot,battery`.
This is direct evidence of a battery/power-path reboot, not an Airlink-process
crash reason. Current state after boot was 95–97% charge, healthy, no external
power and approximately 36.5 C; it cannot reveal the connection state or voltage
at the instant of loss.

DropBox retained a SIGSEGV from `com.pimax.vrguardian:Unity` at device 09:09:49,
in `libpxrcore.pi.so` `sxrSetPerformanceLevelsInternal` called from
`releaseResource`. Because it occurred during resource release immediately
before the battery reboot, it may be a shutdown cleanup failure and is not proof
that VR Guardian initiated the reboot. Airlink automatically restarted as PID
2832, the companion package was no longer installed, mode remained 0, and the old hooks could
not survive the new process/boot. The battery evidence means hook causality is
not established; the dual-hook path remains retired because it has no safety
margin and a standard desktop integration path is available.

The PC did not exhibit a matching application crash in the retained window.
Pimax Home initialized at 17:08:17 local time, created its swapchains, and at
17:08:30 detected both Pimax Crystal controllers using the Oculus Touch OpenXR
profile. The overlay continued writing FPS records through 17:08:49. Copies are
under `test-artifacts/shutdown-after-dual-hook-20260911T160823Z/`.

The desktop app has since been changed so Start no longer monitors Airlink or
attaches the retired agent. Its build no longer packages that agent. On a secure
Wi-Fi ADB connection it now detects a missing companion, reinstalls the bundled
APK, and restores a validated PC-side `libsurvive-config.json` backup when one is
available. It refreshes that backup after successful hardware startup. This
recovery path is built and covered by desktop tests but has not yet been
exercised against the rebooted headset.

The replacement Windows OpenXR layer was first built and tested as an explicit
layer. Pimax Home's bundled Khronos loader discovered it, negotiated it, created
an OpenXR instance through the chain, and destroyed that instance cleanly
without creating a session. Deterministic tests also cover the 768-byte seqlock snapshot,
freshness rejection, Z-up to Y-up conversion, HMD/controller rigid alignment,
native passthrough and the bounded constant-offset diagnostic. No persistent or
system-wide layer registration has been made. Later bounded live activation is
recorded below; the visible offset result is still pending.

## Third spontaneous full-loss event without bridge code loaded

After the headset hooks had been retired and the companion package was absent,
the user reported that the headset went dark without touching its battery or
power connection. It remained off until the user manually booted it. This rules
out a user-requested shutdown or battery reseat for this event.

The new boot ID is `0821921b-c858-4e89-8c93-6160d3061daf`. Android reports the
current reason only as `reboot`; the persistent reason history now starts with
`reboot,8`, followed by the prior `reboot,battery` and older records. Current
post-boot measurements were 72%, 3.807 V, battery health `good`, 40.2 C and no
external power. DropBox retained no system-server, system-app, data-app or
system tombstone crash for this boot. Airlink automatically started as a new PID
3607; the companion remained uninstalled. The old temporary agent file still
exists under `/data/local/tmp`, but a reboot/new Airlink process cannot load it
automatically and no attach command was issued.

This event substantially weakens the hypothesis that either bridge hook caused
the shutdown. The leading categories are now a battery/contact/power-path fault
or a Pimax firmware/platform shutdown that leaves no app crash record. The
headset hooks remain retired because the standard PC OpenXR route is safer, but
they should no longer be presented as the primary explanation for the power
losses.

Local binary strings in `PiOpenXR_64.dll` identify `action.cpp:841` calling
`pvr_getInputState` and controller pose code calling
`pvr_getTrackedDevicePoseState`. Pimax OpenXR is the active runtime, and Windows
supports standard API-layer discovery. The next implementation direction is a
desktop OpenXR layer that overrides application-facing controller action spaces
and action states from a separate shared-memory producer. This avoids ADB agent
attachment and modification of the headset's Airlink process. Inspect the next
boot reason before any further live test; leave Airlink closed initially.

## Windows OpenXR live activation

The first Pimax Home activation failures were caused by the API-layer manifest
using a bare DLL filename. Pimax Home consequently searched its installation
directory and the loader reported Win32 error 2. Both manifests now use paths
relative to the manifest file; explicit and implicit manifests are packaged in
separate directories to prevent duplicate explicit discovery. The real Pimax
loader harness verifies the exact loaded DLL path.

A bounded per-user implicit activation then loaded the layer into live Pimax
Home. It created two instances and seven action spaces without changing any
poses. Pimax's controller pose actions use null subaction paths but stable names:
left/right controller grip, aim and palm. The layer now maps all three spaces per
hand from those pose-action names, and a repeated passthrough run reported three
left and three right spaces. This is process/log evidence; the user has not yet
visually validated passthrough after that restart.

The first 25 cm offset window reported zero applications because it began before
active controller pose calls. Two direct-launch retries used Pimax Home workers
that Pimax closed when Airlink did not own the session. A subsequent
connection-driven attempt waited 180 seconds, but no Airlink-owned Pimax Home
process appeared. Every attempt removed the temporary registry value and
restored normal Pimax Home. The runner now follows all spawned workers and waits
for the first real offset/bridge application before beginning the visual timer.
No visible offset has been claimed.

Further activation tests established that the Airlink Home process is not a
child of the Pimax EVO UI. `PiPlayService.exe` launches `pi_server.exe`, and
`pi_server.exe` launches `PimaxHome-Win64-Shipping.exe -RenderOffScreen`.
Restarting EVO under explicit-layer environment variables therefore did not
propagate them to Home. Restarting the Pimax runtime under that temporary
environment successfully produced a new `PiPlayService`/`pi_server` pair, but
no Airlink Home process was launched during the 300-second operator connection
window, so the layer and offset were not exercised. The runner restored the
normal Pimax runtime, left EVO open, removed no persistent environment values,
and left no layer registry entry. The next attempt requires an explicit
disconnect/reconnect in EVO after the runner announces that the temporary
runtime is waiting.

The next coordinated attempt began from Airlink disconnected and restarted the
actual Pimax runtime under the temporary explicit-layer environment. Reopening
EVO allowed it to connect to that runtime. The Airlink-owned Home process loaded
the layer as PID 2072, created seven spaces, and reported three identified left
plus three identified right controller spaces. The runner held mode 0 until the
user confirmed that streamed Pimax Home was visible and animated. It then
enabled a bounded +25 cm Y offset, received a valid controller pose, and recorded
the first offset application. The user visually confirmed that both virtual
controller models moved upward. This validates application-facing controller
position interception in the PC OpenXR path. It does not yet validate Lighthouse
coordinates, controller orientation, input actions or headset pose replacement.
After 60 seconds the runner restored the normal Pimax runtime. No persistent
registry value or environment modification remained.

## Cold-start recovery on 2026-09-14

After the headset and PC had remained off over the weekend, authenticated USB
ADB was available as serial `bf18c368`, while the saved Wi-Fi endpoint was not
active. The headset still reported `ro.adb.secure=1` and
`persist.adb.tcp.port=5555`. Running the normal `adb tcpip 5555` transition over
USB restored the authenticated endpoint at `192.168.50.242:5555`; serial and
security checks matched the saved headset.

The companion package was absent. A first reinstall succeeded, but the headset
rebooted approximately 30 seconds later. The next Package Manager scan reported
the interrupted companion `base.apk` as invalid and deleted its code path. The
new boot ID was `73c6de62-94dc-466c-b540-82b8278c72c3`; both retained boot-reason
properties only reported `reboot`. This is another full device reboot, not an
ordinary companion-process failure.

With Android reporting AC power, the companion was reinstalled without starting
the Lighthouse hardware and remained parseable across a 40-second watch. The
faceplate route was then prepared once. All three devices were adopted with
their existing USB permissions: two Watchman receivers and `LHR-415F9872`. The
desktop packet stream connected and received more than 1,600 fresh HMD poses;
the Index controllers were off, so no controller poses were expected. This is a
transport/diagnostic pass, not a visual OpenXR test.

Immediately after the faceplate route switch, Android changed from AC-powered to
no external power. Battery telemetry fell from 38% at roughly 4.2 V to 33% at
3.41 V within minutes. The bridge was stopped, the desktop app was closed, and
no OpenXR layer or retired headset-process hook was enabled. Wi-Fi ADB remained
authenticated and the companion remained installed. Do not restart the
Lighthouse hardware until Android again reports stable external power; confirm
the charging cable/power adapter physically before continuing.

On the next manual headset boot, the saved endpoint initially answered ICMP but
port 5555 did not accept connections and no Android USB interface was visible to
Windows. Android mDNS later advertised `adb-bf18c368` at the unchanged endpoint
`192.168.50.242:5555`; reconnecting verified the expected serial, Crystal model,
RSA security and persistent port. The new boot ID was
`c9a03244-4ee1-40b0-b8a3-2ceb05bae9a1` and the companion package remained valid.

At 92% battery, a cold-boot faceplate preparation completed without another
reboot. Both Watchman receivers and the LHR device were adopted with permission
open, and the desktop packet channel connected. Pose counters remained zero
with the base stations/controllers not yet confirmed awake. The OpenXR layer was
not activated; this is a prepared transport baseline awaiting the user's
Airlink and tracking-hardware startup.

## No-power condition after repeated shutdowns on 2026-09-14

Two bounded Windows OpenXR bridge attempts followed. The first loaded the layer
but applied zero Lighthouse poses before timing out and restoring the normal
runtime. During the second runtime restart, Airlink lost Guardian and displayed
a black screen before the layer reached Pimax Home or applied any replacement.
The run was aborted and the normal Pimax runtime was restored. User and process
environment variables were empty and no per-user layer registration remained.

The headset then suffered repeated full power losses and eventually would not
power on with either removable battery. While it was in that state, Windows
enumerated no Pimax/Android ADB, Fastboot, Qualcomm QDLoader/EDL, unknown USB, or
other new USB interface. The saved Wi-Fi endpoint and ADB mDNS record were no
longer reachable. The desktop publisher was closed, ADB forwarding was absent,
and the OpenXR layer was disabled before the final no-power condition.

This evidence places the current failure below controller injection and the PC
OpenXR layer. The leading diagnosis is the Crystal battery-contact, charging, or
internal power path, with headset firmware/power-management failure secondary.
Do not attempt an unapproved firmware flash while the headset exposes no
recovery device. Resume bridge testing only after the headset can remain stable
in standalone Home with the companion stopped and no Airlink connection.

## Physical power repair and guarded route recovery on 2026-09-21

The user found that the short power cable routed through the headstrap was
shorting near the battery case and repaired that physical fault. After repair,
Windows enumerated the Crystal ADB and media interfaces normally with no device
problem code. Android reported AC power, good battery health, 95% charge, 4.082 V
and 26.0 C. This makes the cable fault the leading explanation for the earlier
full power losses and the abrupt loss of external-power telemetry; it does not
retroactively prove that every black-screen event had the same cause.

Code review also found an independent route-lifecycle defect: the cold-boot
path called Pimax `pmx_hw` transaction 14 as `enableLightHouse(true)`, while
Stop only released Android USB handles and never called the matching false
operation. The desktop text therefore overstated its recovery behavior.
Companion `0.5.4-test6` / versionCode 13 now persists a restore-required marker
before entering the vendor service, calls `enableLightHouse(false)` on explicit
Stop or teardown, retries a pending restoration before a later start, and keeps
the marker on an uncertain or rejected result. The desktop includes stopped
packages in its first post-install command and verifies the resulting status
file instead of assuming restoration.

The updated APK was installed over `0.5.3-test5`; the saved libsurvive
calibration SHA-256 remained
`dbf46bc8b3bc152dd0acccfcb2980eff191d25efbdb9b57fd5af3978b33a0a4c`.
Two bounded normalization calls returned `enableLighthouse(false)=true`, and
the stopped status recorded `Faceplate route: normal`. A subsequent cold-start
transport baseline deliberately prepared the route once, adopted both Watchman
receivers and `LHR-415F9872`, connected the desktop packet stream, and persisted
`restore-required=true`. Android continued to report AC power, good health, 94%
charge and 27.5 C afterward. No controller/HMD poses were present because the
tracking hardware and Airlink session were not yet active. The next live gate
remains the bounded Windows OpenXR Lighthouse controller-pose test; do not load
either retired in-headset hook.
