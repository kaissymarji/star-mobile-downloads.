# ESP32-S3 DIY Source & Firmware Kit (v60.7)

- **Firmware Source (`source/`)**: GPL-3.0 ESP-IDF 5.x project supporting Volvo P1, P2 (`CEM-L` / `CEM-H`), and P3 CEM service workflows. v60.7 keeps the v60.6 timing/pacing work and replaces the premature weak-B2 depth-two rollback with a universal ordered Top-K-first plan plus automatic exhaustive fallback.
- **Bundled Firmware Binary (`firmware/`)**: freshly rebuilt from this source on Windows. App SHA-256: `1dea5eeb647240fcad10fc4abcdb88744ce904c5656bfaad6159267a1e687f4e`.
- The P2 plan has no part-number/PIN allowlist and works with any valid selected six-byte shuffle. A possible match is never reported until the live CEM accepts it twice more.
- Read `FLASHING.md`, root `VALIDATION.md`, `THIRD_PARTY_NOTICES.md`, and `AUTHORIZED_USE_AND_SAFEGUARDS.md` before building or flashing.
