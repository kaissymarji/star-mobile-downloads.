# VolvoSuite v60.9.1 source contents

This package contains the active Windows launcher and monitor source, the ESP32-S3 DIY firmware source, the V200 P2 helper source, and non-Windows resources needed for the existing package self-test. It is derived from the frozen 2026-12-17 source archive (SHA-256 `ABDC0CB52F3CDA21604743BC9427247ECD774D2FA4331543E92263BB38746E5E`).

- `source/`: C# 5 Windows launcher, monitor, embedded ESP flasher, and host tests.
- `DIY/source/`: ESP-IDF firmware source and offline tests. The bundled firmware image remains the frozen image.
- `DIY/V200P2Host-source/`: GPL-3.0 J2534 helper source and offline tests.
- `DIY/firmware/`, `DIY/hardware/`, `DIY/print/`, and the DIY kit ZIP: carried-forward firmware image, wiring references, and printable hardware files.
- `build-release.ps1`: clean x86 Windows build, test, package self-test, and checksums.
- `LICENSE`, `THIRD_PARTY_NOTICES.md`, and `AUTHORIZED_USE_AND_SAFEGUARDS.md`: licensing and use terms.

The historical `tools/P1Reader/` tree and `installed-modules/` snapshots from the frozen archive are outside this public release source package. This ZIP does not contain prebuilt Windows executables, DLLs, or paid module binaries.
