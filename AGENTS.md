# Project working directory

This repository is the canonical workspace for Lighthouse Air Bridge. Make all
desktop, companion, native adapter, tool, test and documentation changes here.
Do not edit historical copies in the Pimax install directory or old bundles.

Keep generated builds and live captures under the ignored `artifacts/` and
`test-artifacts/` directories. Keep Graphify scope to `src`, `headset`, `tests`,
`tools`, `scripts`, and `docs`; exclude `third_party` unless the user changes it.

Before live headset changes, read the latest stability notes and the applicable
test guide. Distinguish built, installed, exercised, and visually validated.
Preserve saved base-station calibration, USB permissions and authenticated ADB.
Do not mark a visual test passed from a process ID or log message alone.

The position diagnostic uses a separate explicit adapter build path. Do not
silently replace historical packaged native binaries with an unvalidated test.
