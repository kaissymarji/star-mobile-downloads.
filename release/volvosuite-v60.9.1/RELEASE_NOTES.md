Volvo Suite v60.9.1 fixes the ESP32-S3 update flow in the public Windows executable. The Flash / Update ESP32-S3 screen locates the bundled firmware automatically and verifies it before offering to flash. Users no longer need to find a firmware image on disk for the standard update. The flasher also verifies SHA-256 through .NET when `Get-FileHash` is unavailable in its PowerShell host. The firmware image itself and the vehicle protocols are unchanged.

This patch is rebuilt from the reviewed v60.9 source on a GitHub-hosted Windows runner. It retains the working P1, P2, and P3 tools, their module delivery, and the one-time $50 USD pass for 72 hours with unlimited VINs, subject to a confirmed V200 account and successful PayPal checkout. Existing paid access remains valid through its current end date.

Key programming, cloning, CCF writes, and service commands are not included without verified implementations. The early P2 CEM-B 28F400 512 KiB OBD read remains unverified; this release does not claim a complete dump from that module.

The Windows executable and source archive are accompanied by SHA256SUMS.txt. No Windows binary from the development PC is included in this release.
