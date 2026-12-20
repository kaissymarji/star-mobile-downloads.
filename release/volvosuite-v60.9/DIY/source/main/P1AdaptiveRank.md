# P1 adaptive rank diagnostic

This is a bounded, search-disabled experiment. It never sends a full PIN,
starts a suffix sweep, or reads/writes FRAM, NVS, or the PIN vault. The active
P1/P2/P3 search and checkpoint formats remain unchanged.

The previous known-PIN pilot used 100 matched pairs per candidate and obtained
true-B0 ranks 86 and 13 across two passes. Its within-candidate paired SD was
about 30 µs, so the standard error at 100 pairs was about 3 µs, while the
known-B0 effect measured only about 0.7–1.3 µs. The rank swing is consistent
with sampling noise. ACK-to-SOF and request-SOF-to-reply-SOF rankings agreed;
block-wide normalization cannot change an interleaved rank. The saved pilot
has no raw pair distribution, so trimming is not used as an assumed fix.

This worker uses 80 MHz ACK-to-reply-SOF timing, equal full-frame CAN stuffing,
and identical randomized filler. Each observation is an ABBA or BAAB crossover
of four requests. A and B each occur first and second once, cancelling a
first/second refractory effect and linear drift in their difference. The
control phase runs 128 same-byte crossovers (256 pairs) and reports both its
noise and the observed first/second order effect. A positive authorization
reply or any CAN/RMT capture fault ends the diagnostic without ranking.

Each pass independently samples the same survivors. A stage is published only
after both passes finish:

| Stage | Candidates | New pairs per candidate per pass | Next pooled survivors |
| --- | ---: | ---: | ---: |
| 1 | 100 (99 transmitted; 00 is the public reference) | 100 | 90 |
| 2 | 90 | 400 | 50 |
| 3 | 50 | 1,000 | 2 held-out finalists |

The paired mean is the primary score; each page reports the SD of ABBA duo
means and the exact sample count. Candidate order is reshuffled for every
block. Every score, including a pruned candidate's last score, remains in the
pages, with the active-candidate count and `retained` marker so unequal sample
counts cannot be mistaken for equivalent evidence. There is no V200-derived
1.9 µs effect parameter or fixed Gaussian likelihood. If the two final-pass
leaders differ, the result is `inconclusive`. If they agree, the worker runs
an independent 10,000-pair held-out comparison against the nearest pooled
rival. Its 95% interval is computed from 20 chronological 500-pair block
means. A positive interval reports `pairwise_rank_supported_only`; it never
authorizes a PIN sweep or proves the full 100-way ranking.

The hard maximum is 404,112 authorization requests and 55 minutes, including
the null control and possible holdout. `p1adaptstop` is bound to the nonzero
random `sessionId`. Identify, status, and pages echo the live electronic part,
selected six-byte order, optional operator `moduleId`, and session ID. The
worker rechecks the live part throughout the run and attempts `FF C8` on all
terminal paths before releasing CAN.

## Future production checkpoint namespace

The bounded diagnostic writes **zero** checkpoints. A production P1 4+2
worker would use a new P1-only journal magic/version in the 0x4100–0x4FFF
FRAM region's two 1,920-byte slots; the current P1S3 896-byte slots cannot
hold its 1,856-byte resume state. Keep P2's FRAM area beginning at 0x5000
untouched. A journal header must bind electronic part, operator physical-unit
ID, session ID, selected shuffle, algorithm/configuration fingerprint,
generation, payload length and CRC. Commit to the alternate slot only after
the full payload and checksum are written, then re-identify the same physical
module before resume. A module label is operator-supplied because an electronic
part number is not a unique physical-unit ID. No such journal is enabled by
this diagnostic image. An isolated versioned-envelope prototype lives under
`work/p1_adaptive_checkpoint_prototype`; its 1,898-byte envelope plus a
20-byte journal header would fit a 1,920-byte slot by just two bytes. The
actual adaptive production state size must be measured before integrating it.
