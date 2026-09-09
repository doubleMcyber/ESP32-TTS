# Engineering decisions

## 2026-08-26: offline browser transport

Two blind read-only architecture reviews agreed that the first HTTP path should
stream a WAV header and PCM16 blocks directly from sanoTTS's existing callback.
Both rejected an initial ring buffer because synthesis is synchronous and has
only one producer and one consumer. Both reserved one complete PSRAM PCM16 WAV
buffer as the first fallback if two physical browser attempts show chunk
truncation or disconnect failures.

The reviews also agreed on an AP-only netif, disabled Wi-Fi NVS, RAM-backed
Wi-Fi configuration, one synthesis mutex shared with serial, and a separate
post-run metrics endpoint. Minor differences were AP channel 1 versus 6 and a
standalone status endpoint versus catalog metadata. Channel 6 was selected;
build/model status is returned with the phrase catalog to keep the API smaller.

Pivot triggers are: two real-browser chunk failures, HTTP stack watermark below
1.5 KiB, Wi-Fi allocation failure, a phrase that aborts the exact 160 KiB host
arena, or any serial PCM contract regression.

## 2026-08-26: unattended network boundary

Codex requires the Mac's normal internet connection and cannot remain usable
while the Mac is joined only to the ESP32 SoftAP. The Mac must not be switched
to `ESP32-Neural-TTS`, nor may routes or network settings be changed, while the
computer is unattended. Development continues through local builds, host
tests, and USB serial. Final browser acceptance will use the user's phone or
another device with an independent uplink.

## 2026-08-26: decoder arena lifetime reuse

Profiling showed phrase-dependent fallback rather than an order-dependent
slowdown. At 120 or more frames, simultaneously resident tile and head weights
prevented the 24 KiB `pw0` block from entering internal SRAM. Decoder tile time
then rose from 0.30 seconds to 1.25--2.00 seconds.

Tile buffers/weights and head weights have disjoint lifetimes. Resetting the
arena to the persistent decoder mark between those phases preserves SIMD
residency in both. PCM remained bit-identical. The 184-frame phrase improved
from 1.290x to 0.412x real time and arena peak fell from 161,552 to 143,248
bytes. A separate PSRAM-first Wi-Fi/LwIP experiment was rejected: ESP-IDF also
forced static TX buffers, reducing internal free heap from 49,011 to 31,599
bytes; the setting was reverted and the board was reflashed.

## Assumption 2026-08-26/dynamic-text

Ambiguous: the stored IDs appear to come from Piper's eSpeak-ng 1.52.0.1 data,
while sanoTTS ships an ESP32 port pinned to eSpeak-ng 1.52.0 and documents about
2.7% phoneme-ID drift.

Chose: integrate sanoTTS commit `27c912252befc9230ddbba43f49f7b3374bc0436`
with eSpeak-ng commit `4870adfa25b1a32b4361592f1be8a40337c58d6c`,
preserving the fixed phrase table as the regression contract.

Because: this is the only upstream-defined, reproducible ESP32 frontend and the
user authorized the most defensible implementation. Drift will be measured and
rejected if it harms the existing physical or stability contracts.

Reversal: localized to the vendored frontend/data and mapping component; the
neural runtime and stored phrase fallback remain independent.

## 2026-08-27: bounded dynamic text implementation

The pinned desktop eSpeak-ng frontend reproduced all eight stored Piper ID
arrays exactly. The ESP32 port therefore uses the same 157-entry Kristin map,
with a 96-byte printable-ASCII request limit, an 80-ID frontend limit, and a
184-frame neural ceiling checked before acoustic allocation.

HTTP synthesis now buffers at most 94,252 WAV bytes in PSRAM and sends an
actual-length PCM16 response. Four completed metric records prevent the two AP
clients from racing the follow-up metrics request, and request-body receive
timeouts are bounded.

The linked eSpeak archive contributes 61,886 bytes of BSS. An archive-scoped
ESP-IDF linker fragment places that state in PSRAM; the 163,840-byte neural
arena remains in internal RAM. The final clean configuration uses a 10,240-byte
main stack and a 48 KiB PSRAM synthesis-worker stack.

Host inference passed for an unfamiliar word, a personal name, numbers,
punctuation, quotes, and a single character. The 96-byte stress sentence
expanded to 241 IDs and is expected to fail at the 80-ID boundary. Physical
SPIFFS/G2P, repeated-request memory, cold-boot, browser, and audio validation
remain pending because no ESP32 USB serial device was attached.

## 2026-08-27: pronunciation and model-quality triage

The corrected `en` frontend emits both rhotics in `rural`; the remaining weak
second `r` is therefore decoder/model rendering, not a missing phoneme ID.
Default eSpeak pronounced `Marlon` without a rhotic. A word-level `en_extra`
dictionary entry now produces `/mɑːɹlɒn/` without hardcoding any sentence.
The resulting 73-ID “Marlon bought 12 blue apples.” request predicts exactly
184 frames and passes the current ceiling; the other eight parity probes are
unchanged.

Desktop A/B artifacts under `runs/model-ab-20260827/` compare the current
745k q8 voice, the upstream 1.40M float Kristin voice, rhotic variants, and the
995k float Trellis research voice. WAV structure and SHA-256 hashes are recorded
in `manifest.json`; perceived quality still requires human listening.

A direct full-Kristin port is rejected for this board. At the 184-frame limit,
its four-lane time-domain decoder needs about 18.1 MB of float activation arena,
versus 2 MB total PSRAM. Even int8 activations would need about 4.5 MB. It would
require a stateful streaming decoder rewrite, not model-file compression alone.
Do not begin that port unless the desktop A/B first proves a material quality
gain. If it does, prefer a same-geometry iSTFT student or a supported upstream
q8 model; evaluate Trellis only if its listening sample wins clearly.

Requested external ideation was attempted but unavailable: Claude returned an
authentication 403, and Gemini rejected the installed client/account tier. No
recommendations are attributed to either model.

## 2026-08-27: full-Kristin compression prototype

Human listening selected full 1.40M Kristin over both the current 745k voice
and Trellis; the second rhotic in `rural` is audible in full Kristin. Trellis is
therefore dropped from the implementation track.

Upstream includes a generic PiperLite W8/A12 decoder runtime but omits its
referenced exporter and calibrated voice blobs. A desktop-only reconstruction
under `runs/model-ab-20260827/q8-prototype/` quantizes the 4,003,988-byte float
Kristin decoder to 999,480 bytes of weights plus 12,468 bytes of metadata.
Calibration used all 128 upstream `en_US-eval128` rows (67,525 latent frames).
All 13 previously unseen diverse holdout rows within the device's 96-byte input
contract passed the upstream 0.99 waveform-correlation gate: mean 0.999646719,
worst 0.999549044. Marlon and rural measured 0.999591998 and 0.999744089.

Finite-context probing also established that an 8-frame core with 11 latent
frames of context on each side reproduces the whole float decoder bit-for-bit.
The current q8 implementation still allocates 13.68 MB for the 183-frame Marlon
utterance, so these blobs are not firmware-ready. The next tranche requires an
overlap/crop decoder plus scratch-lifetime reuse (or a stateful equivalent),
with the q8 listening sample as the acceptance gate before integration.

## 2026-08-28: full-Kristin bounded decoder result

Human listening found the reconstructed W8/A12 sample indistinguishable from
the selected full-float Kristin sample. A compact residual accumulator retained
all 13 holdout passes (mean correlation 0.999644394, worst 0.999548181) while
reducing an exact 5-core/11-context chunk arena to 1,354,816 bytes. Keeping the
full latent in int16 reduced the complete 184-frame workspace to 1,463,807
bytes. The portable host gate reproduces whole-decoder output bit-for-bit for
all 46,848 Marlon samples and rejects a one-frame-too-small limit.

The firmware image builds at 4,379,680 bytes and the protected stored-phrase
USB capture still correlates 0.999999983961 with its golden after integration
(`runs/20260827T195407.006665Z`). The first hardware full-Kristin request is a
null usability result, preserved at `runs/20260827T195655.568161Z`: it entered
the decoder successfully but did not finish within the bounded capture. The
repeated backtraces decode to the non-panic task watchdog interrupting scalar
Conv1d/ConvTranspose1d loops, not an illegal access or reset. Exact overlap
requires 37 flash-fed scalar decoder chunks for the 183-frame phrase.

Therefore the full-Kristin path remains available only through the `K <nonce>`
USB research command; HTTP text keeps the verified 745k fallback. Promotion is
blocked on cooperative scheduling plus decoder acceleration. The next measured
change should parallelize output-channel rows with two independent row buffers;
if that is still far above interactive latency, pivot to a stateful/tiled decode
that computes each layer once rather than relaxing the accepted quality gate.
The fallback-restored final flash re-passed the same golden correlation with
no heap drift at `runs/20260827T201020.232101Z` (RTF 0.454149).

## 2026-08-28: dual-core full-Kristin rejection

Output-channel row parallelism with independent per-core int32 scratch retained
bit-exact host output for all 46,848 samples. It raised the bounded workspace
from 1,463,807 to 1,491,455 bytes, leaving about 105 KiB above the measured
1,597,108-byte free-PSRAM floor.

The hardware request still failed to complete within the fixed 600-second
capture, so its RTF is worse than 282 for the 2.124-second phrase. Evidence is
preserved at `runs/20260827T201946.100055Z`; the partial serial log contains
task-watchdog backtraces in `q16_convtr1d_row`, not a panic or illegal access.
The board was hard-reset without reflashing, and the protected fallback then
passed again at `runs/20260827T203035.194786Z`: golden correlation
0.999999983961, RTF 0.452270, and no internal-heap or PSRAM drift.

This closes row-level scalar optimization after two failed implementations.
The 183-frame full-Kristin decoder costs about 2.37 billion MACs even without
overlap recomputation; exact stateful tiling alone cannot meet the RTF 0.60
ceiling. Keep the full model research-only. The next quality track is a newly
distilled, Kristin-targeted iSTFT decoder compatible with the existing SIMD
runtime and its roughly 45 MMAC per second-of-audio compute envelope.

## 2026-08-28: direct Kokoro Heart student decision

The Kristin-latent-to-Heart adapter is rejected. Despite lower feature error,
it retained only about half the target variance and 23% of frame-delta energy;
the user found it markedly more robotic and heard `bought` as `bore`. Native
Kokoro Heart through the unchanged official C FARGAN remains the quality
ceiling.

Two blind architecture reviews agreed that the first direct-student experiment
must use Kokoro-native IDs, native integer 25 ms durations, unwarped 10 ms
FARGAN features, oracle-duration acoustic training, and official-C listening.
They disagreed on initial scale: one proposed roughly 0.3/0.9M-parameter cells
and 728/2,048 rows; the other proposed 1.7/12M-parameter cells and 750/all-8k
rows. The controlled resolution is nested: an 83,900-parameter eight-row smoke
test, then width 96 versus width 256 on the same 750 rows, then the winning
capacity on the full pinned corpus. A training-only critic is deferred unless
the wider reconstruction model still fails variance and delta-energy gates.

This native-token phase establishes the acoustic/duration ceiling only. Mapping
the deployable eSpeak/Piper IDs is a later risk probe so frontend alignment
noise cannot invalidate the acoustic experiment. The intended independent
Claude review was unavailable because its OAuth session had expired; both
completed reviews were from available GPT-family lanes, reducing lineage
independence but not changing their shared representation conclusion.

## 2026-08-28: acoustic stop and vocoder pivot

The locked length router is rejected by the six-phrase unseen blind test. The
old full-corpus acoustic expert matched or beat exact FARGAN in all six cases,
whereas the hybrid never won; the router selected the losing hybrid in two of
the three long cases. Across the four earlier diagnostic phrases and these six,
the old expert matched exact FARGAN in 9 of 10 listener comparisons. The lone
clear loss was `rural`. Preserve the old expert and stop optimizing the feature
metric that preferred the hybrid.

Two further blind architecture reviews disagreed on the next waveform step.
One proposed a roughly 2k-parameter causal residual postfilter; the other
proposed adapting the stock speaker-independent FARGAN and then distilling its
speaker-specific result. Direct layer accounting resolves the disagreement:
stock FARGAN has 817,525 parameters and costs about 305 MMAC per output second,
so a postfilter on exact FARGAN would still sit on an undeployable base. The
controlled path is therefore speaker-specific FARGAN adaptation as a desktop
ceiling only, followed—only after a blind listening win—by a same-topology
micro-FARGAN experiment estimated at roughly 133k parameters and 32 MMAC/s.
Those micro-model figures are estimates, not device measurements.

The archived native NPZ records contain features and waveform hashes but not
waveforms. Regenerating the same pinned Kokoro 0.9.4 Heart sentence twice on
MPS produced different PCM and feature hashes. On a 750-record training draw
and disjoint 100-record validation draw, regenerated features remained close
to the archive (mean correlation 0.999678 on both; worst 0.999470), but no PCM
or feature hash repeated exactly. The adaptation corpus is therefore a newly
hashed, internally coherent teacher draw: PCM and its FARGAN features are
regenerated together and cached. It must not be described as reproducing the
archived waveform draw.

The first 750-record adaptation run is a null result. With the checkpoint's
soft-quant hooks active on MPS at learning rate 2e-5, step 1 was finite but all
22 trainable signal-path tensors were non-finite by the step-100 evaluation;
the frozen conditioner remained finite. The run was stopped. Target batches
retained healthy global energy, including the lowest-energy batch in the first
100-step permutation, so no evidence supports blaming an all-silence loss
denominator. The single allowed correction disables in-forward soft-quant
mutation during adaptation, lowers the rate to 4e-6, and adds per-step finite
loss and gradient aborts. A second instability ends this remedy.

The correction also failed and closes stock-FARGAN adaptation. With soft-quant
disabled and the learning rate reduced to 4e-6, validation remained finite
after step 1 but the signal network produced non-finite gradients at step 2.
The fail-fast check stopped before corrupting another checkpoint. Do not try a
third learning rate, loss variant, or CPU rerun: the autoregressive adaptation
code is not a practical training route on this machine. Revisit the MCU-shaped
iSTFT/subband decoder evidence instead of treating stock FARGAN as the model to
compress.

Two independent follow-up architecture reviews converged on an explicit
pitch-synchronous harmonic-plus-noise source rather than a third unconstrained
iSTFT regression. This diagnosis is also consistent with Kokoro's native
iSTFTNet, which injects a continuous-F0 sine source with eight overtones. The
first gate is deliberately an oracle representation test: fit low-rate
harmonic and residual-band controls from paired Heart PCM, render from a
continuous phase accumulator and fixed noise, then blind-compare native Heart,
exact FARGAN, and the oracle. No predictor is trained unless the representation
itself clears listening. The deterministic core-four pack is under
`runs/model-direct-20260828-kokoro-heart/listening/harmonic-oracle-core4-blind/`;
listener results are pending.

The oracle failed catastrophically in all three heard core items; the listener
stopped rather than continue. It discarded Kokoro's learned excitation shaping
and phase/magnitude synthesis and replaced the residual with coarse
random-phase bands. Stop this representation permanently—there is no student
run or second renderer attempt to justify.

The verified native decoder has 53,276,190 checkpoint parameters: about 5.65M
in its encoder, 27.92M in its decode blocks, and 19.67M in the waveform
generator. Direct quantization cannot fit the board. The next ceiling is staged
native-decoder distillation: capture Kokoro's exact pre-generator 512-channel
latent and the paired excitation, then train a narrow source-conditioned
iSTFT generator against native Heart. Only after that generator wins listening
should a low-rate latent bottleneck and direct acoustic predictor be added.
This preserves rich native state and learned excitation, unlike both the
failed 20-feature oracle and the earlier unconstrained Kristin-latent FSD.

## 2026-08-29: native phase-head student rejection

The native-boundary capture itself passed: 750 train and 100 disjoint
validation records replay Kokoro's captured generator input exactly. Their
metadata SHA-256 values are respectively
`1756dd2a0f233a9cb2bf5f2273995b26926da105f5208420b34c9f8c47645eec`
and `2603221cd36cde69d698a73a2eaada8e67570402ad9e3a53ffbf024e4d25092a`.
The 73,240-parameter `48->32->16` source-conditioned student costs a measured
25.93 MMAC per output second and its trainer resumes bit-exactly on CPU. MPS
resume has only small process-boundary floating-point variation.

The student representation failed twice. With the initial loss, held-out
aggregate loss fell from 6.208 to 1.956 at step 500, but waveform L1 stopped
improving and mean waveform correlation was 0.0004 (SI-SDR -36.36 dB). The
loss had allowed waveform L1 to contribute only about 0.1% of the objective.
A fresh phase-sensitive run increased the phase, complex-head, and waveform
weights and remained finite, but at step 500 its mean held-out correlation was
still only 0.0391, SI-SDR was -29.27 dB, and output RMS was 14% of the teacher.
In contrast, the captured teacher head reconstructs target PCM at mean
correlation 0.9995. No clips from either student were presented for listening.

This closes direct regression of Kokoro's raw iSTFT phase head at this compute
budget. The disproven assumption is that the narrow network can preserve
sample phase merely by regressing the teacher's framewise phase controls.
Do not make a third loss or width attempt.

Two independent follow-up reviews instead selected a causal micro-FARGAN
gate, because exact official FARGAN already tied native Heart in repeated
listening and carries phase in generated waveform/pitch memory. The controlled
comparison is a 40-sample-cadence model estimated at about 61k weights and
21.3 MMAC/s versus an 80-sample-cadence model estimated at about 129k weights
and 24.3 MMAC/s. Both must first overfit eight exact-feature/official-C pairs
in fully closed-loop synthesis. No full training or listening pack is allowed
unless waveform correlation and level pass that gate.

## 2026-08-29: micro-FARGAN state-machine correction and 80-sample result

The initial 80-sample micro-FARGAN run is invalid as a capacity test. Its
student consumed each feature frame directly with that frame's pitch period,
while `fargan_demo` primes on the first feature, synthesizes from the second
with the previous period, repeats the final feature twice, and trims 80
samples from each boundary. It also omitted the gain/pitch-gate biases,
wrapped the one negative pitch index instead of clamping it, reversed the
official skip-input order, and applied the gain epsilon in the wrong place.
That mismatched run plateaued by step 305 at mean crop loss 2.175 and must not
be used to judge cadence or capacity.

The corrected `official-c-demo-timeline-v4` state machine passed a stock-weight
local parity test against the mapped full-rank float reference. Conditioner
error was at most `3.8e-6`, primed recurrent-state error at most `1.6e-6`, and
the first four generated subframes differed by only `5e-13` to `3e-11` PCM.
Whole-utterance sample correlation remains unsuitable for implementation
identity because microscopic autoregressive numerical differences diverge.

The official optimizer family was also material: AdamW with betas `(0.8,
0.95)` at `1e-3` improved the 30-step fixed closed-loop probe by 10.96%, versus
7.83% for default betas at `2e-4`; `2e-3` improved 11.67% but had a transient
eightfold closed-loop loss spike. The stable `1e-3` setting is locked in the
checkpoint contract.

The corrected 128,741-parameter, 24.2752-MMAC/s 80-sample model is a valid null
result at step 300. Relative to the step-200 evaluation, full free-running
MR-STFT convergence improved from 0.7395 to 0.6947, frame-RMS correlation from
0.8095 to 0.8634, and frame-RMS ratio from 0.6931 to 0.7531. However, its final
free-running correlation was 0.2162 and the last-20 crop loss improved only
1.3% over steps 181-200 while remaining far outside the spectral and energy
gates. This triggers the precommitted 40-sample-cadence fallback. No listening
audio was rendered from either 80-sample run.

The symmetric 40-sample fallback also failed and closes scratch-trained dense
micro-FARGAN at this budget. At step 200 its free-running MR-STFT convergence
was 0.7353, waveform correlation 0.1456, frame-RMS correlation 0.8286, and
frame-RMS ratio 0.8661. It improved level and pitch periodicity relative to the
80-sample model but did not improve spectral fidelity, correlation, or
free-running stability; its last-20 crop loss was also slightly worse. The two
cadences converged to the same phase-lock plateau after teacher feedback was
removed. No listening audio was rendered. The next path must inherit the
known-good official FARGAN solution through structural compression rather than
learn its autoregressive attractor from scratch.

Simple inherited-weight SVD is also outside the deployment envelope. Even
setting all five existing factorized projections to rank 4 leaves 362,837
parameters and approximately 123.8 MMAC/s because the unfactorized recurrent,
gate, conditioner, and output layers dominate. Do not build or listen to that
path.

Teacher-state PCA supports one narrower experiment. At the original B widths,
the conditioner/FWC/GRU trajectories retain respectively 95.1%, 92.3%, 88.4%,
89.8%, and 92.6% of teacher variance. A grid search under 27 MMAC/s selects
`40/40/48/40/32` rather than B's `32/48/40/32/32`; this C preset has 142,349
parameters, costs 26.8944 MMAC/s, and raises mean retained variance from 91.61%
to 92.64%. Constraining the trained full teacher to C's PCA ranks yields
MR-STFT convergence 0.334 against official C, versus 0.362 at B's ranks and
0.695 for the scratch B student. Frame-RMS correlation remains 0.986. This
justifies a one-step projected-state system-identification gate, not rollout
training yet.

The new one-step probe passes shape, trajectory-capture, PCA, gradient, and
checkpoint smoke checks. Its RMS-ratio evaluator is invalid, however: it
averages ratios for batches containing near-silent targets and reports values
above 100x. The correct statistic is a ratio of globally accumulated energies.
Per the repository guard against editing a check merely to pass, the 500-step
probe was not started and the evaluator was not silently changed.

## 2026-08-29: projected-state and sparse-FARGAN rejection

After explicit authorization, the RMS evaluator was corrected to take the
square root of globally accumulated predicted energy divided by globally
accumulated target energy. No gate threshold changed. The 500-step projected
state probe then failed: held-out excitation RMS and cosine passed at 0.911x
and 0.230, but normalized L1 was 0.552 and state loss was 0.299 against 0.100.
Train and held-out state losses were nearly identical, so more examples were
not the observed limitation.

The projected targets exposed a representation error: 28--29% of each
standardized teacher-state coordinate lay outside the student's bounded
`[-1,1]` recurrent range, with maxima from 5.2 to 6.9 standard deviations.
A radius-three correction kept the state metric in original standard-deviation
units and improved held-out state loss only to 0.253. A post-hoc linear decoder
from student to teacher states reached only 0.207. These two failed attempts
close fixed projected-state micro-FARGAN; do not change its state scale or add
training steps again.

The official checkpoint is fully dense: all 816,592 matrix weights are
nonzero. Opus does support 8x4 sparse export and runtime kernels, but the
compute ceiling requires about 12.7% signal-matrix density: dense cost is
approximately 305.3 MMAC/s, while 12% is approximately 42.9 theoretical
MMAC/s. Untrained block-magnitude pruning was destructive. At 50% density it
produced MR-STFT convergence 0.951 and 0.437x level; at 25%, 0.978 and 0.198x;
at 12.5%, the output was silent. Dense mapped-reference values were 0.152 and
0.989x.

Same-topology one-step recovery at 50% density was stable and passed every
local held-out gate after 1,000 steps: state 0.0179, excitation cosine 0.056,
normalized L1 0.205, and RMS 0.974x. Full rollout nevertheless failed at
MR-STFT convergence 0.822, frame-RMS correlation 0.804, and 0.627x level. The
single correction trained eight-subframe closed-loop windows from that exact
checkpoint. It improved rollout energy correlation to 0.916 and level to
1.143x, but spectral convergence remained 0.745 against the 0.30 gate. This
closes sparse recovery before any 25% or 12.5% descent. No listening audio was
rendered from any failed model.

## 2026-08-29: corrected device ceiling and low-rank FARGAN pass

The earlier 45-MMAC/s architecture ceiling was too conservative. The deployed
45-MMAC/s int8 decoder measured RTF 0.22 on the board, implying approximately
204 MMAC/s of sustained workload-equivalent throughput. Keeping the locked
RTF ceiling of 0.60 therefore permits about 122 MMAC/s. Dense official FARGAN
still cannot deploy: it costs approximately 305.3 MMAC/s and its roughly
816 KiB of repeatedly visited matrix weights cannot remain in internal SRAM.
The prior 12.7%-density estimate is retained above as history but is superseded
by this measured compute envelope.

A feed-forward deterministic-source NSF was tested at 180,183 parameters and
112.16 MMAC/s. At 500 steps it failed held-out full-utterance convergence,
log-magnitude, and energy-correlation gates. Its single longer 2,000-step
attempt passed level, full spectral convergence, and energy correlation but
still failed crop convergence and both crop/full fine log-magnitude fidelity;
full log-magnitude was 1.975 against 1.10. Train and held-out errors were close.
This closes the deterministic-source waveform representation rather than
blaming sample count. No listening audio was rendered.

Layer-isolated SVD showed that FARGAN's recurrent matrices and GLU gates can
lose substantially more rank than its FWC input, GRU1 input, skip projection,
and waveform head. A sensitivity-weighted factorization keeps the latter
paths wider and costs 121.6832 MMAC/s with 357,589 parameters. Its inherited
SVD initialization was insufficient (0.658 rollout convergence and 0.459x
level), but 1,000 one-step teacher-state updates brought every local gate into
range and left only rollout convergence failing at 0.351 versus 0.300. The one
allowed correction trained eight-subframe closed-loop windows from that exact
checkpoint. It passed all held-out gates: convergence 0.2169, log-magnitude
0.6133, frame-RMS correlation 0.9944, and level 1.0013x.

The unchanged recovered checkpoint also passed against official C on 100
disjoint validation utterances: convergence 0.2169, log-magnitude 0.6242,
frame-RMS correlation 0.9933, and level 1.0035x. This rules out phrase
memorization at the objective gate. A per-utterance audit found zero hidden
gate failures: convergence ranged 0.1892--0.2371, log-magnitude
0.6128--0.6410, frame-RMS correlation 0.9909--0.9957, and level
0.9888--1.0169x. The full-phrase blinded native Heart,
official FARGAN, and low-rank comparison is in
`runs/model-direct-20260828-kokoro-heart/listening/lowrank-fargan-core4-blind/`;
human results are pending.

The blind result rejects that 121.6832-MMAC/s allocation. The low-rank decoder
tied native Heart and official FARGAN on Hello and Combination, but ranked
below both on Marlon and below native and official FARGAN on Rural. It was the
losing candidate C in both discriminating phrases. The zero-failure objective
gate therefore did not predict human equivalence. Do not quantize, export, or
integrate this checkpoint; the next low-rank experiment, if any, must be a
precommitted capacity-ceiling comparison rather than another loss or training
duration tweak at the same ranks.

Even before its human rejection, the arithmetic pass was not a deployment
pass. The factorized recurrent signal path contains 286,464 weights that are
revisited at 400 subframes per output second. ESP32-S3 PIE kernels cannot read
flash-XIP operands, and the current inference arena is 163,840 bytes. Staging
the full int8 signal path per subframe would require about 114.6 MB/s of flash
traffic, above the 80 MHz QIO bus's theoretical 40 MB/s before overhead; even
keeping roughly 150 KB hot would leave more than 50 MB/s to stage. Any future
candidate must solve residency explicitly and then be measured on hardware;
MAC count alone is not a device RTF result.

The precommitted low-rank capacity ceiling also failed. A 502,357-parameter,
179.5904-MMAC/s medium allocation reached rollout convergence 0.1791 and
energy correlation 0.9960, but failed log magnitude at 0.5894 versus 0.58 and
level at 0.9723x versus 0.98x. A 605,141-parameter, 220.704-MMAC/s high
allocation reached convergence 0.1754 and correlation 0.9956, but still failed
log magnitude at 0.5827 and level at 0.9750x. Neither was rendered. Together
with the device-rank human loss, these results close this low-rank FARGAN
family; do not relax its gates or train another rank point.

## 2026-08-29: rhotic coverage correction and objective pass

The old full-corpus direct student remained the best acoustic candidate in
nine of ten prior blind comparisons; its clear loss was the short rhotic
stress phrase. A held-out expert audit did not support a rhotic router. The
alternate spectral expert improved normalized feature error by only about
0.9% for records with four or more `/r/` IDs, and high rhotic density predicted
failure because that expert had excluded short inputs.

The corpus audit found the actual support hole. Rural has nine Kokoro `/r/`
IDs in 38 total IDs in the pinned target (the earlier hand count of ten used a
different token listing). Among 10,237 training records, only one record with
at most 50 IDs had six `/r/` IDs and none had eight. The untouched 1,045-record
validation split had no record with at most 50 IDs and six `/r/` IDs. A
deterministic pinned-Heart stress corpus therefore generated 192 training and
32 disjoint validation prompts; filtering to at most 64 IDs and at least five
`/r/` IDs retained 178 and 32. The exact original Rural phrase was excluded
from training and model selection.

A single replay fine-tune updated only the acoustic frame path; all token and
duration tensors remained bit-identical. The step-1500 checkpoint changed 64
allowed tensors and passed the precommitted objective gate. Sensitivity-
weighted MAE improved from 0.31736 to 0.28281 (10.89%) on the disjoint stress
set and from 0.24937 to 0.23815 (4.50%) on the original 1,045-record holdout.
The four external phrases also improved objectively: Hello 3.1%, Marlon 2.7%,
Rural 5.0%, and Combination 3.9%. Checkpoint SHA-256 is
`aacc938047520bad73a7491307c6f17116dd54a30e3f17fc53f28a891e333fdb`.
The dense-FARGAN blind pack is
`runs/model-direct-20260828-kokoro-heart/listening/rhotic-focus-core4-blind/`;
the human result rejects the checkpoint. Exact FARGAN beat focused and old on
Hello; old was marginally best on Marlon; exact FARGAN and old tied above the
focused student on Rural; focused won only Combination. The focused student
therefore failed on the defect it was trained to repair and must not be
promoted, compressed, or selected by a four-phrase router.

The failure is not visible in the available feature metric. A per-record
oracle-timing audit showed mean MAE gains of 5.34% on the 514-record
calibration half and 5.07% on the untouched 531-record half. Every output
channel improved in aggregate, and only 0.8% and 1.7% of records regressed.
Despite that unusually broad objective improvement, Rural sounded worse.
Sensitivity-weighted feature MAE is therefore invalid as a subtle perceptual
selector at this ceiling; future acoustic candidates require a human gate and
must not be accepted by this proxy alone.

## 2026-08-29: deployment-quality anchor and bounded compute descent

The user accepted the mature width-256 direct Heart student as already far
better than full Kristin and reported that its remaining differences from the
best desktop alternatives were nearly imperceptible. This changes the product
gate from matching native Heart exactly to preserving the accepted direct
student's large advantage over Kristin while making the chain deployable. It
does not change the locked objective rejection gates.

The accepted acoustic checkpoint cannot deploy unchanged. It has 12,403,831
parameters (about 11.83 MiB at one byte per parameter before metadata) and
costs approximately 820--863 MMAC/s on the four custom phrases, excluding the
decoder. The board's measured workload-equivalent throughput is about 204
MMAC/s. The same topology at width 48 has 437,943 base parameters and costs
about 30.0 MMAC/s on Rural; it is now training on the full 10,237-record corpus
under the matched 20,000-step protocol. This is a feasibility candidate, not
an accepted model until objective and blind human gates pass.

The revised product target justified reopening the previously closed generic
low-rank family only below the deployment ceiling. Two precommitted points
were tested, exhausting the standing two-attempt limit. The 216,917-parameter,
65.4144-MMAC/s point failed rollout convergence at 0.5416 versus 0.300,
log-magnitude at 0.7613 versus 0.750, and level at 1.1158x versus the
0.9--1.1 range. The 259,541-parameter, 82.464-MMAC/s point passed every gate
except rollout convergence, which was 0.3442 versus 0.300. Neither was
rendered. Generic layer-wise rank reduction is therefore closed under the
end-to-end ESP32 budget; the decoder must change topology rather than add a
third rank point or relax the gate.

An explicit calibration pack now compares original full Kristin, the accepted
direct acoustic student plus dense official FARGAN, and the same predicted
features through the previously recovered 121.6832-MMAC/s low-rank decoder:
`runs/model-direct-20260828-kokoro-heart/listening/deployment-calibration-blind/`.
It contains the three phrases for which original Kristin artifacts exist;
Combination was correctly excluded rather than substituting a different
baseline. The human result accepted the recovered low-rank decoder under the
revised product gate. On Hello it tied the dense direct chain and both were
ranked far above Kristin. On Marlon it ranked below dense direct but far above
Kristin. On Rural it ranked above Kristin, while dense direct ranked last.
Thus the 121.6832-MMAC/s decoder preserves the large Kokoro-over-Kristin gain
on all three available comparisons. This supersedes its rejection only for
the revised product threshold; it still does not match dense FARGAN exactly,
and its ESP32 compute and hot-weight residency remain unproven.

The first residency remedy also failed and is closed after the permitted two
stages. Direct per-output-row signed-int4 quantization of all 287,232 hot
signal weights produced rollout convergence 0.4546, log-magnitude 0.8645, and
level 1.2007x. A single 2,000-step projected-int4 closed-loop recovery fixed
level to 1.0740x but still failed convergence at 0.4269 and log-magnitude at
0.9877. It also required 143,616 packed-weight bytes plus 16,304 bytes of
float row scales: 159,920 bytes before recurrent state or scratch, leaving
only 3,920 bytes in the current 160 KiB arena. Do not try another int4 scale,
bit allocation, or training schedule.

One unverified hardware assumption remains. The ESP32-S3 port proved that PIE
SIMD reads from flash-XIP return incorrect results, but it generalized that
failure to external PSRAM without a recorded PSRAM correctness measurement.
A bounded boot probe now checks all 560 rows of a 286,720-byte aligned PSRAM
working set against scalar dot products and benchmarks repeated internal-SRAM
and PSRAM SIMD reads. The firmware builds successfully at 0x42d4e0 bytes. It
has not been flashed because no USB serial device is currently present; the
probe makes no synthesis-path change and must be measured before deciding
whether accepted decoder weights can remain external.

The physical PSRAM probe rejects that assumption. All 560 aligned rows in a
286,720-byte external working set matched scalar dot products exactly, so PIE
loads through PSRAM are numerically valid. Throughput was only 14.813 MMAC/s,
versus 950.584 MMAC/s for the same kernel on internal SRAM: about 64x slower.
The accepted decoder alone requires 121.6832 MMAC/s, so direct PSRAM execution
would take over eight seconds per second of audio before acoustic inference or
runtime overhead. The temporary probe was removed from source after this
measurement. The unchanged stored-phrase path then passed physical capture at
`runs/20260829T080341.422655Z`: 25,856 samples, RTF 0.449276, zero clipping,
and identical internal/PSRAM free heap before and after synthesis. The earlier
fixed-golden capture attempt at `runs/20260829T080322.368766Z` is retained as a
host-fixture mismatch (34,304 expected versus the firmware's current 25,856),
not a synthesis failure; its validator was not edited.

The temporary probe's removal was verified by a clean firmware rebuild; the
resulting application is 0x42d150 bytes. The matched 20,000-step width-48
acoustic feasibility run also completed. It has 437,943 parameters and about
30.0 MMAC/s on Rural, but its untouched 1,045-record validation score is
0.64919 versus 0.54232 for the accepted width-256 acoustic checkpoint.
Sensitivity-weighted MAE is 0.30454 versus 0.24948, and median frame-delta
energy retention is 0.83186 versus 0.92548. This is an honest capacity null:
do not add a duration adapter or request a listening gate until a new acoustic
topology closes the quality gap. The immediate blocking research problem is a
smaller-resident recurrent decoder topology; direct PSRAM execution, another
generic rank point, and another int4 recovery attempt are all closed.

Two structurally different recurrent-state reductions also failed under the
unchanged recovery gate. A two-GRU decoder used 150,677 hot int8 weights,
reserved 12,288 bytes for state/scratch, and cost 67.37 MMAC/s. One-step
recovery passed, and the only eight-subframe correction restored level and
frame-energy correlation, but held-out rollout convergence stopped at 0.4389
versus the 0.300 gate. Restoring a learned 32-state third GRU produced nearly
the same result: 150,549 hot weights, 67.32 MMAC/s, convergence 0.4380, and
log magnitude 0.7513 versus 0.7500. Its two allowed stages are also exhausted.

This null is not presently attributable to too few training utterances. Full
rollout convergence on the six training records was 0.3812 for both topologies,
still outside the gate; the two held-out records were 0.4389 and 0.4380. More
data could improve generalization but does not explain failure on the training
set. Close removal or narrow compression of recurrent stages: all tested
160-KiB-resident variants preserve energy but lose spectral detail. The
accepted 121.6832-MMAC/s decoder remains the quality anchor and still lacks a
viable hot-weight residency path on this ESP32-S3.

## 2026-08-30: width-64 promotion and exact deployment rejection

The matched width-64 direct acoustic student completed all 20,000 steps with
773,351 parameters. Its untouched 1,045-record validation score was 0.61911,
better than width 48 at 0.64919 but behind width 256 at 0.54232. The human
gate nevertheless decisively promoted it over the actually deployable
745k-q8 fallback. Width-64 dense and low-rank FARGAN tied far above q8 on
Hello and Marlon; low-rank ranked above dense and both ranked far above q8 on
Rural. Width-64 plus the accepted low-rank FARGAN is therefore the quality
target, while q8 remains the deployed fallback until a new chain passes the
physical device gates.

`export_width64_lowrank_q8.py` now emits deterministic, row-padded,
per-output-row symmetric int8 blobs, float scales/parameters, dequantized
checkpoints, and tensor-level manifests. Repeated exports were byte-identical,
and all 101 acoustic plus 35 vocoder tensor records passed offset, alignment,
scale-bound, and 16-byte SIMD-guard validation. The acoustic layout occupies
773,216 q8 bytes plus 20,920 float bytes. Its exact convolution/linear cost is
262,336 MACs per input token plus 497,088 MACs per predicted feature frame.

The accepted vocoder occupies 365,664 padded q8 bytes plus 19,272 float bytes.
The recurrent hot subset alone is 294,432 padded q8 bytes plus 16,328 float
bytes, or 310,760 bytes. Adding the previously reserved 12,288 bytes of state
and scratch requires 323,048 resident bytes. The synthesis arena is 163,840
bytes, and the last unchanged physical capture had 37,111 bytes free internal
heap. Even consuming all of both would leave a 122,097-byte deficit. Direct
PSRAM execution remains closed by its measured 14.813-MMAC/s throughput.

Compute independently rejects the combined chain. Across Hello, Marlon,
Rural, and Combination, width-64 costs 51.21--53.69 MMAC/s and the complete
chain costs 172.89--175.37 MMAC/s. The measured workload-equivalent board
throughput of about 204 MMAC/s projects 0.85--0.86 RTF before new integration
overhead, above the locked 0.60 ceiling.

A bounded weight-only q8/dequantized fidelity audit is retained under
`deployment/width64-lowrank-row-q8-v1/fidelity/`. Row-q8 changed one duration
tick in Hello and Rural (two feature frames each) and none in Marlon or
Combination. Under oracle timing, the fully weight-quantized chain averaged
0.172 MR-STFT convergence, 0.539 log-magnitude distance, and 0.649 waveform
correlation against the float target. Activation quantization was deliberately
not added because residency and total compute had already failed. Do not port
this layout into firmware. Preserve it as an auditable quality teacher/export
and pivot to a genuinely different resident decoder topology; the closed
generic-rank, int4, and recurrent-stage-removal experiments must not be
repeated or relabeled.

## 2026-08-30: hardware-first aligned recurrent/LPC candidate

The prior two-GRU residency claim was re-audited with the actual ESP32 PIE
layout rather than logical parameter count. Its 150,677 logical signal
weights expand to 161,984 q8 bytes after per-row 16-byte padding and SIMD
guards, with another 11,800 bytes of row scales and scalar parameters. With
the reserved 12,288-byte state/scratch region it requires 186,072 bytes and
misses the 163,840-byte arena by 22,232 bytes. This supersedes the earlier
875-byte-headroom claim: that model never passed a physical residency gate.

A new hardware-first candidate makes only the two rank changes that eliminate
the largest padding losses: FWC rank 40 to 32 and GRU1 recurrent rank 20 to
16. The rest of the two-GRU topology remains fixed. Its complete padded hot
q8 layout is 147,904 bytes. A 528-byte feature-to-reflection-coefficient
projection plus the existing 12,288-byte state/scratch reservation brings the
resident allocation to 160,720 bytes, leaving 3,120 bytes. Float row scales
remain sequential flash data; the probe reads all 2,933 values on every
subframe so their bandwidth and arithmetic are included rather than assumed
free.

The proposed spectral repair is a stable order-16 all-pole filter whose
reflection coefficients are predicted once per 160-sample feature frame. It
adds roughly 0.3 MMAC/s and fits inside the existing scratch reservation. The
aligned recurrent core is approximately 64.68 MMAC/s logically; together
with the filter it remains below the roughly 68-MMAC/s decoder allowance left
by width-64. This is a different spectral-correction hypothesis, not another
generic rank point or recurrent-stage removal.

`main/spectral_probe.c` now exercises every padded hot matvec shape for 400
subframes, the three conditioner matvecs for 100 feature frames, 2,933
flash-resident scale reads per subframe, the coefficient predictor, and
16,000 samples of the order-16 filter. It independently checks every matvec
against scalar accumulation and the float filter against a double-precision
reference. The host probe passed with the exact 160,720-byte allocation and
59.0144 million padded recurrent matvec MACs. The ESP-IDF diagnostic build
also passed: application size `0x4307d0`, DIRAM usage 307,585 / 341,760 bytes,
and the 11,732-byte scale table was confirmed in flash rodata. No USB serial
device is present, so physical timing remains pending. Per the hardware-first
rule, no training, objective quality evaluation, or listening audio has been
started for this candidate.

The boot probe now takes the production synthesis mutex because the HTTP
server is already live when it runs; this closes an early-request race on the
shared arena. The post-fix configured build passed at `0x430820` bytes. Before
physical measurement, its acceptance gate is fixed at `pass=1`, 160,720 bytes
required with 3,120 bytes arena headroom, at least 24,576 bytes free internal
heap after Wi-Fi startup, and at most 200,000 microseconds for the represented
one-second decoder workload. The timing gate intentionally reserves 0.40 RTF
for width-64 acoustic inference and integration overhead; passing it proves
feasibility, not final end-to-end RTF or voice quality.

Physical measurement rejects this candidate before training. Four single-core
runs were bit-exact and left 37,039 bytes free internal heap, but took 239,704,
238,787, 239,005, and 238,522 microseconds: a stable 19% miss against the fixed
200,000-microsecond gate. Splitting every matvec's output rows through the
existing second-core worker preserved exactness but regressed to 272,239,
271,923, and 271,798 microseconds. The roughly 33-ms penalty is consistent with
9,200 dispatch/barrier operations per represented audio second across layers
whose data dependencies prevent batching. Close both single-core execution and
per-layer row parallelism for this topology; do not train its LPC correction or
try a third scheduling variant. The next hardware-only measurement must split
matvec time from float scale/dequantization and conditioner/filter time before
choosing a new topology.

The split measurement was stable across three runs: the 59.0144-MMAC hot
matvec set took 110,319--110,487 microseconds, per-output float scaling took
118,400--118,775 microseconds, and conditioner plus LPC filtering took about
19,570 microseconds. Interleaving matvec and scaling reduced their combined
cache cost slightly, but the complete workload remained 238,279--239,045
microseconds. A fixed-point Q15 multiplier, saturation, and activation-LUT
path was worse at 288,019--288,237 microseconds; requantization alone took
167,635--168,468 microseconds. Close both per-output float and scalar Q15/LUT
representations at 2,933 output rows per subframe.

The next hardware candidate attacks row count rather than scale format. It
joins each GRU's input and recurrent low-rank projections and replaces the
four cross-channel factorized GLU projections with learned diagonal gates.
The recurrent widths stay unchanged. This reduces hot output rows from 2,933
to 1,389, padded hot q8 storage from 147,904 to 127,488 bytes, and padded
matvec work from 59.0144 to 50.9248 MMAC/s. With the 528-byte LPC predictor
and 12,288-byte state/scratch reserve, it requires 140,304 bytes and leaves
23,536 bytes arena headroom. It must pass the unchanged 200,000-microsecond
physical gate before any distillation or QAT; hardware fit alone will not
establish that joint recurrent subspaces or diagonal gates preserve quality.

That topology passed the physical gate on three consecutive runs. Every
padded matvec remained bit-exact, the measured allocation was 140,304 bytes
with 23,536 bytes headroom, and free internal heap after Wi-Fi startup was
37,039 bytes. Total represented decoder time was 142,357, 142,747, and
142,188 microseconds. The isolated hot matvec set took 71,727--72,068
microseconds, float scaling took exactly 55,922 microseconds in all runs, and
conditioner plus LPC took 19,363--19,595 microseconds. This opens training and
quality evaluation for joint GRU projections plus diagonal gates; it does not
yet prove that trained weights meet the spectral or human listening gates.

The first timing above did not exercise the replacement diagonal gates and is
therefore retained only as a component measurement, not as the final topology
gate. The completed probe adds four per-channel 16-entry q7 lookup tables for
608 channels and executes 243,200 gate lookup/multiply operations per represented
audio second. Three physical runs including that workload passed at 169,193,
171,701, and 169,321 microseconds. Diagonal-gate time was 30,613--30,937
microseconds; the hot path was 149,700--151,566 microseconds and the LPC tail
was 19,366--20,135 microseconds. Allocation, arena headroom, bit-exact checks,
and 37,039-byte free internal heap were unchanged. This is the complete
hardware acceptance result for the topology and permits offline recovery
training to begin.

Before training, the joint-GRU equation was tightened to preserve the source
GRU's reset-gated candidate rather than approximate it with one projection of
`[input, state]`. The deployable cell computes update/reset gates from the
joint rank vector, then reuses only the joint input factor on
`[input, reset * state]` for the candidate. This adds no weights, but adds
15.7696 MMAC/s and 96 sequential scale operations per subframe. The expanded
66.6944-MMAC/s hot matvec probe still passed physically at 188,343, 187,177,
and 187,274 microseconds, with 37,035 bytes free internal heap and unchanged
arena residency. This supersedes the one-pass joint cell for training while
remaining under the fixed 200,000-microsecond hardware gate.

The first joint-GRU/diagonal-LUT recovery attempt did not meet quality gates.
After 1,000 teacher-forced steps and 2,000 eight-step rollout-recovery steps,
held-out one-step metrics passed, but rollout convergence was 0.6688,
log-magnitude error 0.8212, frame-RMS correlation 0.9368, and RMS ratio
1.1508. All four rollout values fail their fixed limits. Static ablation
assigned substantial loss to every structural change: FWC rank 32 alone
raised convergence from 0.4389 to 0.6774, joint GRUs alone to 0.8399, and
diagonal LUTs alone to 1.1056.

Two denser alternatives were rejected on hardware before training. Restoring
the aligned separate-GRU topology and replacing float requantization with a
power-of-two shift/saturate/LUT path took 253,026--253,580 microseconds; the
requantization proxy alone took about 143 ms. Exact joint GRUs with the source
rank-40 FWC and factorized cross-channel gates fit in 162,320 bytes but took
203,544--204,241 microseconds. A lower-rank dense-gate variant fit in 157,008
bytes and reached 199,233, 200,019, and 199,406 microseconds. Because one run
exceeded the unchanged ceiling, it also fails. Close scalar requantization and
dense-gate joint variants rather than weakening the hardware gate.

The second and final post-filter recovery improved the frozen joint-GRU model
but did not rescue it. A conditioned 16-tap FIR with the exact 528-parameter
predictor reached rollout convergence 0.4658, log-magnitude error 0.7927,
correlation 0.9667, and RMS ratio 0.9250. The last two pass, but convergence
and log magnitude still miss their unchanged 0.30 and 0.75 limits. The base
recovery plus FIR are the two allowed attempts; close this post-filter axis.

An isolated ESP-NN 1.3.1 fused per-channel FC probe was bit-exact with its ANSI
reference, but one complete 59.0144-MMAC hardware run took 920,523 us, or
940,123 us with the measured tail. Source inspection confirmed that the S3
implementation calls a dot kernel once per output row, recreating the reload
and call-overhead problem. A second capture produced no completed timing line;
the valid result is already 4.8 times the 195-ms pre-training gate, so this
generic fused primitive is closed.

Fusing int32-to-float row dequantization directly into the custom continuous
weight-stream assembly changes the aligned two-GRU result. Three bit-exact
physical runs took 170,824, 169,763, and 169,927 us including the 19.6-ms LPC
tail. The exact 160,720-byte allocation leaves 3,120 bytes arena headroom and
37,039 bytes free internal heap. This supersedes the earlier 238-ms rejection:
the aligned FWC-32/GRU1-recurrent-16 topology now passes hardware and opens one
bounded quality-recovery run.

Two attempts to fit the stronger source ranks without padding were rejected.
The 150,672 logical matrix bytes plus a 32-byte guard, predictor, and scratch
used 163,520 bytes, leaving only 320 bytes. A tail-safe USAR packed-row kernel
was correct but took 246,128--247,797 us. Splitting each row into an aligned
vector prefix and packed scalar tail was also correct but took
300,234--300,363 us. After two distinct failures, close packed source-rank
execution rather than beginning a third layout/kernel tweak.

The single bounded aligned-two-GRU recovery also stopped short of its fixed
objective gate. After 1,000 teacher-forced and 2,000 eight-subframe steps, its
held-out rollout log-magnitude error (0.7131), frame-RMS correlation (0.9655),
and RMS ratio (0.9862) pass, but spectral convergence is 0.4482 versus the
0.300 limit. The artifact is
`/private/tmp/fargan-aligned-two-gru-unroll8-v1/two-gru-recovery.pt` with SHA256
`7ec2818ff761d8802922fa0c061fa8ea2e874de353bf9b1feca99d0f75717b2c`.
Do not run a third recovery stage. Because this candidate is hardware-valid
and prior human ranking has disagreed with the proxy, give it one fixed
listening comparison against deployed Kristin before rejecting integration.

## 2026-09-01: aligned human gate and realistic quality ceiling

The hidden aligned-two-GRU comparison was identified correctly as `BBAB`, and
the hardware-valid candidate was preferred to full Kristin in all four cases.
The improvement is therefore real, but the listener consistently described it
as a clear fidelity tier below the earlier width-64 plus accepted low-rank
FARGAN reference.

Two output-side repairs did not close that gap. Applying the existing bounded
528-parameter conditioned FIR to the stronger aligned base improved held-out
rollout convergence only from 0.4482 to 0.4328 and slightly worsened
log-magnitude error from 0.7131 to 0.7169. Fixed 3 dB and 5 dB high shelves
were both rejected in a hidden three-phrase comparison; the unchanged prior
hi-fi reference won all three phrases. Close brightness and post-filtering as
explanations for the missing fidelity.

One direct spectral-unroll recovery was allowed because the human result
changed the premise and the old state/excitation loss had never optimized
spectral fidelity directly. After 500 steps it improved convergence from
0.4482 to 0.4280 and log-magnitude error from 0.7131 to 0.6822 while retaining
0.9664 frame-energy correlation and 0.9079x level. It still failed the fixed
0.300 convergence gate. In the final byte-exact-reference blind test, the
prior hi-fi decoder again won all three phrases. The spectral checkpoint tied
the unmodified aligned model on Hello and Rural and was only marginally better
on Marlon. Its SHA256 is
`023d551c7fad70f82c77c9346b2555397fea48cef49630c11436d34974dfa237`.

Treat the spectral checkpoint as the best current deployable candidate, but
not as hi-fi-equivalent. The prior reference requires 323,048 bytes for its hot
decoder path plus reserved state/scratch against the 163,840-byte arena, and
the full width-64 chain projects 0.85--0.86 RTF against the locked 0.60 limit.
The aligned path already consumes 160,720 bytes and its stronger packed-rank
kernels failed at 246--300 ms. Int4, sparsity, micro-FARGAN, deterministic NSF,
recurrent-stage variants, joint GRUs, post-filtering, and direct spectral
recovery are all measured nulls. This is the realistic ceiling of the tested
ESP32-S3/160-KiB/0.60-RTF design space, not a proof that an entirely new
vocoder representation could never improve it.

## 2026-09-02: quality-first width-64/FARGAN deployment gate

Relaxing the 0.60-RTF ceiling changes the deployment decision. In a hidden
three-phrase comparison, the exact exported row-q8 width-64 acoustic plus
low-rank FARGAN chain tied its float source in all three phrases and both beat
the fast spectral candidate in all three. This passes the human quantization
gate; the export, rather than another student-training attempt, is the quality
target.

The exact exported vocoder artifacts were then exercised on the ESP32-S3.
Three all-PSRAM runs matched scalar computation for every matrix, retained
weight CRC32 `41cabc08` and parameter CRC32 `d6222df2`, and measured 9.066199,
9.054305, and 9.052008 seconds for the decoder-equivalent 124.3456-MMAC
matvec workload. This is a reproducible ~9.06-RTF lower bound, not a complete
synthesis time. The probe's long uninterrupted loop triggered the task
watchdog warning, so production execution must yield or run in an appropriately
scheduled worker.

A hybrid placement caches exactly 147,904 q8 bytes in the existing internal
arena and leaves the rest in PSRAM. It moves 59.1168 MMAC/s onto internal SRAM.
Three physical runs again matched scalar computation and both artifact CRCs,
with 5.038005, 5.034489, and 5.033793 RTF matvec lower bounds. Internal free
heap was 37,127 bytes on boot and 37,039 bytes on repeats; PSRAM was 1,231,440
bytes while the 365,664-byte copied weight blob was resident. One cooperative
yield halfway through the hot loop eliminated the watchdog warning. Freeze
this placement map for the first quality-first port; measured speedup is 44.4%
versus all-PSRAM, while exact q8 behavior is unchanged.

## Assumption 2026-09-02/quality-first-port

Ambiguous: how much latency is acceptable after the user relaxed timing.
Chose: optimize the accepted high-fidelity export for the existing 163,840-byte
arena instead of reverting to a faster, perceptually rejected topology.
Because: the user explicitly prioritized better output, the q8 export passed
the blind listening gate, and the hybrid path is physically reproducible.
Reversal: low; the existing fast model remains intact and runtime selection can
remain explicit until end-to-end acceptance.

The width-64 acoustic artifact also passed its hardware gate. The device
verified all 773,216 q8 weight bytes at CRC32 `d2b62314`, all 20,920 float
parameter bytes at CRC32 `6f528849`, and bit-identical results between mapped
flash and internal-staged copies for all 41 matrix tensors. The representative
20-token/100-frame workload is 55.05664 padded MMAC with float activations,
preserving the exported q8-dequantized arithmetic class. Three mapped-flash
runs took 2.593006, 2.593006, and 2.590006 seconds; per-layer internal staging
took 2.621205, 2.621210, and 2.621205 seconds. Close staging as a speed
optimization and execute acoustic weights directly from mapped flash. Combined
with the hybrid vocoder, the measured matrix-only floor is approximately
7.63 RTF before nonlinearities, state updates, feature construction, and
output handling. This is feasible only under the explicitly relaxed,
quality-first latency requirement.

## 2026-09-02: complete quality-first runtime and physical validation

The complete width-64 acoustic and exact low-rank FARGAN runtime is now in the
firmware. Host fixture validation remains within the locked gates: acoustic
maximum absolute error `1.43051147e-05`, RMSE `8.61873844e-07`, and exact
duration/frame-limit behavior; vocoder maximum absolute error
`1.31695742e-05`, RMSE `9.22892029e-07`, and correlation
`0.999999999752`. The FARGAN runtime preserves float inter-factor activations;
quantizing every factor activation was an invalid optimistic timing probe.

On the ESP32-S3, `Hello.` produces 142 frames / 22,720 samples at 16 kHz.
Acoustic inference takes approximately 5.22 seconds and exact FARGAN takes
approximately 19.44 seconds. The final verified request took 24.818351 seconds
of synthesis (`RTF 17.477712`), returned a CRC-valid framed stream, and left
36,175 bytes of internal heap and 1,597,108 bytes of PSRAM free before and
after synthesis. This is the measured quality-first implementation, not a
real-time path.

Two nonlinear approximations failed the raw-PCM gate. The Padé candidate
produced maximum absolute error 0.3655, RMSE 0.0355, and correlation 0.6084.
An 8,193-entry tanh/sigmoid LUT improved those values to 0.2289, 0.0204, and
0.8774. Because autoregressive phase can make raw correlation pessimistic, the
LUT went to a blind perceptual override rather than weakening the numerical
test. The listener rated exact libm and LUT output equal, which ungated the LUT
for physical measurement.

The embedded LUT is byte-reproducible at SHA256
`33771f6c08c84f7b67185fce17c3848ab140b10f04c316c6983a3bba5944a5ac`.
Three clean physical `Hello.` runs took 24.494982, 24.476669, and 24.466507
seconds, with vocoder stages of 19.144912, 19.130899, and approximately 19.13
seconds. PCM CRC32 was deterministically `2521995372`; internal free heap
stabilized at 33,719 bytes before and after synthesis. Against the final exact
run's 24.818351 seconds, this is only a roughly 1.4% end-to-end improvement.
Keep the LUT because quality tied and speed improved, but treat this as the
measured ceiling of this table substitution rather than a major optimization.

The first physical frontend run exposed a language mismatch: generic eSpeak
voice `en` generated British-style IDs for a model trained with Kokoro's
American frontend. Pinning `en-us` changes `Hello.` from
`[0,50,83,54,156,83,135,4,0]` to the exact desktop fixture
`[0,50,83,54,156,31,4,0]`. Firmware now logs every HQ ID sequence so further
device/desktop comparisons are byte-auditable.

The initially missing serial END frame was not a synthesis failure. The
unbuffered USB-Serial/JTAG VFS left the final 49 bytes in its FIFO because
`fflush` does not call the device `fsync`. Installing the interrupt-driven USB
driver avoided that truncation once but could block boot/request processing
when a host was not continuously draining, so it was rejected. The final path
keeps the nonblocking console and explicitly calls `fsync` after every framed
write; a complete PCM payload and END now validate with matching CRC32.

## 2026-09-04: production HQ float-weight cache

A fresh production `Hello.` baseline took 24.386993 seconds: 5.208548 seconds
acoustic and 19.055062 seconds vocoder. Temporary in-path profiling attributed
8.319102 seconds across 8,788 float-by-int8 calls and 8.344145 seconds across
8,360 quantized calls, together 87.3% of the vocoder stage. The per-frame yield
and the earlier quantize-every-activation cache probe therefore did not explain
the production bottleneck.

The exact 154,960 weight bytes read by float-by-int8 layers are now copied into
the shared 163,840-byte internal arena after acoustic inference and before each
HQ vocoder run. Only the weight address changes; accumulator order, float
inter-factor activations, nonlinearities, artifacts, and checks are unchanged.
Three physical `Hello.` runs took 18.878771, 18.881034, and 18.884045 seconds,
22.82--22.84% below the strict 24.466507-second baseline. All produced 142
frames / 22,720 samples and PCM CRC32 `2521995372`. Internal free heap was
36,175 bytes before and after every run; PSRAM was 1,597,108 bytes before and
after every run. All three WAV files were byte-identical to the fresh baseline.

The rebuilt acoustic and exact-vocoder host gates retained their established
errors. The unchanged LUT executable still returns failure against the exact
raw-waveform fixture (`max_abs=0.228855401`, `RMSE=0.0204251801`, correlation
`0.877365673485`), the documented pre-existing result behind its separate
perceptual acceptance. Its test and thresholds were not modified.

## 2026-09-05: request safety and reproducible release inputs

The audit's request and workspace defects are fixed. HTTP body validity is
separate from successful error transmission, and rejected requests close
without submitting inference or draining oversized bodies. A binary token
owns the asynchronous request and WAV buffer until the worker finishes its
response. Both public eSpeak conversion APIs share one mutex. The acoustic
API rejects impossible frame capacities before touching frame-sized scratch
memory and uses overflow-safe workspace and duration arithmetic.

The browser separates the eight original legacy presets from HQ text. HQ
starts with `Hello.`; its 184-frame limit stays unchanged. Controls remain
locked until a request completes, and WAV sample rate, count, CRC, run ID, and
model ID must match telemetry before playback. Model hashes describe the
selected/completed model. HQ reports PSRAM workspace and internal cache
separately. Serial H input accepts the full 96-byte limit, drains rejected
lines, preserves interior control characters for rejection, and escapes JSON.

Required model files, eSpeak sources/data, host fixtures, and provenance
records are packaged with the source. HQ build paths no longer depend on
`runs/`. The artifact verifier checks 27 embedded/data files and five derived
hash constants. Spectral probes require `SNT_ENABLE_SPECTRAL_PROBE=ON`.

`python3 tools/validate.py` passed all fatal host gates, including ASan/UBSan
bounds, HTTP ownership, serial input, cache equivalence, concurrent production
G2P, and browser WAV/request contracts. The unchanged LUT diagnostic still
fails numerically (correlation 0.877365673485); its earlier human perceptual
acceptance remains separate. No pre-existing fixture or acceptance test was
modified. An independent closer found the interior-CR truncation and verified
its correction. Fresh ESP-IDF build passed with 25% application space free.
The native Chrome preview loaded both model choices with local fixture data;
this does not establish device HTTP behavior.

The implementation started with extensive uncommitted HQ work. A snapshot at
`/tmp/esp32-implement-baseline-kf98uikr` preserves that starting state. Release
packaging retains those inputs without staging historical run directories or
unrelated design/tutorial edits. Vendored eSpeak sources and data retain their
original whitespace/CRLF, which `git diff --cached --check` flags on first
addition; authored changes pass whitespace checks.

Clean-checkout validation, the newly connected board's USB acceptance, and
phone HTTP/disconnect/concurrency acceptance are pending at this checkpoint.
No Git remote is configured; the destination has been requested from the user.

### Device acceptance exposed serial stack exhaustion

Clean commit `38b9021` passed the full host suite and a clean ESP-IDF build.
Flashing verified all written hashes. All eight legacy USB captures passed
with unchanged frame/sample contracts and 36,643 bytes of internal heap before
and after each run. The first HQ request then crashed after correct Hello IDs
and BEGIN metadata. The saved trace is under
`/tmp/esp32-clean-release.FsuMYE/hq-device/hello-1/serial.log`; the 90-second
capture timeout is a failed acceptance result, not a latency measurement.

The interrupt assertion occurred in `vTaskGenericNotifyGiveFromISR` while
acoustic inference was running. Compiled stack frames explain the corruption:
the serial HQ handler uses 3,344 bytes, its Kokoro frontend uses 1,200, and
eSpeak's nested `TranslateClauseWithTerminator` uses 7,040. These already
exceed the configured 10,240-byte main-task stack before deeper translation
calls. The old local and clean sdkconfig values are identical.

The serial command loop now runs in its own 48 KiB PSRAM task, matching the
HTTP worker's budget. Model/SPIFFS initialization remains on app_main's
internal stack. The worker logs minimum remaining stack after HQ commands.
Request/serial host contracts pass; renewed physical acceptance is pending.

Commit `259c87a` passed three physical HQ repeats at 19.387285, 19.378995,
and 19.375383 seconds with historical CRC `2521995372`. Internal heap stayed
47,035 bytes and PSRAM stayed 1,547,952 bytes before/after each request.
Quote/backslash metadata round-tripped correctly before a frame-limit error.
Minimum remaining serial stack was 4,352 bytes; eSpeak's `MakePhonemeList`
alone has a 32,304-byte compiled frame in addition to the frames above.

The next physical boundary test caught an earlier transport assumption:
`CONFIG_LIBC_STDIN_LINE_ENDING_CR` converts interior CR to LF before the
parser. The captured BEGIN showed truncated `Hello.` instead of rejecting
`Hello.\rjunk`. The USB VFS now uses LF receive mode so raw CR bytes reach
validation. The parser still accepts terminal CRLF. The failed test and raw
BEGIN are retained under `/tmp/esp32-clean-release.FsuMYE/serial-edges`.

The independent stack review confirmed that the dominant frontend frames are
fixed-size, but 4,352 bytes leaves little reserve. Both worker stacks now use
one 64 KiB budget, costing another 32 KiB PSRAM in total. The projected serial
reserve is 20,736 bytes; this needs confirmation in the final device pass.

### Final firmware checkpoint: c2e244d

A clean checkout built the 64 KiB-worker firmware (5,608,160-byte application,
25% partition space free), and flashing verified its hash. The independent
closer found no regressions in the serial-worker, RX-mode, or stack changes.
The full host suite passed before these final scheduling/transport changes;
request contracts and serial self-tests also passed for the final commits.

All eight legacy captures on `c2e244d` passed their unchanged validators and
historical PCM CRCs. Captures are `runs/20260905T030640.793411Z` through
`runs/20260905T030646.760332Z`. PSRAM was 1,515,184 bytes before and after every
request. Internal heap varied between requests; seven had equal before/after
values and one increased by 428 bytes.

Physical serial checks rejected interior CR, NUL, and 97-byte text. A full
96-byte input (90 leading spaces plus `Hello.`) produced the historical CRC
`2521995372`, 142 frames, and 22,720 samples at 16 kHz. Minimum remaining serial
stack was 20,800 bytes. The following CRLF command produced correct IDs and
BEGIN metadata, then timed out before any stage log or PCM. Polling USB VFS
TX-drain failure is the leading explanation, not a proven root cause. Later
JTAG inspection disturbed execution and cannot establish the prior USB state.
No transport code was changed to conceal this failure.

A clean reset restored full HQ framing. Two further Hello captures retained
CRC `2521995372` and unchanged PSRAM, taking 19.543489 and 19.421524 seconds.
Their strict whole-device heap-equality gate failed: internal free heap changed
47,039 -> 42,019 and 42,215 -> 44,335 bytes respectively. The increase does not
show a leak, and these totals include allocations outside synthesis. Neither
capture is counted as an acceptance pass. Per the standing guard, validation
stopped when exact equality proved unsuitable; the check was not weakened.

Successful and failed captures, raw traces, build/host logs, temporary capture
scripts, and an evidence SHA-256 inventory are preserved locally under
`runs/audit-hardening-20260905/`. They are not release build dependencies.
Acceptance remains open for a reviewed memory criterion, a complete CRLF
capture, and phone HTTP playback/busy/disconnect/concurrency checks. The Mac's
Wi-Fi was not changed. No remote is configured, so commits remain local on
`improvements/hq-runtime-hardening`; the remote URL is still pending.

The user authorized revising the heap criterion. An optional
`sdkconfig.heap-diagnostics` build now samples live bytes and block counts
owned by the serial/HTTP worker before and after each complete request.
The SDK attributes blocks to their allocating task, even when another task
frees them. The intended acceptance is a fixed allocation baseline after one
recorded warmup, with global heap totals retained as observations. Sampling
uses stack storage. Complete serial frames now hold the stdout lock so HTTP
diagnostic text cannot interrupt their header/payload. Host request contracts
pass; diagnostic-build and device results are pending.

Diagnostic firmware `95ecc9f` and its normal configuration both built from a
clean checkout with 25% application partition space free. The full host suite
passed, including the new capture negative checks. Independent review caught
stale and fragmented stack-telemetry handling in the capture tool; both defects
were corrected and reproduced as rejected/accepted cases before device use.

After a clean reset, `tools/capture_hq.py --heap-diagnostics` passed its warmup,
three measured Hello repeats, 96-byte input, CRLF input, and quote/backslash
frame-limit rejection. All measured audio retained CRC `2521995372`. Every
measured request, including the error path, returned to 620 internal bytes in
three blocks and 48 PSRAM bytes in three blocks owned by `snt-serial`. Warmup
growth of 532 internal bytes/two blocks and 32 PSRAM bytes/two blocks is recorded
explicitly. Minimum measured stack reserve was 20,616 bytes. During max96,
global heap totals moved while these worker-owned totals stayed fixed.

Evidence is in `runs/audit-hardening-20260905/heap-diagnostics-95ecc9f/`, with
raw frames, WAVs, metadata, logs, and a SHA-256 inventory. This establishes
stable retained allocations for the serial worker across the tested requests;
it does not measure allocations owned by the HTTP server or transient peaks.
Normal firmware restoration and final serial checks are in progress.

Normal firmware `95ecc9f` was restored with all flash hashes verified. Its
5,608,224-byte application binary has SHA-256
`e1f67966e948e35e208c52d3666007609ab928aeaf22e3708eb6836db66aff46`.
All eight unchanged legacy validators passed again. The complete HQ suite
also passed: warmup, three measured repeats, max96, CRLF, and the expected
quote/backslash frame-limit error. The measured Hello times were 19.388610,
19.369989, and 19.422857 seconds; CRC remained `2521995372`. Minimum stack
headroom across these normal captures was 20,576 bytes. Diagnostic lines were
absent, confirming the board was returned to its normal configuration.

The final host suite passed in clean checkout `caf858f`, including all new
negative capture tests. Its unchanged LUT numerical failure remains explicitly
reported. Normal device evidence and copied host/flash logs are under
`runs/audit-hardening-20260905/normal-95ecc9f-acceptance/`, with a SHA-256 index.
The original unrelated design/tutorial/pre-commit edits remain byte-identical
to the starting snapshot.

The remaining acceptance requires an HTTP client on the device AP: real browser
playback, prompt 409 while busy, disconnect/retry, and simultaneous HTTP/serial
operation. A fresh GET to `/api/catalog` from the Mac still timed out after four
seconds; no network settings were changed. The phone check is pending user
access. The board is idle with normal firmware, and the Git remote is unset.

## 2026-09-05: interactive HTTP signal-path explorer

The UI now offers a selectable HQ/legacy signal-path illustration during the
blocking synthesis request. Browser elapsed time is measured through WAV
receipt; the diagram does not claim live internal stage progress. Motion stops
at request completion or failure and respects reduced motion, visibility, and
offscreen state. Verified returned PCM drives a sample scrubber and playback
readout. Model artifacts remain available in a disclosure. The compact layout
extends through 959 px so the desktop stage labels fit comfortably.

The unchanged `node tools/web_ui_test.js` and `git diff --check` passed. A
separate read-only closer exercised request cleanup, visibility/reduced-motion
behavior, scrubber gating, and single-owner playback animation in an isolated
VM. Safari inspection covered desktop and phone layouts, the 768 px and 960 px
boundary cases, both themes, selectable stages, synthesis waiting, returned
waveform playback/scrubbing, and legacy error recovery. Browser checks used a
local fixture replaying the recorded normal-95ecc9f Hello PCM, not live HTTP
inference. Its deliberate eight-second response delay is not a device timing.
Safari's inspector also reported the existing CSP blocking a favicon request.

The Impeccable detector reported two side-border warnings; both are CSS
triangles (a connector arrowhead and an illustrative play symbol), not panel
accent borders. No detector or test was changed. The final 55,000-byte page
embeds successfully: the application build is 0x560520 bytes with 25% of its
partition free. The pinned IDF activation helper still prints its documented
`bool_dealloc` shutdown error before the successful build.

The preferred Claude workflow lane failed with an expired OAuth session; the
available native implementation and independent review lanes were used. Existing
user design/tutorial/pre-commit files and the UI test were verified unchanged.
No firmware C code, model, network setting, or board flash was changed. A fresh
Mac request to `http://192.168.4.1/api/catalog` timed out after four seconds.
Flashing and physical phone HTTP acceptance remain next steps. The preview and
build logs are local scratch under `/tmp/esp32-ui-workflow/`; the Git remote is
still unset.

## 2026-09-05: resumed UI deployment

The UI application from `ecc5e69` is now flashed to the connected ESP32-S3 at
`/dev/cu.usbmodem2101`. Only the application partition at `0x10000` was written;
esptool verified the written data hash and reset the board. The rebuilt image
is 5,637,408 bytes with SHA-256
`11bcfad3e9b2b01ba0a7af44fdfab7cfb6c7840cccaf4a794890ce7525e5459a`,
leaving 25% of the app partition free. The shell initially selected Python
3.12; prepending the pinned `idf6.0_py3.11_env/bin` restored the existing build
environment. ESP-IDF also required execution outside the sandbox for its
`psutil` process inspection.

An independent check confirmed the 55,000-byte HTML matches its generated embed
and occurs exactly once in the final ELF and app binary. Spectral probes and
heap task tracking remain disabled. The unchanged host UI contract test passed.

One physical HQ `Hello.` capture passed the existing strict capture validator:
142 frames, 22,720 samples at 16 kHz, CRC32 `2521995372`, and 19.361708 seconds
of device synthesis time. It reported firmware
`offline-neural-tts-demo-v1-9-gecc5e69-dirty` and 20,736 bytes minimum serial
stack headroom. The dirty suffix reflects the existing user-owned `DESIGN.md`
change; runtime source files match the commit. Capture evidence and copied
build/flash logs are under `runs/http-ui-explorer-ecc5e69-20260905/` locally.

A Mac GET to `/api/catalog`, retried outside the sandbox, still timed out after
four seconds with zero bytes received. Network settings were not changed.
Live phone HTTP playback, busy/disconnect recovery, and HTTP/serial concurrency
remain unverified. A phone check was requested.
The board is idle with the new UI; user-owned files and the UI test are unchanged.

The user then requested a remote branch and preservation of individual commit
dates. All 22 existing commits use the expected doubleMcyber noreply identity;
13 have local author dates on August 26 and nine on September 5. With the user's
private-visibility choice, `https://github.com/doubleMcyber/ESP32-TTS` was created
and `improvements/http-ui-explorer` pushed as its initial default branch. Origin
and upstream tracking are configured. GitHub readback verified private visibility,
the default branch, and attribution of all 22 published commits to doubleMcyber.
Their commit hashes and original timestamps are preserved. The default branch
makes these commits eligible for the contribution graph; displaying private
contribution counts publicly depends on the account's profile setting.

## 2026-09-05: phone feedback and next visual direction

The user reports delayed waveform scrubbing on iPhone 17 Safari, sometimes
hearing only "ello" after dragging; normal playback says the full "Hello".
Source inspection shows every slider input seeks the
native audio element while playback events also update the slider; this is a
possible contributor, not a reproduced diagnosis. No playback fix is applied.
The user requested ideas for a much more striking synthesis experience.
Real phase/frame-driven visuals would require additional firmware telemetry;
the existing HTTP metrics describe completed requests.

## 2026-09-06: clock, SIMD staging, cache, and bandwidth experiments

The user authorized all proposed improvement experiments. On the connected N8R2,
80 MHz flash/PSRAM plus measured mixed-cache residency reduced median Hello
from 19.325 to 12.374355 seconds. All four tested phrases retained their exact
PCM. The selected policy keeps 14 hot q8 matrices, a 20,560-byte float prefix,
and 2,000 bytes of staging within the existing 163,840-byte arena. Removing all
float residency regressed, and the alternate 14,416-byte prefix was slower.
The defaults now select the measured winner with profiling off. Existing
sdkconfig and CMake overrides must be updated explicitly, as described in README.

The full host suite and independent sanitized cache review passed. The prior
LUT numerical diagnostic remains a recorded failure under its existing human
override. The full heap-diagnostic suite passed, including max96, CRLF, and the
expected frame-limit error. Every measured request recovered the 620-byte/three-
block internal and 48-byte/three-block PSRAM worker baseline. Minimum stack
reserve was 20,616 bytes. Normal firmware restoration and acceptance are next.
[The experiment record](docs/improvement-experiments.md) contains every measured
variant, failed attempts, constraints, and local evidence paths.

Twelve blind native-24-kHz versus controlled-16-kHz pairs are ready in
`runs/improvement-experiments-20260905/fidelity/LISTEN.md`. Objective validation
passed; human preference is unknown. The acoustic/vocoder factorial is blocked
on the four named original checkpoints listed in the experiment record.
Additional-board testing awaits an octal-PSRAM S3 or P4. No substitute artifacts,
new training, model changes, or Mac network changes were used.

Normal firmware `cc39597` is now restored with profiling and heap tracking off.
Its 5,638,704-byte app SHA-256 is
`2d8ad488bf3c18408447d32f851539c9e8d7ca25b91ff2095791fc698b2bfb76`.
The full HQ suite and all eight legacy validators passed. Normal Hello median
is 12.354423 seconds, 36.1% below the starting 19.325 seconds. Minimum normal HQ
stack reserve was 20,592 bytes. A subsequent four-phrase HQ sweep retained every
baseline PCM byte after legacy use. The generated checkout sdkconfig was backed
up and its two memory clocks changed to 80 MHz; all other settings were preserved.

Final evidence is local under `runs/improvement-experiments-20260905/`, including
binary/configuration receipts, all successful and failed captures, blind audio,
review logs, and a SHA-256 inventory. The Mac HTTP catalog probe still timed out
after four seconds. Phone HTTP busy/disconnect and HTTP/serial concurrency are
unverified. The board is idle on the normal winner. Original user files remain
unchanged; the new feature branch is `improvements/hq-speed-experiments`.


## 2026-09-08: audit follow-up repair pass

The user supplied the HQ speed-branch audit and authorized Astra/Sol implementers.
Three isolated Sol implementation lanes handled gates, runtime, and browser
reliability. The integration started at `b58ef67`. Scope: close reproduced gate
holes, make execution/memory labels truthful, separate HQ and legacy frame
limits, and fix browser timeout/drag ownership. The full speculative roadmap
was not treated as a request to land every architecture change at once.

The exact vocoder gate now rejects NaN/Inf and silence. The LUT diagnostic keeps
its original numerical failure thresholds, checks the activation table, and
accepts only the recorded narrow diagnostic envelope. Corrupt-table and
unrelated-numerical-failure mutations are rejected. Default fatal sanitizers
exercise production resident20560, resident22352 and TILE-only20560 caches in
exact and LUT modes. A shared layout declaration is statically checked; the
maximum resident prefix preserves a 208-byte SIMD tile. Init validates the
arena layout and every HQ request still rebuilds cache under the shared mutex.

HQ now permits 294 frames; legacy retains 184. The catalog supplies frame/sample
limits and truthful execution flags. Host prediction preserves Hello's 142-frame
features and durations byte for byte at both limits. The quote/backslash phrase
predicts 250 frames, and the new explicit over-limit phrase predicts 457 frames
and is rejected at 294. Physical capture now requires successful quoted text
and an actual rejection for the separate over-limit case. Physical captures subsequently accepted the 250-frame quote and the 192-frame
sentence “Please read item one.”, while rejecting the separate over-limit case.

Four-row float multiplication is available under `SNT_HQ_FARGAN_FLOAT_ROWS4`,
OFF by default. Random/tail and real-layer sanitized `-O1` and `-O2` host comparisons are
byte-identical. The unsanitized Apple Clang `-O2` direct comparison fails.
Compiler contraction/vectorization needs investigation. This null result is retained; the
experiment is not qualified as compiler-independent or device-exact.
Pinned ESP-IDF 6.0.2 builds passed both OFF and ON. No speed gain is claimed;
The subsequent board experiment is recorded below. PHY NVS storage is disabled to match
the existing partition table. Full RF calibration remains; its boot behavior
booted successfully in subsequent serial captures; AP behavior remains untested. The current external-stack option remains enabled.

The browser reads catalog limits, bounds catalog/synthesis waits to 10/60 seconds,
and offers cancellation of the browser wait. Firmware work may continue and a
retry may get 409. Active request identity prevents stale responses and autoplay
completion from changing a newer request. Dragging previews PCM and seeks once
on release; keyboard seeks remain immediate. Stage text and aria-current expose
state without relying on color. Arena labels distinguish HQ reservation from
legacy's measured high-water mark. The previous WAV is still cleared when a new
request starts; retaining it is a separate interaction change.

Chromium 153.0.8010.12 and WebKit 26.6 passed real pointer dragging, keyboard
seeking, cancellation/retry, synthesis timeout, and catalog timeout with zero
page errors at a 390 × 844 viewport. They replayed the existing physical Hello
WAV through an owned local HTTP fixture server. The initial fixture omitted
HTTP sample_rate metadata, then attempted pointer input below the viewport and
a timed reply that raced button scrolling; those harness issues were corrected
before the final checks. This is browser-engine coverage, not iPhone or live AP
acceptance.

Source-only architecture coverage now reports the absent optional local hook
and generated ESP-NN dependency, while enforcing ownership if present. Current
clock choice symbols are inventoried. PRODUCT/README and the current demo
procedure point at HQ evidence, while legacy records retain their dates.
The existing user DESIGN edits are preserved in this patch with the actual
959 px breakpoint. The two large untracked architecture drafts remain untouched.
[The follow-up report](docs/audit-followup.md) records remaining findings and
why the acoustic SRAM and spectral-quality proposals need further measurement.

The user connected the board after the initial host-only pass. The subsequent
device receipts below supersede that initial limitation. HTTP busy/disconnect,
HTTP-plus-serial concurrency, and iPhone listening remain unverified: the Mac’s
request to 192.168.4.1 returned an eero block page, not the firmware catalog.


Integration receipt: `python3 tools/validate.py`, artifact verification, request
contracts, capture self-test, configured-tree architecture coverage, and
`git diff --check` passed. The default `-O2` host renderer remains byte-identical
to the base in exact-tanh and LUT modes. Final browser checks passed after the
state/arena labeling changes. All evidence, including the failed rows4 comparison,
is preserved locally under `runs/audit-followup-20260908/`. Four original user
file hashes were checked before integration and were unchanged.

Device experiment receipt, same board on `/dev/cu.usbmodem2101`:

- Initial repair baseline: full strict HQ capture passed, including the quote
  (250 frames, 40,000 samples), the 457-frame rejection and repeated Hello.
  Hello median 12,266,821 us, CRC32 2521995372. All eight legacy phrases passed,
  followed by exact Hello and “Please read item one.” (192 frames, 30,720 samples).
- Rows4: warmup 12,792,565 us and first measured Hello 12,794,638 us, exact CRC.
  The next capture truncated in its first PCM frame. No complete median or
  phrase-suite acceptance exists; this slower experiment remains OFF.
- Acoustic SRAM alone: three exact Hello runs had median 11,803,201 us, 3.779%
  faster than the session baseline. PSRAM workspace fell from 379,872 to 227,280
  bytes. A later Marlon capture also truncated after successful inference.
- The shared failure led to the USB VFS diagnosis in docs/audit-followup.md.
  Binary frames now bypass that lossy text adapter using checked driver writes
  and a checked drain. A 500 ms host-read pause passed on the old path, so it is
  explicitly a null reproducer. The nominal two-second frame budget is soft,
  and transmitted bytes cannot be rolled back after disconnect.
- SRAM plus the transport fix passed the complete benchmark with byte-identical
  Hello/Marlon/rural/why PCM against the accepted baseline. Hello measurements
  11,772,652 / 11,768,154 / 11,772,232 us give a median of 11,772,232 us,
  4.032% faster than this session’s baseline. This combined result does not
  attribute the transport difference to acoustic math.

The initial repair’s separate heap-diagnostic suite passed with zero retained
serial-worker allocations on every measured post-warmup checkpoint, including the longer quote and
rejection. Global heap totals are reported only, not treated as a leak gate.
The final SRAM/transport allocation suite and restored normal firmware receipt
follow below. These checks exclude HTTP-server allocation ownership.

Three independent read-only Claude reviews passed the repair, acoustic arena
placement and USB transport change. The last review executed the new sanitized
serial writer test and checked the vendor driver’s timeout/queue semantics.
`python3 tools/validate.py` also passed with that new fatal test included.

The final SRAM/USB heap suite passed with zero post-warmup worker allocation
deltas, exact Hello, byte-identical 250-frame quote, and the expected frame-limit
rejection. Warmup growth was 532 internal bytes in two blocks and 32 PSRAM bytes
in two blocks, then stable. `SNT_HQ_ACOUSTIC_SRAM` is selected ON by default with
PSRAM fallback; rows4 remains OFF. Both configured and source-only full fatal
validation passed. The normal build is restored after recording the code commit.

Normal firmware `650460b` was rebuilt and flashed with heap tracking OFF, SRAM
ON, rows4 OFF, profile OFF and the resident20560 cache. The complete strict HQ
suite passed on the clean commit identity: Hello, 96-byte input, CRLF, the
250-frame quote and over-limit rejection. The quote is byte-identical to the
initial repair build. Hello’s three measurements were 11,691,988 / 11,697,592 /
11,687,600 us, median 11.691988 seconds, 4.686% below the same-session baseline.
CRC32 remains 2521995372. This is a three-repeat, same-board comparison, not a
temperature or long-duration stability study. The compiled application is
5,652,272 bytes and retains 1,818,832 bytes of its application partition.

The original checkout now uses `improvements/audit-gates-runtime`. Original
DESIGN edits are included with only the requested breakpoint correction; a
backup remains in stash `bc3a8bfb2993029ad7f26c308b2fcf9c577288c6`. The hook and
two untracked architecture drafts retain their original SHA-256 hashes.

The final switch suite passed all eight legacy phrase validators, followed by
exact Hello and “Please read item one.” at 192 frames / 30,720 samples. The longer
sentence took 15.973645 seconds and is byte-identical to the earlier default
render. The board remains on normal `650460b`; no diagnostic firmware remains
flashed. Final source coverage and whitespace checks also passed.

## 2026-09-08: progressive Sound Sculpture implementation

The user asked to see the sculpture form while the ESP32 creates the waveform.
Independent Sol and Astra investigations agreed that HQ previously buffered
all audio before calling its serial sink. The incremental FARGAN loop makes
real progression possible; animating only the old transfer would misrepresent it.

The isolated branch `prototypes/sound-sculpture-progressive` starts at `00c01f2`.
Commit `88642b1` imports the accepted prototype UI without reverting the recent
294-frame, acoustic SRAM, strict capture and USB transport improvements.
The worktree is `/private/tmp/esp32-sculpture-progressive-20260908`.
New changes add a nonce-bound acoustic-complete frame and retained PCM callbacks
during vocoder computation, NDJSON forwarding, and stable progressive geometry.
The original buffered API remains for native HTTP. Full validation still gates
playback. Detailed behavior is in `docs/sound-sculpture-progressive.md`.

A fresh physical baseline confirmed normal `650460b`: Hello took 11.697996
seconds, CRC32 `9652986c`. The original checkout's build directory was stale
(`ecc5e69-dirty`), so the preserved rollback binary comes from the accepted
`runs/audit-followup-20260908/normal-650460b.bin`, SHA-256
`94840cd15d8e47baf2baf6e09112c5d1454acf720bd21d7d4caf47c0546647a6`.
Evidence is under `/private/tmp/esp32-progressive-evidence-20260908/`.

The first activation selected nonexistent Python 3.12 tooling. The last accepted
build records the installed IDF Python 3.11.9 environment; activating that exact
environment resolved it. CMake then needed escalation for process inspection.
The first compiler pass rejected comparing two enum types in a static assertion;
explicit integer casts preserved the assertion and fixed the build. A separate
callback error code avoids collision with acoustic frame-limit failure.

Host exact vocoder, callback parity/crop/failure, transport, fragmented capture,
progressive UI and full fatal validation passed. The pre-existing LUT numerical
diagnostic remains a documented failure, not a newly claimed numerical pass.
Independent Astra review also executed disconnect/drain and stable canvas
geometry checks.

Physical acceptance passed on firmware `189edd6`, flashed application-only after
preserving the accepted rollback image. The new application SHA-256 is
`07045d12f9b57ce7951f94dd8efa0a07381eec586fd01590d8f49e4786d67b18`.
The strict eight-request HQ suite accepted Hello, boundary input, CRLF, the
250-frame quote/backslash phrase and the expected over-limit rejection.
All Hello recordings and the longer phrase are byte-identical to their accepted
buffered references. Hello arrives in 18 blocks, from about 4.737 to 11.80 seconds;
the three measured runs have median synthesis time 11.800858 seconds. The longer
phrase arrives in 32 blocks, from 8.218 to 20.958 seconds. Raw framing confirms
PCM precedes the vocoder-complete log. Minimum checked stack headroom is 20,608
bytes. Heap tracking was off; this run does not establish allocation diagnostics
or repeat the legacy/native-HTTP physical suite.

Physical evidence: `physical-189edd6/summary.json`, `physical-receipt.json`,
`physical-acceptance.log`, and `flash-189edd6.log` under the evidence directory.
`validate-final.log` records all fatal host gates passing, including both new
progressive checks. Independent review used Astra, as the user requested
Sol/Astra agents; it was not a cross-provider review.

Native Safari at `http://127.0.0.1:8766/sculpture/` visibly showed a partial strip
at 0.240/1.420 seconds formed, half the terrain at 0.720/1.420, then the completed
relief and playback-finished state (Hello CRC32 `9652986c`, 11.795 seconds).
The same partial-to-complete progression passed at Safari's 390 by 844 responsive
viewport. Fresh reload also displayed the empty plinth correctly. An earlier
blank canvas cleared after foregrounding the tab and pressing Reset; the cause
was not established and no speculative patch was added. Independent lifecycle
checks passed hidden startup, visibility changes and back-forward cache restore.
Actual iPhone Safari playback latency and phone LAN access remain unverified.

Preview PID 54508 owns port 8766 in this worktree, serving the original Loom
checkout alongside the progressive Sculpture. Its log is `preview.log` and its
captures are in `live-runs/` under the evidence directory. Keep the Mac running
and `/dev/cu.usbmodem2101` connected. The original checkout remains untouched.
The current Mac LAN address is `192.168.1.238`; the phone preview is
`http://192.168.1.238:8766/sculpture/` when both devices can reach that network.

## 2026-09-09: promote Sound Sculpture to the main USB UI

The user requested promotion of the tested interface and publication to GitHub.
The chosen scope is the existing USB interface as the default; native ESP32
Wi-Fi streaming is a separate transport change. Root `/` now serves Sculpture,
`/sculpture/` remains compatible, and `/prototypes/` lists configured views.
The main launcher is `python3 tools/serve_ui.py`; README distinguishes this
Mac-hosted interface from the standalone ESP32 access-point page. Prototype
branches remain available. No inference, model, or browser audio logic changed.

Bridge, progressive capture, progressive UI and shared player checks passed,
as did Python syntax and whitespace checks. Exact HTTP checks verified root
equals the Sculpture source and alias, all assets respond, and Loom remains
available on the configured comparison server. A real Hello generation returned
BEGIN, STAGE, 18 PCM blocks and COMPLETE, CRC32 `9652986c`, 22,720 samples and
11.804012 seconds on firmware `189edd6` (nonce `6a9f0c54b0803dc8`). The receipt is
`/private/tmp/esp32-main-ui-20260909-acceptance.json`. Independent review caught
single-view menu copy that promised two views; the copy was corrected.

Fresh Safari automation was unavailable: native pipe startup failed both before
and after resetting the CUA session. No new visual pass is claimed. The unchanged
renderer retains its September 8 desktop/responsive physical-generation receipt.
The server on port 8766 uses `/private/tmp/esp32-main-ui-20260909.log`; USB remains
connected. Repository privacy and account `doubleMcyber` were verified through gh.

Publication completed at `5f2d434`: both `main` and the integration branch were
pushed, and GitHub's default branch is now `main`; the repository remains private.
The normal checkout is on `main` with existing untracked work preserved. Final
server PID 48172 runs from that checkout on port 8766, logs to
`/private/tmp/esp32-main-ui-20260909-final.log`, and reports USB available/idle.
