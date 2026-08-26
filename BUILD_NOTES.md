# ESP32-TTS build notes

This file records only facts verified during the current physical bring-up. Items
not yet exercised on the attached board are explicitly marked pending.

## Protected board inventory

- Inspection date: 2026-08-26 (Asia/Shanghai)
- USB port: `/dev/cu.usbmodem1101`
- USB identity: Espressif USB JTAG/serial debug unit, VID `0x303a`, PID `0x1001`
- Device MAC: `e4:b0:63:a9:70:a8`
- Chip: ESP32-S3 QFN56, revision v0.2
- CPU/features reported by esptool: dual-core + LP core, 240 MHz, Wi-Fi,
  Bluetooth LE
- Crystal: 40 MHz
- Embedded PSRAM reported by esptool: 2 MB, AP_3v3
- SPI flash: 8 MB, Quad (4 data lines), 3.3 V

The complete pre-project flash was read before any erase or write:

- Local path: `backups/board-e4b063a970a8/flash-before-tts-20260826.bin`
- Exact size: 8,388,608 bytes
- SHA-256: `04bb4fa4a69a83665946aec994914f2e6200ca95dff7c2fe191b365a1a10fc15`
- The raw image is intentionally Git-ignored because unknown existing flash may
  contain private device data.
- Restore command (not run):
  `uvx --from esptool esptool --port /dev/cu.usbmodem1101 write-flash 0x0 backups/board-e4b063a970a8/flash-before-tts-20260826.bin`

The first read at a forced 921600 baud failed at 26.6% with
`Serial data stream stopped: Possible serial noise or corruption.` Esptool
removed the incomplete output. Repeating once at its default baud completed in
48.0 seconds; no flash write or erase occurred.

## Host tools

- Host: Apple silicon (`arm64`), macOS 26.6.1 build 25G76
- Git: 2.55.0
- Python: 3.11.9 (pyenv)
- uv: 0.11.28
- esptool: 5.3.1, invoked ephemerally with `uvx --from esptool`
- CMake: 4.3.4
- Ninja: 1.13.0.git.kitware.jobserver-pipe-1
- Arduino CLI: 1.5.1; no platform cores installed at inventory time
- ESP-IDF: v6.0.2 installed locally; upstream tag resolves to commit
  `7101770dc6db2667b3c477cc31365dd1acd6db4e`
- ESP-NN: component-manager release 1.2.7, pinned by `dependencies.lock`
- ESP-IDF's zsh activation helper aborted once during interpreter shutdown with
  `bool_dealloc`; the same invocation still configured and built successfully.
  This host-only activation anomaly did not affect generated artifacts.

## Firmware and model provenance

- sanoTTS repository: `https://github.com/Ampixa/sanoTTS.git`
- sanoTTS and ESP32-S3 port commit:
  `27c912252befc9230ddbba43f49f7b3374bc0436`
- `front_q8.bin`: 280,288 bytes; SHA-256
  `921b1aea12a3c982ed0aacac2c3c13f2f627797f24203b6bd542c70a7a8964a8`
- `model_q8.bin`: 399,544 bytes; SHA-256
  `e81c2c35572c58b9e94c218866d04acacb316441875ce82cea68bf87c58a7417`
- Upstream regression fixture: 80 Piper IDs, 134 latent frames, 34,304
  samples at 22,050 Hz. The input itself stops mid-word and has no EOS marker,
  so it remains an immutable numerical regression fixture but is not used as
  the audible demo.
- Complete demo phrase: `Please read item one.`; 53 Piper IDs including
  punctuation and EOS; ID SHA-256
  `391054e1d3e41cfc03d13c014cd590e681de55bd5276a6bd7ef77d0e9a7c70e9`.
  The firmware uses the neural duration head (`duration_override=false`).
- Portable-host demo reference: 101 latent frames, 25,856 float32 samples;
  SHA-256
  `dab361079e7edc6a0482344ddaaaa94fb111fb223437b029e4e800cb06c9beec`.
- Vendored host gate: `make -C third_party/sanotts/mcu test`
- Verified host result: correlation 0.989148, `PASS`
- Demonstrated firmware commit: `01dbb64`
- Serial checkpoint tag: `serial-neural-wav-v1`

## N8R2 configuration contract

The build must target exactly 8 MB Quad flash and 2 MB Quad PSRAM. PSRAM is to
run at a supported Quad speed (initially 40 MHz). No Octal-PSRAM configuration
is acceptable.

The first clean ESP-IDF build completed successfully. Generated `sdkconfig`
confirmed ESP32-S3, 240 MHz CPU, 8 MB flash, QIO selection, 40 MHz flash,
2 MB Quad PSRAM at 40 MHz, and native USB Serial/JTAG console. No Octal PSRAM
mode was enabled. ESP-IDF intentionally puts `DIO` in the image header for a
QIO/QOUT build; its bootloader then upgrades flash access to Quad mode.

- Application image: 867,424 bytes (`0xd3c60`)
- Application partition: 8,257,536 bytes (`0x7e0000`)
- Static DIRAM use: 267,257 / 341,760 bytes (78.2%)
- Static arena: 163,840 bytes (`0x28000`), internal DRAM
- Remaining static DIRAM: 74,503 bytes

## Preliminary complete-phrase physical proof

The pre-commit firmware `4ac8976-dirty` was built, flashed, and captured on the
attached board as `runs/20260826T000159.685291Z`. This is preliminary evidence,
not one of the required post-commit cold-boot runs.

- 25,856 PCM16 samples, 22,050 Hz mono, 1.172608 seconds
- Physical-vs-portable-host correlation: 0.999999984
- PCM RMS 1,618.651; peak 9,053; clipping 0%
- Synthesis 746,687 microseconds; real-time factor 0.636775
- Arena peak 162,464 / 163,840 bytes
- Internal free heap before/after: 169,547 / 169,547 bytes
- PSRAM free before/after: 2,095,000 / 2,095,000 bytes
- User listening result: the full phrase was understood and mostly
  intelligible; the voice was very raspy and faded at the end. This quality
  limitation is accepted for the serial checkpoint and remains improvement
  work, not a claim of natural speech.

The exact local build/flash environment is activated with:

```sh
export IDF_TOOLS_PATH="$PWD/.tools/espressif"
source .tools/esp-idf-v6.0.2/export.sh
idf.py build
idf.py -p /dev/cu.usbmodem1101 flash
```

ESP-IDF's activation helper still prints the previously recorded
`bool_dealloc` shutdown error after exporting a usable environment. Both build
and flash complete successfully afterward. Boot, Quad-PSRAM initialization,
streamed synthesis, WAV capture, and the measured heaps above are physically
verified.

## Three-cold-boot serial checkpoint

The exact committed firmware `01dbb64` passed after three separate USB power
removals. Every run reported reset reason `1` (`ESP_RST_POWERON`), a unique
boot ID, the complete phrase contract, predicted neural durations, and the
same accepted PCM SHA-256
`e335c8564c19c12809b317013be019835262f886594b1d283d0f4e849fa15a4d`.

| Run | Boot ID | RTF | Evidence |
| --- | --- | ---: | --- |
| 1 | `bcca4ccec7d40c5a` | 0.637151 | `runs/20260826T001152.946280Z/` |
| 2 | `9bcb37e8d3894f68` | 0.637043 | `runs/20260826T001232.898539Z/` |
| 3 | `0ad0389877294b0e` | 0.636910 | `runs/20260826T001718.306602Z/` |

For all three runs: 25,856 samples, 1.172608 seconds, RMS 1,618.651,
peak 9,053, clipping 0%, correlation 0.999999984, arena peak
162,464 / 163,840 bytes, unchanged internal/PSRAM heap, and a valid mono
22,050 Hz PCM16 WAV. The user understood the complete phrase during the
preliminary playback; the recorded raspy/fading quality limitation still
applies.

## Offline interaction candidate

The current candidate adds a RAM-only WPA2 SoftAP (`ESP32-Neural-TTS`), an
embedded dependency-free browser UI, eight fixed on-device phrase contracts,
chunked PCM16 WAV streaming, post-run metrics, and one synthesis mutex shared
by HTTP and serial. Wi-Fi NVS is disabled. The application image is 1,484,256
bytes with 82% of the app partition free; static DIRAM use is
318,657 / 341,760 bytes, leaving 23,103 bytes.

All eight phrase contracts passed independently on the portable host with the
exact 163,840-byte arena. Durations range from 1.173 to 2.136 seconds; the
longest phrase is `This audio is newly synthesized.` at 184 frames and 47,104
samples. The immutable upstream gate still passes at correlation 0.989148.

A preliminary physical HTTP request returned status 200, `audio/wav`, chunked
transfer encoding, and a valid 51,756-byte WAV for phrase 0. Its PCM SHA-256
was the same accepted `e335c856...15a4d`. This is useful transport proof but
not final acceptance: joining the AP disconnected the Mac from Codex. No more
Mac Wi-Fi changes are permitted while the computer is unattended.

## USB release verification after arena optimization

The non-profile release currently flashed on the board was verified without
changing the Mac network:

| Phrase | Run | Duration | RTF | Arena peak | PCM SHA-256 |
| --- | --- | ---: | ---: | ---: | --- |
| `Please read item one.` | `runs/20260826T012308.038998Z/` | 1.172608 s | 0.447799 | 113,712 | `e335c856...15a4d` |
| `This audio is newly synthesized.` | `runs/20260826T012309.277037Z/` | 2.136236 s | 0.411887 | 143,248 | `7a09fbcb...a5de0` |

Both captures are mono 22,050 Hz PCM16, non-silent, unclipped, and satisfy the
declared phrase hash, frame count, sample count, and CRC. Internal free heap
was stable at approximately 49 KiB and PSRAM free heap remained 2,094,836
bytes. The original serial command remains compatible; an optional phrase ID
now permits USB-only capture of any catalog entry.

The remaining six catalog entries were then captured from the same release
boot (`5c62e4424ddabf52`) in runs `20260826T012104` through
`20260826T012109`. All eight physical captures passed. Across the full set,
RTF ranged from 0.411906 to 0.450134, arena peak ranged from 113,712 to 143,248
bytes, internal free heap settled at 49,011 bytes, and PSRAM remained stable.
The two headline captures above were repeated after commit and report clean
firmware source `serial-neural-wav-v1-2-g7bec2aa`.

A single persistent USB connection then completed a 32-run soak: all eight
phrases repeated for four cycles. Each phrase produced the same PCM SHA-256 on
every cycle, all eight hashes were distinct, RTF ranged from 0.411938 to
0.443580, and internal free heap was exactly 49,011 bytes before and after
every synthesis. The soak created no repository artifacts.

Final phone airplane-mode playback of two different phrases and the required
three cold boots remain pending until the user can perform the physical steps.

## Exact current candidate and audio-quality diagnosis

Commit `acd2b7e` was rebuilt and flashed over USB without changing the Mac
network. The board identified itself as
`serial-neural-wav-v1-6-gacd2b7e`. Post-flash captures
`runs/20260826T013754.300607Z/` and `runs/20260826T013755.087588Z/` verified
the 1.173-second baseline and 2.136-second phrase 5 at RTF 0.450471 and
0.411674, respectively. Both were unclipped and retained their established
PCM hashes.

The baseline's portable float reference and physical PCM16 capture have the
same 50 ms tail envelope, spectral centroid (1,134 Hz), and energy above 4 kHz
(10.18%). Their maximum absolute sample conversion error is 0.00001531 and
correlation is 0.999999984. The final 73 ms is below -30 dB relative to the
loudest 50 ms window in both outputs. Therefore the reported rasp and natural
end decay are present in the portable neural reference; USB framing, WAV
transport, and float-to-PCM16 conversion do not introduce them. Upstream HEAD
was also rechecked and still resolves to the pinned commit
`27c912252befc9230ddbba43f49f7b3374bc0436`; no newer upstream quality fix was
available to adopt.

## Final phone acceptance

On 2026-08-26 the user confirmed completion of all three required cold-boot
cycles from an airplane-mode phone connected only to `ESP32-Neural-TTS`. In
every cycle, `Please read item one.` and `This audio is newly synthesized.`
both played completely, the page showed valid neural-inference telemetry, and
the phone had no upstream internet route. The user also confirmed recording
the required 45--60 second backup video; it is retained outside the repository.

An independent USB capture immediately after that confirmation passed at
`runs/20260826T072449.075632Z/`. It reported reset reason `1`
(`ESP_RST_POWERON`), boot ID `784abd55fc3ece6a`, firmware
`serial-neural-wav-v1-6-gacd2b7e`, stable internal and PSRAM heaps, 25,856
samples at 22,050 Hz, RTF 0.444321, and correlation 0.999999984. The accepted
PCM SHA-256 remained `e335c856...15a4d`.

All firmware build inputs at the final evidence commit are unchanged from
source commit `acd2b7e`. The demonstrated application binary SHA-256 is
`295c0f49e933296fcb23dee4bb0332a0f756e986165e7c1e8fdcb6f27131e2bc`.
Release tag `offline-neural-tts-demo-v1` identifies this accepted state and
records the exact demonstrated source and binary identities.
