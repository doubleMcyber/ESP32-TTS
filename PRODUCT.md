# Product

<!-- impeccable:product-schema 1 -->

## Platform

web

## Users

The primary user is an engineer or evaluator operating a live ESP32-S3 neural
speech demonstration from a nearby phone or Mac. They type bounded English
text or start from a proven phrase, hear the returned WAV, and inspect measured device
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
opens the board's local page, enters printable ASCII text of at most 96 bytes,
and plays a mono PCM16 WAV synthesized for that request: 16 kHz in HQ text
mode or 22.05 kHz for a legacy preset.

## Capabilities and Constraints

- Exact target: ESP32-S3 DevKitC-1 N8R2, 8 MB Quad flash, 2 MB Quad PSRAM at
  40 MHz.
- The interface must have no external fonts, scripts, CDNs, analytics, or
  network requests.
- A pinned eSpeak-ng en-US frontend converts HQ text to Kokoro IDs on the
  ESP32. HQ output is limited to 184 frames (1.84 seconds); `Hello.` is its
  qualified preset. The eight legacy presets retain their fixed Piper IDs.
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
