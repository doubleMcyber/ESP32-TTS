# Validation and serial capture

Run the repeatable host suite from a clean checkout with Python 3, a C compiler
with AddressSanitizer/UndefinedBehaviorSanitizer, Node.js, and the dependencies
in `tools/requirements.txt`:

```bash
python3 tools/validate.py
```

It verifies artifact hashes, legacy audio and all eight presets, serial
framing self-tests, acoustic bounds and both math modes, exact vocoder output,
cache equivalence, concurrent production eSpeak conversion, HTTP ownership,
serial input bounds, and browser request behavior. Temporary binaries and
renders stay outside the checkout. The unchanged LUT comparison remains an
explicit `NUMERICAL FAIL`; its documented perceptual acceptance is separate.
Missing optional upstream targets are named as unavailable, not passed.

Host checks cannot establish device memory stability, scheduling, or audio
quality. After flashing, capture all eight legacy presets and HQ `Hello.`,
check 16 kHz / 142 frames / 22,720 samples for HQ, verify CRC and repeat-run
memory recovery, and exercise simultaneous HTTP/serial use. Use a phone on the
device AP to verify a second request receives 409 promptly while synthesis
continues. Test disconnect/retry and unchanged legacy playback. The HQ serial
command is `H <16-hex-nonce> Hello.` followed by LF or CRLF; the legacy capture
wrappers below validate the S protocol, not HQ.

`python3 tools/capture_hq.py --port PORT` captures a warmup, three measured HQ
repeats, the 96-byte boundary, CRLF input, and quoted/backslash text. It verifies
model hashes, phoneme IDs, framing, WAV metadata, and historical PCM CRC. Global
heap totals are recorded as observations; allocations by Wi-Fi and other tasks
can change those totals while synthesis runs.

To measure worker-owned allocations, enable ESP-IDF heap task tracking in a
separate build/configuration after activating ESP-IDF:

```sh
idf.py -B build-heap -D SDKCONFIG="$PWD/build-heap/sdkconfig" \
  -D "SDKCONFIG_DEFAULTS=$PWD/sdkconfig.defaults;$PWD/sdkconfig.heap-diagnostics" build
idf.py -B build-heap -p PORT flash
python3 tools/capture_hq.py --port PORT --heap-diagnostics
```

The diagnostic records live internal/PSRAM bytes and block counts owned by
each request's worker, including phonemization and response completion. After
one explicit warmup, measured requests must return to the same allocation
baseline. Missing checkpoints and growing allocation counts fail acceptance.
These snapshots exclude allocations owned by other tasks, such as HTTP server
request objects. Without `--heap-diagnostics`, memory acceptance is reported as
unmeasured.
Tracking adds overhead, so rebuild and flash the normal build directory before
using production latency or heap measurements. Capture parser negative checks
run with `python3 tools/capture_hq.py --self-test`.

Install the sole host dependency and capture the complete fixed-phrase demo:

```bash
python3 -m pip install -r tools/requirements.txt
python3 tools/capture_demo.py --correlate
```

`capture_demo.py` reuses the framed transport and validation implementation in
`capture_serial.py`, but loads `demo/contract.json` and the complete phrase
`Please read item one.`. The upstream golden fixture and its validator remain
available as an immutable regression check.

The utility auto-detects exactly one Espressif USB Serial/JTAG device with VID
`0x303a` and PID `0x1001`. Use `--port /dev/cu.usbmodem…` to select a device
explicitly. A successful run writes `audio.wav`, `metrics.json`, `serial.log`,
and `firmware.json` beneath a UTC-stamped directory in `runs/`. `rms` and
`peak` in `metrics.json` are PCM16 amplitude values; `sha256` covers the raw
PCM bytes stored in the WAV data chunk.

Capture any selectable phrase without using Wi-Fi by passing its numeric ID
through the dedicated wrapper:

```bash
python3 tools/capture_phrase.py 5 --port /dev/cu.usbmodem1101
```

On macOS, capture uses a raw POSIX ACM descriptor and does not issue DTR/RTS
ioctls. This avoids the USB Serial/JTAG chip reset that PySerial can trigger
while opening the native ESP32-S3 port. PySerial remains the VID/PID discovery
backend and the serial transport on other hosts.

Run the hardware-free verification with:

```bash
python3 tools/capture_demo.py --self-test
python3 tools/capture_serial.py --self-test
```

Regenerate the demo's host reference from the portable neural runtime with:

```bash
cc -O2 -std=c99 -Wall -DFSD_FAST_MATH \
  -Idemo -Ithird_party/sanotts/mcu/include -Ithird_party/sanotts/mcu/src \
  tools/render_demo_reference.c third_party/sanotts/mcu/src/snt_tts.c \
  third_party/sanotts/mcu/src/snt_kernels_ref.c \
  third_party/sanotts/mcu/ports/host/snt_port_host.c -lm \
  -o /tmp/render_demo_reference
/tmp/render_demo_reference \
  third_party/sanotts/mcu/test/fixtures/en_us_r7 demo/reference_audio.bin
```

Validate every selectable phrase independently with the exact 160 KiB arena,
predicted neural durations, and no full waveform allocation:

```bash
cc -O2 -std=c99 -Wall -DFSD_FAST_MATH \
  -Imain -Idemo -Ithird_party/sanotts/mcu/include -Ithird_party/sanotts/mcu/src \
  tools/validate_phrase_set.c main/phrases.c \
  third_party/sanotts/mcu/src/snt_tts.c \
  third_party/sanotts/mcu/src/snt_kernels_ref.c \
  third_party/sanotts/mcu/ports/host/snt_port_host.c -lm \
  -o /tmp/validate_phrase_set
for phrase_id in 0 1 2 3 4 5 6 7; do
  /tmp/validate_phrase_set \
    third_party/sanotts/mcu/test/fixtures/en_us_r7 "$phrase_id"
done
```

## HQ performance experiments

`benchmark_hq.py` captures one warmup, three measured Hello requests, then
Marlon, Rural, and Why. It uses the unchanged HQ frame/model validator and
compares every PCM byte with an accepted baseline when supplied:

```sh
python3 tools/benchmark_hq.py --port PORT --output runs/hq-baseline
python3 tools/benchmark_hq.py --port PORT --output runs/hq-candidate \
  --baseline runs/hq-baseline
```

It drains and records boot text before sending the first command. No failing
request is retried. The top-level `accepted` flag covers the entire sweep;
individual successful captures do not establish cross-build parity alone.
Memory acceptance uses the separate diagnostic suite above. Keep each flashed
binary's SHA-256, sdkconfig, CMake cache, build log, and source diff beside its
capture. The serial firmware tag alone cannot identify experiment flags.

The CMake controls are `SNT_HQ_FARGAN_PROFILE`, `SNT_HQ_FARGAN_Q8_TILE`,
`SNT_HQ_FARGAN_Q8_RESIDENT`, and `SNT_HQ_FARGAN_FLOAT_CACHE_LIMIT`. Profiling
prints 32 layer records after synthesis. Layer time includes copying; `copy_us`
is a subset, not an additional cost. Initial cache loading is included in
profiles from the resident experiment onward. End-to-end time also includes
profile printing. Disable profiling for production timing.

The sanitized host probe exercises the target multiplication/scaling order,
alignment, and the assembly kernel's extra prefetch guard. It cannot establish
Xtensa instruction behavior; physical PCM comparison remains required:

```sh
cc -O1 -std=c11 -Wall -Wextra -Werror \
  -fsanitize=address,undefined -fno-omit-frame-pointer -Imain \
  -DSNT_HQ_FARGAN_HOST_MATVEC -DSNT_HQ_FARGAN_Q8_TILE \
  -DSNT_HQ_FARGAN_Q8_RESIDENT -DSNT_HQ_FARGAN_FLOAT_CACHE_LIMIT=20560 \
  tools/hq_runtime_experiment_test.c main/hq_fargan.c -lm -o /tmp/hq-cache-probe
/tmp/hq-cache-probe main/model/hq/vocoder/weights_q8.bin \
  main/model/hq/vocoder/params_f32.bin tools/fixtures/hq_acoustic/features.f32
```

HQ `internal_cache_bytes` and `arena_peak` report the arena reservation,
including reusable staging, when tiling is enabled. They are not a measured
transient high-water mark. Model bytes and the synthesis workspace are unchanged.
