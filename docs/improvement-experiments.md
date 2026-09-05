# Improvement experiments, 5–6 September 2026

The measured winner combines 80 MHz Quad flash/PSRAM with a mixed SRAM cache.
Hello fell from 19.325 to 12.354 seconds (36.1% less time, 1.56× throughput).
Every measured request retained its baseline PCM bytes. This is a speed result;
no fidelity improvement has been established.

## Device measurements

One connected ESP32-S3 DevKitC N8R2, CPU 240 MHz, ESP-IDF 6.0.2, USB serial
`/dev/cu.usbmodem2101`, MAC E4:B0:63:A9:70:A8. Each variant used one recorded
warmup, three Hello measurements, then one each of Marlon, Rural, and Why.
The Hello column is the median; other columns are individual observations.
Times are device end-to-end synthesis seconds, including initial cache loading.

| Configuration (flash / PSRAM MHz) | Hello | Marlon | Rural | Why |
| --- | ---: | ---: | ---: | ---: |
| 40 / 40, original cache | 19.325 | 20.914 | 20.354 | 14.725 |
| 80 / 40, original cache | 16.247 | 17.733 | 17.346 | 12.312 |
| 40 / 80, original cache | 17.919 | 19.195 | 18.276 | 13.905 |
| 80 / 80, original cache | 14.827 | 15.923 | 15.216 | 11.442 |
| 80 / 80, profiling only | 14.834 | 15.920 | 15.226 | 11.450 |
| 80 / 80, float cache + q8 tiling | 14.025 | 15.071 | 14.437 | 10.803 |
| 80 / 80, q8 tiling, no float cache | 16.360 | 17.564 | 16.722 | 12.641 |
| 80 / 80, resident q8 + 20,560 float bytes | 12.374 | 13.348 | 12.892 | 9.526 |
| 80 / 80, resident q8 + 14,416 float bytes | 12.463 | 13.454 | 12.991 | 9.583 |
| 80 / 80, selected cache, normal build | 12.354 | 13.315 | 12.862 | 9.491 |

All cache experiments except the final normal build enabled profiling. Its output
adds a small cost. The normal row uses the full acceptance suite’s Hello median
and one post-legacy-switch capture of each other phrase. The starting
40/40 image was the previous `ecc5e69` runtime; experimental builds used source
base `95daa9a`. Those commits differ only in recorded notes. Binary hashes and
configurations identify variants more precisely than their shared dirty tag.
Model hashes were checked for every request. All Hello captures retained
142 frames, 22,720 samples, and CRC32 2521995372. Marlon, Rural, and Why retained
CRCs 362014044, 277260592, and 2402074659 respectively. Four short phrases do not
establish timing or equality for every possible text.

## Why the cache changed

The original float cache occupied 154,960 bytes of the 163,840-byte arena.
Tiling q8 rows into its spare 8,880 bytes enabled the existing SIMD kernel and
saved about 5.4% beyond the faster clocks. However, the Hello profile still
copied 90.95 MB of weights per request, costing 4.012 seconds.

A larger tile obtained by dropping all float residency regressed to 16.360
seconds. That hypothesis is rejected. Per-layer savings per unique weight byte
instead favored the 14 frequently reused q8 matrices over most float matrices.
Keeping these resident needs 141,056 payload bytes plus 224 bytes of SIMD
prefetch guards. A 20,560-byte float prefix leaves a 2,000-byte reusable tile
for the two less frequently used conditioning matrices. The alternate 14,416
prefix leaves 8,144 tile bytes and was slightly slower.

The selected layout copied 9.86 MB in 0.426 seconds per profiled Hello. The
initial resident and float preloads are included in those figures. Earlier
nonresident profiles omit the initial float preload from per-layer copy fields,
while their end-to-end timings include it. No new heap allocation, model export,
quantization rule, sample rate, or synthesis workspace was introduced. The
shared synthesis mutex continues to protect the arena.

## Fidelity and unavailable experiments

A blind native-24-kHz versus controlled-16-kHz listening pack contains 12 pairs.
Each pair comes from one pinned Kokoro/af_heart draw, with the controlled arm
resampled 24→16→24 kHz and RMS matched. Both files are PCM16 mono at 24 kHz and
have equal duration. All 24 reopened files are finite, nonsilent, unclipped,
and pair RMS differs by less than 0.002%. No prompt exactly matches the inspected
10,237 training, 1,045 validation, or 37 previous listening entries. This exact
text check is not a claim that the teacher never encountered similar text.

Objective measurements confirm the intended bandwidth reduction, not listener
preference. The local listening index is
`runs/improvement-experiments-20260905/fidelity/LISTEN.md`; ratings remain pending.
The same folder preserves the generator, prompts, pinned provenance, objective
measurements, raw draws, answer key, and independent WAV verification.

The requested width-64/stronger-256 × low-rank/dense FARGAN factorial could not
run because four original checkpoint files are absent:

- `/private/tmp/direct-heart-native10237-w64-bound-20k-deployment/best.pt`
- `/private/tmp/direct-heart-native10237-w256-bound-20k-classifier-adapter-4k/best.pt`
- `/private/tmp/fargan-lowrank-recovery-unroll8-v1/lowrank-recovery.pt`
- `/private/tmp/opus-fargan-ceiling/dnn/models/fargan_sq1Ab_adv_50.pth`

Their expected hashes, where recorded, are in the local
`fidelity/RESOURCE_INVENTORY.json`. Restoring those artifacts or supplying their
current paths is the next step for that comparison. Only the current Quad-PSRAM
S3 was connected. An octal-PSRAM S3 or P4 benchmark requires the actual board.
Previously rejected int4, sparsity, replacement-model, and postfilter hypotheses
were not repeated.

## Validation and evidence

`python3 tools/validate.py` passed all fatal gates. Its unchanged LUT numerical
diagnostic still fails the original threshold under the earlier documented
perceptual override; this experiment does not convert that failure into a pass.
The new ASan/UBSan probe preserved every output float at both cache splits and
safely rejected an oversized resident layout. An independent same-family
review repeated these checks; the alternate provider was not authenticated.

The first baseline capture failed because undrained boot text joined the first
IDs line. Its raw trace remains preserved. The new benchmark driver records
and drains boot text before issuing requests; the existing capture validator
was unchanged. The first profiling build failed on a target printf type
mismatch and an unused helper; both were corrected without relaxing warnings.
The SDK activation helper also failed; `idf_tools.py export --format key-value`
provided the verified environment used for subsequent successful builds.

Raw captures, failed attempts, flashed binaries, configurations, source receipts,
logs, and checksums are retained locally under
`runs/improvement-experiments-20260905/`. They are not release build dependencies.
The reproducible board sweep is `tools/benchmark_hq.py`; host and device
acceptance commands are documented in `tools/README.md`. Global free-heap values
alone are observations. Phone HTTP busy/disconnect and HTTP/serial concurrency
remain separate, unverified acceptance work.

The complete heap-diagnostic suite passed: warmup, three Hello repeats, max96,
CRLF, and expected quote/backslash frame-limit rejection. Each measured request
returned to 620 internal bytes in three blocks and 48 PSRAM bytes in three blocks
owned by the serial worker. Warmup growth was 532 internal bytes/two blocks and
32 PSRAM bytes/two blocks. Minimum stack reserve was 20,616 bytes. This measures
retained serial-worker allocations, excluding HTTP-owned allocations and
transient peaks. Evidence: `heap-acceptance/`.

Normal firmware `cc39597` was restored with written-data verification. The
5,638,704-byte application has SHA-256
`2d8ad488bf3c18408447d32f851539c9e8d7ca25b91ff2095791fc698b2bfb76`.
Profiling and heap task tracking are disabled. The full HQ suite passed again,
with five measured Hello CRCs equal to the historical value. Median Hello was
12.354423 seconds and minimum stack reserve was 20,592 bytes. All eight legacy
validators passed. Subsequent Hello/Marlon/Rural/Why captures matched the
starting PCM byte for byte, checking the shared arena after legacy use.
Evidence: `normal-acceptance/`, `normal-legacy/`, and `normal-post-legacy/`.

The original checkout’s generated sdkconfig was backed up, then only its flash
and PSRAM clock selections were changed to 80 MHz. User-authored design,
tutorial, and pre-commit files remained byte-identical to the initial snapshot.
A fresh Mac GET to `/api/catalog` timed out after four seconds; no Wi-Fi,
routing, or VPN setting was changed. The board is idle on the normal winner.
