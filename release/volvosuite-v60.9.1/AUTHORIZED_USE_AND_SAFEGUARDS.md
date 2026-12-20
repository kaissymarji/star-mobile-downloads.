# Authorized Vehicle Access & Distribution Safeguards

This software and firmware communicate with automotive Central Electronic Modules (CEM) for immobilizer PIN recovery and read-only configuration/EEPROM backup during lawful module replacement, cloning, or repair. Because immobilizer and security-access tooling is dual-use, technical and operational safeguards apply and must be strengthened further prior to wider distribution.

## 1. Authorized Use Policy

Use of VolvoSuite, its ESP32-S3 firmware, or its J2534/WinUSB helpers is strictly limited to:

1. **Legal Vehicle Owners** acting on vehicles and electronic control units they personally own; or
2. **Licensed Automotive Repair Technicians & Locksmiths** operating under a verifiable, signed customer repair order with documented proof of vehicle ownership and government-issued identification.

Unauthorized access to, tampering with, or extraction of security credentials from any vehicle without the legal owner's explicit consent is strictly prohibited and may violate criminal and civil laws.

## 2. Built-In Technical Safeguards in Firmware & Host Software

- **Direct Physical Bus & Power Control Required**: All operations require direct wired physical access to the CEM CAN bus (`500 kbit/s` HS-CAN bench harness or physical in-vehicle OBD-II port) and ignition/power cycling; no remote internet-triggered CAN actuation path exists.
- **Boot Auto-Resume Disabled & Same-Module Confirmation Enforced**:
  - Legacy NVS boot auto-resume (`p2_auto`) is permanently ignored at ESP32-S3 startup (`app_main`) so plugging in an interface can never automatically transmit programming frames onto a vehicle bus.
  - Resuming any P1, P2, or P3 checkpoint requires a fresh live electronic part-number or VIN read, matching `ID1` observation or physical-module label, session/profile fingerprint validation, and explicit operator `"confirm": true` / `"same_vin"` confirmation.
- **Physical Button & Encrypted BLE Controls**:
  - Sensitive wireless NimBLE GATT operations require both an encrypted, bonded BLE link (`secureBle`) and physical actuation/unlock of the hardware button (`buttonHeld` / `unlocked`).
  - Raw live PIN bytes (`liveHex`) are stripped from unauthenticated BLE GATT snapshots (`respond()` in `main.cpp`).
- **Non-Destructive Read-Only Memory Operations & Checked Bus Teardown**:
  - P1 9S12/9S12X RAM secondary bootloaders perform **read-only** EEPROM/Flash dumps with dual-read SHA-256 verification and never erase or write CEM flash/EEPROM.
  - Stop, fault, and completion paths enforce checked `FF C8` programming-mode exit and TWAI/RMT peripheral release so modules are not left stranded in bootloader state.
- **Local DPAPI Checkpoint Encryption & Redacted CLI Arguments**:
  - Windows checkpoint archives (`P1CheckpointArchive.cs`, `P2CheckpointArchive.cs`) are protected with Windows DPAPI, and `V200P2Host.exe --verify-stdin` reads known PINs via `stdin` rather than process command-line arguments.

## 3. Required Safeguards Before Wider or Commercial Distribution

Before distributing precompiled binaries outside a controlled engineering bench:

1. **Trusted OV/EV Authenticode Code Signing**: Sign `VolvoSuite.exe`, `tools\VolvoP2P3Monitor.exe`, and `tools\V200P2Host.exe` using a hardware-backed Organization Validation (OV) or Extended Validation (EV) Authenticode certificate with RFC-3161 timestamping (`Build-Windows-And-ESP.ps1 -RequireSignedBinaries`).
2. **Technician Credentialing & Audit Trail**: Gate commercial account entitlements (`SuiteAccess.cs`) on verified automotive business/locksmith credentials (e.g., NASTF VSP ID or jurisdictional equivalent) and require local repair-order / VIN / operator attestation logging prior to unlocking PIN-search or memory-read workflows.
3. **ESP32-S3 Secure Boot & Flash Encryption Evaluation**: When shipping pre-flashed hardware interfaces, evaluate ESP32-S3 NVS encryption so cached `pinsNvs` credentials on lost or shared diagnostic dongles cannot be extracted via raw flash dumps (while preserving GPL-3.0 user installation rights where required).
