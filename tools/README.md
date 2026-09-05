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
