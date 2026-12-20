# ESP32-S3 offline neural speech

This repository runs neural speech synthesis on an ESP32-S3 DevKitC-1 N8R2.
The board creates a local Wi-Fi access point and returns a freshly generated
mono PCM16 WAV. HQ mode uses an on-device eSpeak-ng English frontend,
width-64 acoustic model, and FARGAN vocoder at 16 kHz. Legacy mode preserves
eight fixed sanoTTS phrases at 22.05 kHz. The browser supplies the controls,
display, and speaker.

Runtime operation uses no cloud service, browser speech synthesis, browser
WASM inference, prerecorded sentence, or upstream internet connection. This
is constrained neural TTS. HQ accepts up to 96 printable ASCII bytes, 80 IDs,
and 294 generated frames (2.94 seconds). `Hello.` is the qualified HQ preset;
longer text can exceed the frame limit even within the byte limit. The eight
legacy presets use their original IDs and durations. HQ remains slower than
real time. The current clock/cache experiment reduced Hello synthesis from
19.33 to 12.35 seconds with byte-identical audio. See the
[experiment record](docs/improvement-experiments.md) for measurements and limits.

## Main UI: Sound Sculpture

Sound Sculpture is the default browser interface. It grows a spectral terrain
from real PCM blocks as the USB-connected ESP32 synthesizes your text, then
enables playback and slice inspection after the recording passes validation.

With this branch's firmware on the board, keep USB connected and run:

```sh
python3 -m pip install -r tools/requirements.txt
python3 tools/serve_ui.py --serial-port /dev/cu.usbmodem2101 --host 0.0.0.0
```

Replace the serial port with your board's port. Open `http://127.0.0.1:8766/`
on the Mac, or `http://<Mac-LAN-IP>:8766/` from a phone on the same network.
Enter `Hello.` and press **Generate**. Keep the Mac running for the USB bridge.
Generation needs no internet connection. The existing `/sculpture/` link also
works; `/prototypes/` lists the views available in this checkout.

This main UI uses the Mac's USB bridge. The standalone ESP32 Wi-Fi interface
described below remains available with its existing buffered waveform response.
See [progressive generation](docs/sound-sculpture-progressive.md) for the data
contract and measured hardware/browser acceptance.

Voice Loom and the earlier comparison remain in the private repository's
`prototypes/voice-loom` and `prototypes/ui-comparison` branches. To serve a Loom
checkout alongside the main UI, add `--loom-root /path/to/loom-checkout
--sculpture-root .` to the command above.

## Exact target

- ESP32-S3 DevKitC-1 N8R2, dual-core 240 MHz
- 8 MB Quad flash at 80 MHz
- 2 MB Quad PSRAM at 80 MHz; Octal PSRAM is disabled
- ESP-IDF 6.0.2 and ESP-NN 1.2.7
- 163,840-byte internal-SRAM inference arena
- Native USB Serial/JTAG for the independent capture path

Current blob checksums and provenance are in [the model manifest](main/model/manifest.json).
Clock/cache measurements are in [the experiment record](docs/improvement-experiments.md).
[BUILD_NOTES.md](BUILD_NOTES.md) preserves the earlier legacy bring-up results.

## Build and flash

Activate the pinned local ESP-IDF installation used during bring-up:

```sh
export IDF_TOOLS_PATH="$PWD/.tools/espressif"
source .tools/esp-idf-v6.0.2/export.sh
idf.py reconfigure build
idf.py -p PORT flash
```

For a fresh environment, install ESP-IDF 6.0.2 first. The component manifest
and `dependencies.lock` pin ESP-NN 1.2.7. The custom `partitions.csv` contains
one factory application partition, an eSpeak SPIFFS data partition, and no OTA
slots. Replace `PORT` with the connected ESP32 serial device. Release models
live under `main/model/`; neither `runs/` nor an existing build directory is
required. Configuration verifies artifact sizes and SHA-256 hashes against
`main/model/manifest.json`. Experimental spectral probes are off by default;
enable explicitly with `idf.py -DSNT_ENABLE_SPECTRAL_PROBE=ON build`.

Fresh builds select the measured mixed HQ cache, with profiling disabled.
Existing `sdkconfig` files retain their old clock settings: select 80 MHz for
both flash and PSRAM in `idf.py menuconfig` to match these defaults. Existing
experiment build directories can also retain CMake overrides. To select the
current cache explicitly, use:

```sh
idf.py -DSNT_HQ_FARGAN_PROFILE=OFF -DSNT_HQ_FARGAN_Q8_TILE=ON \
  -DSNT_HQ_FARGAN_Q8_RESIDENT=ON -DSNT_HQ_FARGAN_FLOAT_CACHE_LIMIT=20560 build
```

The ESP-IDF activation helper on the verified Mac prints a known
`bool_dealloc` shutdown error after exporting a usable environment. The build
and flash commands still complete and verify their written hashes.

## Verify without changing Mac Wi-Fi

Install the sole Python host dependency, run hardware-free checks, then capture
the physical board over USB:

```sh
python3 -m pip install -r tools/requirements.txt
python3 tools/validate.py
python3 tools/capture_demo.py \
  --port /dev/cu.usbmodem1101 --timeout 90 --correlate
python3 tools/capture_phrase.py 5 \
  --port /dev/cu.usbmodem1101 --timeout 90
```

Accepted runs contain `audio.wav`, `metrics.json`, `firmware.json`, and the raw
`serial.log` beneath `runs/<UTC timestamp>/`. The legacy validator checks
framing, CRC, phrase and model hashes, sample count, WAV format, RMS, peak,
clipping, and optional correlation.

## Standalone ESP32 Wi-Fi demonstration

Do not switch the Mac away from its normal network while Codex is running.
Use a phone for the isolated AP test:

1. Enable airplane mode, then re-enable phone Wi-Fi only.
2. Join `ESP32-Neural-TTS` with password `neuraltts`.
3. Open `http://192.168.4.1/`.
4. Choose HQ text (`Hello.`) or Legacy presets, then tap **Synthesize and play**.
5. Observe the inference states, play the WAV, and inspect device telemetry.

The complete two-phrase, three-cold-boot acceptance and video sequence is in
[DEMO_SCRIPT.md](DEMO_SCRIPT.md).

## Accepted legacy release history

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

These physical results describe the accepted legacy release. They do not
validate later HQ or request-handling changes. See `NOTES.md` for the current
implementation's checks and outstanding device acceptance.


## September 8 audit follow-up

The repair pass separates HQ's 294-frame ceiling from legacy's 184 frames,
checks the shipped resident cache under sanitizers, and adds browser timeout,
cancel-wait, and drag handling. See [the findings and remaining work](docs/audit-followup.md).
Host gates and the physical four-phrase benchmark pass. Conditional acoustic
SRAM plus checked USB transport gives the committed normal build a Hello median
of 11.692 seconds versus
12.267 seconds on this session’s baseline, with identical PCM. Device and
heap-validation receipts are in NOTES.md; live phone/AP checks remain pending.

`SNT_HQ_FARGAN_FLOAT_ROWS4` is an OFF-by-default loop experiment. Its unsanitized
Apple Clang `-O2` direct comparison is not byte-identical, despite passing the
sanitized check. Do not enable it as a qualified speed improvement without
checking target PCM and timing. Its two completed device Hello runs were
slower than the baseline; the incomplete sweep is retained in the evidence. Resident prefixes above 22,352 bytes are rejected
to preserve at least 208 bytes of q8 SIMD staging.

## Licence

GPL-3.0. See [NOTICE.md](NOTICE.md) for credits to eSpeak-ng, sanoTTS (Ampixa), Kokoro-82M and Opus FARGAN, and [browser/](browser/) for the WebAssembly build.
