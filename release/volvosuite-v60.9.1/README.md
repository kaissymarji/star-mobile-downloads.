# VolvoSuite v60.9.1 Launcher and DIY Source

VolvoSuite is a local Windows host and ESP32-S3 / J2534 diagnostic and immobilizer-service toolkit for authorized ownership and repair workflows across Volvo P1, P2 (`CEM-L` / `CEM-H`), and P3 Central Electronic Modules (CEM).

## Release source and build

This source tree was staged from `VolvoSuite_Frozen_Complete_Source_20261217.zip` (SHA-256 `ABDC0CB52F3CDA21604743BC9427247ECD774D2FA4331543E92263BB38746E5E`). The Windows launcher source includes the one-time $50, 72-hour pass. Vehicle selection and live part checks use source-backed behavior. No prebuilt Windows executable or paid module binary is included in this source tree.

`build-release.ps1` compiles the Windows launcher, monitor, and V200 helper on a clean Windows runner, runs warnings-as-errors host and helper tests, checks the assembled package with `VolvoSuite.exe --self-test`, and produces SHA-256 hashes. The GitHub Actions workflow publishes assets only from the `volvosuite-v60.9.1` tag after those checks pass. The existing ESP firmware image and DIY resources are carried forward from the frozen archive; this release does not claim a newly compiled firmware image. The launcher discovers and verifies the bundled image when Flash / Update ESP32-S3 opens.

To build from this source on a Windows host with the .NET Framework x86 compiler:

```powershell
.\build-release.ps1 -OutputDirectory C:\path\to\new-empty-output-directory
```

The retained `Build-Windows-And-ESP.cmd` is the historical v60.7 combined firmware builder. It is not the v60.9.1 release build command.

## Historical firmware behavior carried forward

### v60.7: Universal Weak-B2 Top-K Plan

- A weak or noisy third ranked byte no longer discards its measured candidates and immediately creates a 100M/300M sweep.
- The firmware first searches the score-ordered Top-K three-byte prefixes (at most 3M candidates).
- If none verifies, it automatically deduplicates those branches to their two-byte parents and continues the exhaustive depth-two suffix search, preserving coverage for unfamiliar P2 CEMs.
- No PIN, electronic part number, or CEM-L/CEM-H unit is favored or allowlisted. Resume binding still includes module identity, part, session, profile, connection mode, and byte order.
- Every tentative match still requires two additional live CEM accepts before a PIN is reported.

After flashing, use **Reset / Start New P2** so the new fingerprint creates a fresh v60.7 rank plan instead of resuming a pre-fix depth-two checkpoint.

## Earlier v60.6 Ranking and Pacing Changes

1. **Eliminated False Depth-2 (`300,000,000`-Trial) Fallbacks Under Normal `7-10 us` CEM Jitter (`DIY/source/main/p2_search.cpp`)**:
   - Replaced small-`N` symmetric MAD truncation (which clipped the positive-shifted true candidate's upper Gaussian tail) with one-sided `+2.7x MAD` CEM timer-ISR spike rejection + symmetric soft Winsorization around the clean sweep mean.
   - Calibrated pairwise `SE(A - B) = sqrt(2) * SE` and Rényi top-2 extreme-order-statistic thresholds alongside a 20-block two-pass repeatability check (`>= 10/20` block wins, positive 20-block median, and `>= 3/10` wins + positive mean in each independently reversed pass) and doubled 3-finalist Round-6 `B2` certification samples (`24` Standard / `32` Robust, +11 s cost).
2. **Right-Sized Progressive `S4`/`R4` Schedules & Physics-Aware Single-Prefix Lock (`DIY/source/main/p2_search.h`, `p2_search.cpp`)**:
   - Front-loaded `Standard` (`P2-COMBINED-S4`: `120` profile samples, `{{100,3},{54,4},{26,5},{12,6},{6,8},{4,10},{3,24}}`) and `Robust` (`P2-COMBINED-R4`: `180` profile samples, `{{100,4},{56,5},{28,6},{14,8},{7,10},{4,14},{3,32}}`), enabled Round-1 early dominant skipping, added physics-aware `B1` parent locking when `B0[#1]` yields a dominant multi-pass `B1` step, and trimmed flat-noise decoy `B2` prefixes when a certified `B2` winner locks (`bruteTotal = 1,000,000` instead of `3,000,000`).
3. **Passive 4th-Byte (`B3`) Equal-Stuffing Timing Pre-Ordering (`DIY/source/main/p2_search.cpp`)**:
   - Runs a fast two-pass equal-stuffing `B3` timing sweep on `rankBeam[0]` and persists the 100-byte `B3` ranking inside `firstPassScores[0..99]` (`0xB35A0000 | bcd`) of the unchanged `620`-byte v6 FRAM checkpoint record, ordering the 100 outer `10,000`-suffix blocks in `BruteForce` without pruning any suffix.
4. **Calibrated `0 us` CAN-Only BruteForce, Wide-Gap `750 us` RMT Rank Tier, & Glitch-Resilient Pacing (`P2Pacing.h`, `p2_bench.*`, `P2SearchApp.cpp`, `main.cpp`)**:
   - Probes `0 us` back-to-back CAN-only BruteForce pacing (`~1,180-1,300/s`, `~12.8-14.1 min` max for 1M suffixes) after `350 us` passes, falling back cleanly `0 -> 350 -> 800 -> 2,500 us` only on real CAN faults.
   - Adds an intermediate `750 us` RMT idle + `50 us` spacing Rank tier (`~600/s`) for wide-gap (`420-670 us`) P2 CEMs, prevents permanent pacing downgrade on an isolated recovered RMT capture retry (requiring `>= 4` retries per 1,024-trial window or a real bus/validity fault), and increases `bruteSaveInterval` to `1,024` (`< 0.9 s` replay window).
   - Preserves 100% compatibility with v6 FRAM records (`620` / `1,520` bytes), schema `8` (`P2-COMBINED-S4` / `R4`), legacy schema `7` (`S3` / `R3`), C# DPAPI archives, and arbitrary nonzero P2 part numbers (zero hardcoded part numbers or PINs).
