# Vendored sanoTTS subset

This directory contains the minimum upstream files required for the portable
MCU golden gate and ESP32-S3 port.

- Upstream: `https://github.com/Ampixa/sanoTTS.git`
- Commit: `27c912252befc9230ddbba43f49f7b3374bc0436`
- License: GPL-3.0; see `LICENSE`
- Imported paths: `mcu/{include,src}`, the host and ESP32-S3 port shims, the
  `en_us_r7` immutable fixture, and its host golden test
- Deliberately omitted: training code, browser/WASM builds, full espeak-ng
  firmware, unrelated MCU ports, packages, and prerecorded web assets

Verify the immutable model contract and portable pipeline from the repository
root:

```sh
cd third_party/sanotts/mcu/test/fixtures/en_us_r7
shasum -a 256 -c SHA256SUMS
cd ../../../../../..
make -C third_party/sanotts/mcu test
```

The two model blobs here are byte-identical to the upstream `voices-v1`
Kristin 745k int8 MCU release package. The golden `e2e_audio.bin` is retained
only for host/device correlation checks; firmware must synthesize PCM from the
IDs and model weights and must never return that file as audio.
