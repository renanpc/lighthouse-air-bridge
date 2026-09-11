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
