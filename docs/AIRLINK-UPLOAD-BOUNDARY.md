# Upload boundary investigation

The mode 15 test changed thousands of controller positions with stock controllers
providing valid native states. The user confirmed the streamed Pimax Home image
remained responsive, but visible controllers stayed still or followed stock
controllers. This does not establish an alignment error, nor prove where the
replacement positions were lost.

## Verified local binary evidence

The installed APK was pulled into ignored `artifacts/inspection/` and checked:

- Pimax Airlink version: `1.0.0.08`.
- APK SHA-256: `adf2bc8a54e519378b2316617159744da3472dee72075ada78a24d11ee90d96b`.
- `libvrstreaming.so` SHA-256:
  `3a8a1cd466807872a2c45a390a70aacb6f39827d75e094dec842d8a3fb3d7633`.

ARM64 disassembly shows:

| Location | Meaning |
| --- | --- |
| `TrackerService::threadLoop`, `0x2de63c`, `0x2de79c` | Calls `sxrControllerGetState` through the hooked import for left and right. |
| `0x2de710`, `0x2de86c` | Passes the copied 208-byte state to `UploadControlDof` constructor. |
| `UploadControlDof` constructor, `0x29562c`–`0x295638` | Reads XYZ floats at state offsets `0x10`, `0x14`, `0x18`. |
| Constructor, `0x295670`–`0x29567c` | Reads world velocity at `0x90`, `0x94`, `0x98`. |
| `UploadControlDof::toArray`, `0x295a98`–`0x295ab4` | Appends the encoded position vector to the outgoing byte array. |

This verifies the position field is consumed on the upload path; it does not
prove the live constructor received our values or that the PC accepted them.
Do not infer the PC ignores position solely from the earlier visual result.

## Read-only constructor probe

`airlink_upload_probe.c` forwards the exact constructor arguments and calls the
original once. It logs input XYZ/velocity/timestamp and the resulting encoded
XYZ once per hand per second, for at most 60 seconds. It changes no controller
or HMD values. Hardcoded return offsets identify the two verified call sites.
The import hook remains a transparent forwarding wrapper after logging expires;
restart Airlink to unload it, as with the position adapter.

Build and use only with the verified binary above:

```powershell
.\scripts\build-airlink-upload-probe.ps1
python tools\airlink_position_test.py probe --endpoint 192.168.50.242:5555
```

First confirm passthrough is still responsive with the probe. Then run the same
bounded mode 15 position window while moving Index controllers and keeping stock
controllers stationary. Capture `PimaxLHUpload` alongside `PimaxLHAirlink` logs.
If positions change at the constructor and encoded-vector boundary but not in
the streamed scene, investigate serialization/PC acceptance next. If they do
not change, inspect the actual selected source/call site and registration output.
The independent probe is an observation point, not another pose replacement.

An isolated ARM64 test checks argument/pointer forwarding, exactly one original
call, unmodified input state and preserved constructor output. It does not
replace observing the real C++ caller or confirm rendering safety.

The Java decompiler also ran on the APK and reported 27 errors. Conclusions above
come from the native disassembly, not an assumption of complete Java recovery.
