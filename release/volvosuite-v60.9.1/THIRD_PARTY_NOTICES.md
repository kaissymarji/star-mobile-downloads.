# Third-Party Licenses, Copyright Notices & Source Compliance

## 1. GPL-3.0 Firmware & Diagnostic Tool Components

The following standalone firmware images, helper executables, and Python diagnostic modules in this archive contain or derive from works licensed under the **GNU General Public License v3.0 (`GPL-3.0`)**:

1. **ESP32-S3 Firmware (`DIY/source/`, `DIY/firmware/*.bin`) — GPL-3.0-only / GPL-3.0**
   - Full license text: `LICENSE` and `DIY/source/LICENSE`.
   - Upstream derivations & copyright attributions preserved in source headers:
     - `p2_search.cpp` / `p2_search.h` and P1 timing-search foundations: derived from `volvo-cem-cracker` (`p2_teensy_no_dump.ino` / `p1_teensy.ino`), Copyright (C) 2020–2021 Vitaly Mayatskikh, 2020 Christian Molson, 2020 Mark Dapoz.
     - P1 9S12 / 9S12X read-only secondary bootloader payloads (`P1RamLoaderData.h`): derived from `VolvoSBLUploaderTool` (`SBL_HC12_CAN4_1400.hex` and `SBL_HC12S9X_CAN4_1400.hex`), licensed under GPL-3.0 (`tools/P1Reader/work/VolvoSBLUploaderTool/LICENSE`).
2. **J2534 P2 Bench Helper (`DIY/V200P2Host-source/`, `tools/V200P2Host.exe`) — GPL-3.0**
   - Full license text: `DIY/V200P2Host-source/LICENSE`.
   - Communicates via standard SAE J2534-1 `PassThru*` DLL calls and newline-delimited JSON over standard input/output.
3. **P1 J2534 & WinUSB Reader (`tools/P1Reader/`) — GPL-3.0**
   - Full license text: `tools/P1Reader/LICENSE-GPL-3.0.txt` and `tools/P1Reader/work/VolvoSBLUploaderTool/LICENSE`.

### Mandatory GPL-3.0 Redistribution Requirements
Before distributing any precompiled ESP32-S3 firmware `.bin`, `V200P2Host.exe`, or `P1Reader` bundle to third parties, you **must** accompany the binaries with (or provide a compliant written offer for) the **Complete Corresponding Source** (`DIY/source/`, `DIY/V200P2Host-source/`, `tools/P1Reader/`, and build scripts `Build-Windows-And-ESP.ps1`), preserve all copyright and `SPDX-License-Identifier` headers intact, and refrain from imposing further restrictions on recipients' rights under GPL-3.0 Sections 6 and 7. Note that `VolvoSuite.exe` and `tools/VolvoP2P3Monitor.exe` (`source/`) interact with the GPL-3.0 firmware and CLI helpers strictly as separate processes over documented USB-serial JSON lines and CLI pipes; if distributed together as an aggregate or combined work, consult legal counsel to verify GPL-3.0 compliance across all packaged executables and scripts.

## 2. Permissive & Runtime Third-Party Dependencies

- **Espressif ESP-IDF v5.x, Apache NimBLE, and mbedTLS** (linked when compiling `DIY/source/`): Licensed under the **Apache License 2.0**. Note: Apache-2.0 is compatible with **GPL-3.0** (not GPL-2.0-only).
- **Embedded 32-bit CPython Runtime (`tools/P1Reader/work/python32/`)**:
  - **Python Software Foundation License v2** (`tools/P1Reader/work/python32/LICENSE.txt`).
  - **OpenSSL 3.x (`libcrypto-3.dll`, `libssl-3.dll`)**: **Apache License 2.0**.
  - **libffi (`libffi-8.dll`)**: **MIT License**.
  - **libtommath (`libtommath.dll`)**: **Unlicense / Public Domain**.
  - **SQLite (`sqlite3.dll`)**: **Public Domain**.
  - **Microsoft Visual C++ Runtime (`vcruntime140.dll`)**: Redistributable subject to Microsoft Visual Studio Redistributable license terms; verify redistribution rights under your licensed Visual Studio / Windows SDK installation before commercial bundling.
- **Espressif `esptool` (`5.7.0`, fetched on demand by `EspFlash.ps1` into `%LocalAppData%\VolvoSuite\esptool-venv`)**: Licensed under **GPL-2.0-or-later**; invoked exclusively as a separate command-line process and not bundled or linked inside `VolvoSuite.exe`.
- **Autel J2534 Pass-Thru Driver (`VCIV200432.dll`)**: Not bundled in this archive; must be installed separately by licensed owners of the hardware interface.

## 3. Trademark & Non-Affiliation Disclaimer

"Volvo" is a registered trademark of Volvo Trademark Holding AB. This independent diagnostic and repair project is **not** affiliated with, endorsed by, sponsored by, or certified by Volvo Car Corporation, AB Volvo, or Autel Intelligent Technology Corp. All product, controller, and part designations are used strictly for technical interoperability and lawful vehicle repair identification.
