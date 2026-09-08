# Offline neural TTS demo

## Current HQ acceptance procedure

The current interface offers bounded HQ text at 16 kHz and the original eight
legacy presets at 22.05 kHz. Read HQ byte, ID, and frame limits from the device
catalog; a text that meets the byte limit can still exceed its predicted frames.
The historical cold-boot results below qualify only the named legacy release.

1. Follow the phone setup below, leaving the Mac on its normal network.
2. In HQ mode, synthesize `Hello.` and confirm complete playback. Expected
   output is 142 frames, 22,720 samples, and CRC32 2521995372.
3. Check the actual firmware commit, sample rate, cache reservation, and SIMD
   label. Record synthesis time; do not reuse a prior build’s measurement.
4. Drag the waveform slider while playing. Playback must not overwrite the
   dragged position; release should perform one seek. Test keyboard seeking.
5. Start another request, cancel the browser wait, and retry. Cancel does not
   stop firmware computation; a retry may report busy until the worker finishes.
6. From a second client, request synthesis while the first is running. Verify
   prompt 409, then disconnect and retry after completion.
7. Switch to legacy and play two different presets, then return to HQ.
8. Record all results after each of three cold boots. Do not mark these steps
   passed based on host stubs or the historical table below.

Serial checks: `python3 tools/capture_hq.py --port PORT`, followed by all eight
`tools/capture_phrase.py` IDs. Use a heap-diagnostic build and the dedicated
`--heap-diagnostics` capture to check retained worker allocations. Whole-device
free heap is an observation, not an exact-equality leak gate.

## Historical accepted legacy procedure

### Legacy claim

This ESP32-S3 runs sanoTTS's neural duration, acoustic, and waveform decoder
locally. Each click synthesizes a new 22.05 kHz mono PCM16 WAV. The phone is
only the selector, display, and speaker. Input is an explicit eight-phrase
on-device lookup table, not arbitrary English. No cloud, browser TTS,
browser-side inference, prerecorded speech, or concatenated recordings are
used. The current voice is intelligible but raspy and can fade at phrase ends.

## One-time phone setup

1. Leave the Mac on its normal internet connection; do not join the ESP32 AP
   from the Mac.
2. Enable airplane mode on the phone, then re-enable Wi-Fi only. Confirm
   cellular data remains disabled.
3. Connect to Wi-Fi `ESP32-Neural-TTS` with password `neuraltts`.
4. Open `http://192.168.4.1/` in the phone browser.
5. Confirm the page states that phrases are constrained and the phone is only
   the keyboard/display/speaker.

## Required three-cold-boot acceptance

Repeat this complete sequence three times:

1. Disconnect and reconnect ESP32 USB power; wait for the AP to return.
2. Reconnect the phone to `ESP32-Neural-TTS` if it did not reconnect itself,
   then reload `http://192.168.4.1/`.
3. Select `Please read item one.` and tap **Synthesize and play**.
4. Observe `PHONEMIZING` → `NEURAL INFERENCE` → `WAV READY`, play the WAV,
   and confirm the full phrase is audible.
5. Record the displayed samples, synthesis time, audio duration, RTF, internal
   SRAM before/after, PSRAM before/after, and firmware commit.
6. Select `This audio is newly synthesized.`, synthesize, play it, and confirm
   the second phrase differs and is complete.
7. Confirm the phone still shows airplane mode with Wi-Fi enabled only for the
   ESP32 AP. The firmware itself has no station interface or upstream route.

| Cold boot | First phrase audible | Second phrase audible | Telemetry valid | Offline confirmed |
| --- | --- | --- | --- | --- |
| 1 | pass (user-confirmed) | pass (user-confirmed) | pass (user-confirmed) | pass (user-confirmed) |
| 2 | pass (user-confirmed) | pass (user-confirmed) | pass (user-confirmed) | pass (user-confirmed) |
| 3 | pass (user-confirmed) | pass (user-confirmed) | pass (user-confirmed) | pass (user-confirmed) |

Acceptance was confirmed by the user on 2026-08-26 after completing the full
sequence above. Both phrases played completely after every cold boot, the
displayed telemetry was valid, and the airplane-mode phone had no upstream
route. The per-run screen values are retained in the backup video rather than
manually transcribed here.

Stop and preserve evidence if any WAV is truncated, either phrase is missing,
the page fails to return to ready, retained worker allocations grow after warmup,
or the phone obtains an upstream route. Record global heap changes separately.

## 45–60 second backup video

Status: recorded (user-confirmed; retained outside this repository).

1. Show airplane mode and the `ESP32-Neural-TTS` Wi-Fi connection.
2. Show the local `192.168.4.1` page and its constrained-input/offline claim.
3. Synthesize and play `Please read item one.` while the state sequence and
   telemetry remain visible.
4. Select and play `This audio is newly synthesized.`.
5. Finish on the telemetry panel showing model sizes, heaps, duration, RTF,
   firmware commit, and the scalar/SIMD/dual-core path indicators.

Do not claim natural speech quality, arbitrary text support, or a complete
voice assistant.
