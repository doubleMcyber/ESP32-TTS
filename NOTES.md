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
