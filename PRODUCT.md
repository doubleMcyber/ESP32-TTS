# Product

<!-- impeccable:product-schema 1 -->

## Platform

web

## Users

The primary user is an engineer or evaluator operating a live ESP32-S3 neural
speech demonstration from a nearby phone or Mac. They select a supported
phrase, start synthesis, hear the returned WAV, and inspect measured device
telemetry.

## Product Purpose

Prove that an ESP32-S3 N8R2 executes a genuine neural duration, acoustic, and
waveform-decoder speech stack locally and returns newly synthesized audio with
no internet connection.

## Positioning

The ESP32 performs every neural inference stage. The browser supplies only the
controls, display, and speaker; it performs no phonemization or speech
synthesis.

## Operating Context

The ESP32 creates its own Wi-Fi access point. A phone or Mac connects directly,
opens the board's local page, selects one of at least eight constrained phrases,
and plays a 22.05 kHz mono PCM16 WAV synthesized for that request.

## Capabilities and Constraints

- Exact target: ESP32-S3 DevKitC-1 N8R2, 8 MB Quad flash, 2 MB Quad PSRAM at
  40 MHz.
- The interface must have no external fonts, scripts, CDNs, analytics, or
  network requests.
- Supported text comes from an explicit on-device phrase-to-Piper-ID table.
- The device must reject unsupported or overlong inputs before inference.
- The existing native-USB serial neural-WAV checkpoint remains available.
- No cloud, browser TTS, browser WASM inference, prerecorded audio, or
  concatenative playback may satisfy the demonstration.

## Evidence on Hand

- Three accepted cold-boot serial runs are preserved under `runs/` and
  summarized in `BUILD_NOTES.md`.
- The exact serial checkpoint is commit `01dbb64`, tagged
  `serial-neural-wav-v1`.
- Model provenance, blob checksums, device inventory, memory use, and measured
  latency are recorded in `BUILD_NOTES.md`.
- No user testimonials, marketing benchmarks, or naturalness claims exist and
  none should be invented.

## Product Principles

- Device truth over presentation.
- Offline behavior must be visible and testable.
- Constrained input must be stated plainly.
- Every displayed number must come from firmware or a pinned build constant.
- Preserve the last physically passing checkpoint before expanding scope.

## Accessibility & Inclusion

The local page must remain usable by keyboard, expose clear focus and error
states, maintain WCAG AA text contrast, and avoid relying on color alone for
state.
