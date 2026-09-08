# Audit follow-up, 8 September 2026

The supplied audit is a useful follow-up to the clock/cache work, especially its
regression-gate findings. The linked Claude artifact could not be retrieved, but the user supplied the
full report during this session. Its findings were treated as hypotheses and
checked against source base `b58ef67`.

## Scope and ordering

Close the acceptance holes before optimizing more math. Correct the SIMD label,
give HQ its own frame budget, read browser limits from the catalog, and fix
request/drag ownership. Prototype four-row float multiplication behind an
explicit experiment switch until the same device establishes a speed benefit.
Model blobs and original exact numerical thresholds stay fixed.

This is a bounded repair pass. Conditional acoustic SRAM placement was tested
after the user connected the board. Convolution blocking, progress/PCM
publication, and a Web Audio replacement remain separate experiments. Their proposed one- and three-second savings are estimates, not
measurements. Replacing the player is not required to prevent playback events
from overwriting an active slider drag. Client cancellation ends the browser
wait; it does not interrupt the firmware worker.

## Reproduced evidence

- The exact vocoder checker compares metrics without requiring finite values.
  NaN comparisons can therefore fail to reject invalid output/reference data.
- The default host suite omits the production resident-cache macro configuration.
- The LUT diagnostic runner accepts exit code 1 and a text shape, without
  constraining the reported error or correlation.
- HQ catalog metadata hard-codes `simd:false` even when q8 resident/tiling code
  calls the target SIMD kernel. HQ remains single-core.
- HQ and legacy share a 184-frame constant. The existing HTTP capacity is
  184 × 256 = 47,104 samples; 294 HQ frames need 47,040 samples. Raising the HQ
  ceiling does not require enlarging that HTTP buffer. The temporary HQ workspace
  does grow, and allocation/recovery is covered by the physical captures below.
- A source-only checkout’s coverage check fails on exactly two absent inputs:
  the untracked local hook config and the generated ESP-NN component directory.
  They need explicit unavailable status, while present files still require
  unique ownership and missing required paths remain errors.

## LUT interpretation

A dense interpolation grid over the pinned table measured maximum absolute
error 3.8936e-7 versus tanh, consistent with the audit’s local approximation
estimate. Rendering the existing 142-frame host fixture with exact tanh and the
LUT produced waveform cosine similarity 0.877365676 and RMSE 0.02042518.

Hann-window magnitude spectra at FFT sizes 256, 512, and 1024 (quarter-window
hops) differed by 0.1124, 0.1108, and 0.1166 normalized spectral convergence.
Mean absolute log-magnitude differences were 1.039, 1.085, and 1.144 dB with a
1e-5 magnitude floor. These are diagnostics on one fixture, not perceptual
thresholds. Small activation error is compatible with recurrent amplification;
it does not establish that the observed audio difference is harmless or prove
its cause. Spectral comparison should complement integrity and listening checks.

## Memory and progress roadmap

At 80 IDs and 294 frames, the current acoustic workspace formula needs
171,023 bytes, exceeding the 163,840-byte arena. A wholesale relocation would
need a PSRAM fallback or a revised lifetime/tiling layout. The selected default uses SRAM only when the aligned workspace fits; otherwise
it retains PSRAM. At 294 frames, up to 51 IDs fit. Hello needs 152,592 aligned
bytes, and its PSRAM allocation falls from 379,872 to 227,280 bytes. The arena
is rebuilt as the vocoder cache after acoustic prediction under the same mutex.

The HTTP request already uses ESP-IDF asynchronous request ownership. A useful
progress endpoint must identify a specific job, publish completed frame counts
safely, and prevent stale clients from reading a later job. Today PCM conversion
and response publication happen after vocoder completion. Showing actual PCM
sooner therefore needs a producer/publication change, not just a polling widget.
First-PCM latency must be measured on hardware after that change.

## Documentation boundaries

PRODUCT and the current demonstration procedure should describe HQ and the
measured 80 MHz clock/cache configuration. Historical cold-boot acceptance must
remain attached to the legacy release that was actually tested.

The existing untracked `docs/architecture.html` and
`docs/model-first-principles.md` are user-owned drafts. Their stale statements
are not current runtime evidence. In particular, HQ fills the internal arena
with its mixed weight cache and staging after acoustic prediction. Acoustic
workspace can use the arena first; other HQ working buffers and the completed
HTTP WAV use separate PSRAM allocations. The arena is shared with
legacy under the synthesis mutex. These drafts are preserved; this tracked
correction supplies current facts without publishing unrelated unfinished work.

## Validation status

Results and remaining device/browser acceptance are recorded in NOTES.md.
The user connected the ESP32 during this session. Strict serial captures, SDK
builds, sanitizer gates, and Chromium/WebKit checks are kept separately under
`runs/audit-followup-20260908/`. Live HTTP and iPhone listening remain unverified:
192.168.4.1 returned an eero block page on the Mac’s current network.

## Other findings retained for follow-up

This pass does not close every item in the supplied report. Host-fixture
checkpoint provenance and hash coverage, the SPIFFS `.DS_Store` packaging policy,
benchmark boot quiescence and statistical reporting, and a deliberate accepted-
run archival policy still need separate changes. The Kristin serial experiment
and its embedded artifacts remain available. Removing them by default requires
an explicit retirement decision. The untracked architecture drafts need a full
editorial/source pass before publication.

Disabling PHY calibration storage matches the existing no-NVS partition layout;
it still performs full calibration at boot. The deprecated external-stack alias
was removed after checking ESP-IDF's rename map; the current FreeRTOS option
remains enabled. The new configuration booted and accepted serial commands. AP radio behavior
was not exercised by those serial checks.

The four-row experiment passes direct sanitized `-O1` and `-O2` comparisons.
With unsanitized Apple Clang `-O2`, direct byte identity fails. Compiler
contraction/vectorization needs investigation. This is a retained negative result, not a reason to weaken the gate or
enable the experiment by default. Two device Hello renders preserved CRC
2521995372 but took about 12.795 seconds, versus the new default baseline median
12.267 seconds. The full sweep was interrupted by the transport defect below,
so the experiment has no complete phrase-suite qualification and remains OFF.

## USB transport finding during experiments

Two captures on different arithmetic configurations completed inference but
returned only part of the first PCM frame. The SDK’s stdout VFS silently drops
bytes after a 50 ms transmit stall while reporting the requested write length.
Binary frames now use the installed USB Serial/JTAG driver directly in checked
512-byte writes and require a successful drain. Text and command input use the
driver-backed VFS. All exits release the stdout lock and the existing synthesis
cleanup handles callback failure.

A frame shares a nominal two-second budget. The SDK can reuse a remaining
budget for mutex acquisition and queueing, so this is a soft deadline. Already
transmitted bytes cannot be rolled back after disconnect; a partial frame must
still fail the capture parser. A deliberate 500 ms Mac-reader pause also passed
on the old VFS, a null reproduction because host buffering can absorb that pause.
The change addresses a verified source-level loss mechanism; no deterministic
physical backpressure reproduction is claimed.

The committed normal build `650460b` subsequently passed the full strict HQ
suite, including the 250-frame quote and over-limit rejection. Hello’s median
was 11.691988 seconds across three repeats, versus 12.266821 seconds before the
SRAM/transport changes, with CRC32 2521995372 unchanged. The separate diagnostic
build showed no retained worker allocations after warmup. Normal firmware has
heap tracking and rows4 disabled. These are serial measurements; phone/AP and
long-duration stability acceptance remain outstanding.
