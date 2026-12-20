# Volvo Suite V200 P2 direct helper

This 32-bit GPL-3.0 tool uses the installed Autel `VCIV200432.dll` J2534
driver on the V200's default high-speed CAN pins 6/14 at 500 kbit/s. It does
not replace the Autel driver. The tool is for an isolated P2 CEM bench harness.
In-car OBD2 dual-CAN operation is blocked because the V200 pins 3/11 mux
command has not been verified.

`build.ps1 -Test` builds with warnings as errors and runs fake-CAN tests. The
tool reports newline-delimited JSON. Hardware actions require a successful
`VolvoSuite.exe --authorize volvo_suite` check from the parent folder.

Supported commands:

- `--info` reads adapter information without CAN transmission.
- `--identify` sends a bounded P2 programming burst, reads a live nonzero
  `50 8E` part number, reports `part` and `cemType`, and exits programming mode.
- `--verify-stdin` reads a 12-digit BCD PIN from stdin, verifies paired
  `50 B9 00` acceptance twice in separate, same-part sessions, then exits.
  Put the PIN on stdin so it is absent from the process command line.
- `--exit` sends the `FF C8` wake sequence.
- `--status` reads the local legacy host checkpoint without opening hardware.

The part reply has no reliable CEM-L/H marker. Identify reports the confirmed
electronic part with `cemType: "CEM-P2"` and `profile: "P2_CEM_AUTO"` for
every valid nonzero part. Neither label gates direct identity or known-PIN
verification. The optional V200
timing-search code is retained for source provenance but disabled in this
release. Full P2 search uses the ESP32-S3 firmware and its live calibration.

Only one CEM-H part was previously identified with this J2534 path. Other
parts, the known-PIN direct path, and the OBD2 topology still need physical
validation before commercial claims. The fake-CAN tests check protocol flow,
same-session identity, and zero-part rejection; they cannot prove electrical
behavior.
