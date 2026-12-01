# OpenXR desktop layer

This is a test-only Windows OpenXR API layer. Its first diagnostic adds a
configured vertical offset to action-space locations while preserving the
runtime result and all non-position fields. It can be loaded explicitly by a
harness or through the test runner's bounded per-user implicit registration; no
persistent registration is installed.

The offset environment variable is
`PIMAX_LIGHTHOUSE_OPENXR_TEST_OFFSET_Y_CM`; values outside +/-100 cm, malformed
values and absent values mean passthrough. The layer reads the versioned bridge
snapshot for optional controller pose substitution and identifies Pimax Home's
named left/right grip, aim and palm spaces even though Pimax supplies null
subaction paths. The reader checks version, size, connection, validity and
freshness; malformed or stale data is rejected.

Build and run deterministic tests with:

```powershell
.\scripts\build-openxr-layer.ps1
```

To additionally verify that the installed OpenXR loader discovers, loads and
chains through the explicit layer without creating a session, pass the loader
DLL path:

```powershell
.\scripts\build-openxr-layer.ps1 -LoaderPath 'C:\path\to\openxr_loader.dll'
```

Use `scripts/run-openxr-pimax-home-test.ps1` for supervised Pimax Home tests. It
restores the previous registry state on every exit path. Do not register the
implicit manifest manually.

For Airlink, pass `-RestartPimaxRuntime -WaitForOperator`. Pimax Home is launched
by `pi_server.exe`, not the EVO UI, so the explicit environment must originate
from the Pimax runtime. The operator gate holds passthrough until the streamed
scene is visibly ready. The bounded +25 cm test has been visually validated on
both controller models.
