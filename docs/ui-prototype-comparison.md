# Voice loom and sound sculpture prototypes

Both branches start at `b58ef67`, the accepted memory-clock/cache improvement
checkpoint. The production page, firmware, and model are unchanged. These are
browser prototypes for choosing the next visual direction before instrumenting
live synthesis.

The branches are `prototypes/voice-loom` and `prototypes/sound-sculpture`.
`prototypes/ui-comparison` holds their shared playback engine, fixture, and
preview launcher. Both visual branches contain the same shared files, so each
can also be run independently.

## Start the comparison

From a checkout containing the shared launcher:

```sh
python3 tools/preview_ui_prototypes.py \
  --loom-root /path/to/voice-loom-checkout \
  --sculpture-root /path/to/sound-sculpture-checkout \
  --host 0.0.0.0 --port 8766
```

Open `http://127.0.0.1:8766/` on the host Mac. For iPhone Safari, connect the
phone to the same normal Wi-Fi as the Mac, then open the Mac's LAN address on
port 8766. Do not change the Mac's Wi-Fi or routes. The phone must leave the
isolated ESP32 AP for this comparison. A network that isolates clients may
prevent phone access even when the Mac preview works.

The launcher logs the exact variant file paths it serves. It refuses missing
assets and a port already in use; do not stop an unrelated listener. The default
host is loopback if `--host` is omitted. To run a single variant from its own
checkout, omit the two root arguments.

## Compare the experiences

1. Run each at 1x once; use the same speed for a fair comparison.
2. Watch the transition into playback. The audio should start without waiting
   for the finishing animation.
3. Try play/pause, restart, drag while playing, and audition a selected slice.
   Restart should include the full beginning of "Hello."
4. Explore the loom's inspection controls and the sculpture's rotation/zoom.
5. Try a narrow phone viewport and reduced motion. Check that controls remain
   understandable and the page can still scroll outside the scene.

The shared player uses one Web Audio buffer, controls seek ownership while
dragging, and derives playback position from the audio clock. This is a proposed
improvement for the reported iPhone Safari seek delay, not a claim that the
physical phone issue has already been resolved.

## What is measured

`prototypes/fixtures/hello.wav` contains the unchanged PCM from the physical
`normal-acceptance/hello-1` capture at firmware
`offline-neural-tts-demo-v1-12-gcc39597`. It has 22,720 mono samples at 16 kHz,
CRC32 `9652986c`, and 1.42 seconds of audio. The recorded run took 12.350823
seconds: 4.750712 seconds in the acoustic stage and 7.477824 seconds in the
vocoder. Metadata and the raw PCM SHA-256 are in `hello.json`.

The browser validates WAV format, count, sample rate, and CRC before enabling
playback. The waveform and spectral surface derive from those samples. Text/ID
spacing, intermediate ribbons, and the timing of individual frame reveals are
illustrative choreography, not a recorded internal tensor trace. The preview
does not execute TTS and must not be used as evidence of live inference.

## Checks

```sh
node tools/prototype_player_test.js
node tools/web_ui_test.js
node --check prototypes/player.js
node --check prototypes/app.js
python3 -m py_compile tools/preview_ui_prototypes.py
git diff --check
```

Visual review must use the actual bound preview URL. A fake AudioContext test
covers playback state transitions; it cannot establish physical iPhone latency.

## Verification on 2026-09-06

The player test and existing host UI test passed. Independent runtime review
covered cancellation during audio activation, repeated seek, slice endpoints
across speed changes, preserved browser navigation state, error recovery and
cleanup. The three calculated-time assertions use a user-approved tolerance
below one nanosecond; fixture integrity checks remain exact.

Native Safari review used the comparison server on port 8766. Both 390-by-844
layouts were inspected and corrected. Both replays completed. Loom marking,
reduced motion and audition, plus Sculpture inspection, rotation, zoom and
restart were exercised. A Loom audition advanced from 0.782875 to 1.202875
seconds, its intended 0.42-second slice. Desktop Loom was also inspected.

Physical iPhone touch/audio latency and access from the phone have not yet been
verified. Light-mode visual review remains open after Web Inspector clipboard
timeouts. The implemented themes follow the system preference.
