# ESP32-S3 Flashing Guide (v60.7)

> The bundled v60.7 app was rebuilt from `DIY\source` with ESP-IDF 5.5.6. Run `..\Build-Windows-And-ESP.cmd` to reproduce it and resync its SHA-256 into `DIY\SHA256SUMS.txt` and `VolvoSuite.exe`.

1. Stop any active search or memory read. Turn CEM power off and disconnect ESP CANH/CANL; leave ESP USB and external I2C FRAM powered.
2. In `VolvoSuite.exe`, choose **Flash / Update ESP32**. The dialog verifies the firmware package against `DIY/SHA256SUMS.txt` before opening the COM port. Close any monitor holding the selected COM port.
3. From the package root, you can verify package hashes and prepare the isolated `esptool 5.7.0` environment without opening the serial port:

```powershell
powershell -ExecutionPolicy Bypass -File .\EspFlash.ps1 -Port COM14 -Mode AppOnly -VerifyPackageOnly
powershell -ExecutionPolicy Bypass -File .\EspFlash.ps1 -Port COM14 -Mode AppOnly -PrepareToolOnly
```

4. After confirming the bench is isolated, flash only the application partition at `0x10000`:

```powershell
powershell -ExecutionPolicy Bypass -File .\EspFlash.ps1 -Port COM14 -Mode AppOnly
```

The flasher requires two idle status replies, backs up the partition table, previous app (twice), and NVS under `%LocalAppData%\VolvoSuite\flash-backups\`, writes only at `0x10000`, and verifies the full readback SHA-256. App-only flashing preserves NVS and external FRAM. After flashing v60.7, click **Reset / Start New P2** so the new plan fingerprint starts a fresh ranking session instead of resuming a pre-fix checkpoint.
