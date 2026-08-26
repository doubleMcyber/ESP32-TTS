# ESP32-S3 offline neural speech

This repository runs Ampixa sanoTTS's neural duration, acoustic, and int8
iSTFT waveform-decoder pipeline on an ESP32-S3 DevKitC-1 N8R2. The board
creates a local Wi-Fi access point, synthesizes one of eight constrained
on-device phrases, and streams a newly generated 22.05 kHz mono PCM16 WAV to a
phone browser. The phone supplies only the selector, display, and speaker.

Runtime operation uses no cloud service, browser speech synthesis, browser
WASM inference, prerecorded sentence, or upstream internet connection. This
is constrained neural TTS, not arbitrary text input or a complete assistant.
The current voice is intelligible but raspy and may fade at phrase ends.

## Exact target

- ESP32-S3 DevKitC-1 N8R2, dual-core 240 MHz
- 8 MB Quad flash
- 2 MB Quad PSRAM at 40 MHz; Octal PSRAM is disabled
- ESP-IDF 6.0.2 and ESP-NN 1.2.7
- 163,840-byte internal-SRAM inference arena
- Native USB Serial/JTAG for the independent capture path

Model provenance, checksums, board inventory, memory maps, and physical results
are recorded in [BUILD_NOTES.md](BUILD_NOTES.md).

## Build and flash

Activate the pinned local ESP-IDF installation used during bring-up:

```sh
export IDF_TOOLS_PATH="$PWD/.tools/espressif"
source .tools/esp-idf-v6.0.2/export.sh
idf.py reconfigure build
idf.py -p /dev/cu.usbmodem1101 flash
```

For a fresh environment, install ESP-IDF 6.0.2 first. The component manifest
and `dependencies.lock` pin ESP-NN 1.2.7. The custom `partitions.csv` contains
one factory application partition and no OTA slots or filesystem.

The ESP-IDF activation helper on the verified Mac prints a known
`bool_dealloc` shutdown error after exporting a usable environment. The build
and flash commands still complete and verify their written hashes.

## Verify without changing Mac Wi-Fi

Install the sole Python host dependency, run hardware-free checks, then capture
the physical board over USB:

```sh
python3 -m pip install -r tools/requirements.txt
make -C third_party/sanotts/mcu test
python3 tools/capture_serial.py --self-test
python3 tools/capture_demo.py --self-test
python3 tools/capture_demo.py \
  --port /dev/cu.usbmodem1101 --timeout 90 --correlate
python3 tools/capture_phrase.py 5 \
  --port /dev/cu.usbmodem1101 --timeout 90
```

Accepted runs contain `audio.wav`, `metrics.json`, `firmware.json`, and the raw
`serial.log` beneath `runs/<UTC timestamp>/`. The capture validator checks
framing, CRC, phrase and model hashes, sample count, WAV format, RMS, peak,
clipping, and optional correlation.

## Phone demonstration

Do not switch the Mac away from its normal network while Codex is running.
Use a phone for the isolated AP test:

1. Enable airplane mode, then re-enable phone Wi-Fi only.
2. Join `ESP32-Neural-TTS` with password `neuraltts`.
3. Open `http://192.168.4.1/`.
4. Select a phrase and tap **Synthesize and play**.
5. Observe the inference states, play the WAV, and inspect device telemetry.

The complete two-phrase, three-cold-boot acceptance and video sequence is in
[DEMO_SCRIPT.md](DEMO_SCRIPT.md).

## Current verified state

- The protected serial baseline is commit `01dbb64`, tagged
  `serial-neural-wav-v1`, with three committed power-on cold-boot captures.
- All eight current phrases pass host and physical USB verification.
- A 32-run USB soak preserved eight deterministic PCM hashes with no internal
  heap loss; measured RTF was approximately 0.412–0.444.
- A preliminary physical HTTP request returned a valid chunked WAV.
- The user confirmed two complete phone-played phrases, valid telemetry, and
  no upstream route after each of three cold boots.
- The required backup video was recorded and retained outside the repository.
- Tag `offline-neural-tts-demo-v1` identifies the accepted release and exact
  demonstrated firmware source.

The voice remains intentionally described as intelligible but raspy; this is
not arbitrary-text TTS or a complete voice assistant.
