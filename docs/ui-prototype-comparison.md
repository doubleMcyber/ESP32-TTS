# Voice loom and sound sculpture prototypes

The original variants started at `b58ef67`. Sound Sculpture has since been
promoted to the main USB browser UI with progressive live generation and the
newer runtime improvements. Voice Loom retains its recorded replay on its
prototype branch. The standalone ESP32 Wi-Fi page remains separate.

The branches are `prototypes/voice-loom` and `prototypes/sound-sculpture`.
`prototypes/ui-comparison` holds their shared playback engine, fixture, and
preview launcher. Sound Sculpture extends the launcher with a live USB bridge.
Use the main checkout to serve the current live comparison; either variant can
also run independently.

## Start the comparison

From the Sound Sculpture checkout with the ESP32 connected by USB:

```sh
python3 tools/preview_ui_prototypes.py \
  --loom-root /path/to/voice-loom-checkout \
  --sculpture-root /path/to/sound-sculpture-checkout \
  --host 0.0.0.0 --port 8766 \
  --serial-port /dev/cu.usbmodem2101 \
  --live-output /private/tmp/sound-sculpture-live
```

Open `http://127.0.0.1:8766/prototypes/` on the host Mac. The root URL opens
Sound Sculpture directly. For iPhone Safari, connect the
phone to the same normal Wi-Fi as the Mac, then open the Mac's LAN address on
port 8766. Do not change the Mac's Wi-Fi or routes. The phone must leave the
isolated ESP32 AP for this comparison. A network that isolates clients may
prevent phone access even when the Mac preview works.

The launcher logs the exact variant file paths it serves. It refuses missing
assets and a port already in use; do not stop an unrelated listener. The default
host is loopback if `--host` is omitted. To run a single variant from its own
checkout, omit the two root arguments.

## Compare the experiences

1. Replay Loom at 1x. In Sculpture, enter `Hello.` and press Generate at 1x.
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
uses this fixture only in Voice Loom. Sound Sculpture clears its previous
terrain, sends your text to the board and grows the relief from incoming PCM.
The progressive firmware reports the output length after acoustic inference;
the plane follows actual received samples. Playback waits for final validation.
See [the progressive design and setup](sound-sculpture-progressive.md).

## Checks

```sh
node tools/prototype_player_test.js
node tools/web_ui_test.js
node --check prototypes/player.js
node --check prototypes/app.js
node --check prototypes/live.js
python3 tools/live_sculpture_bridge_test.py
python3 -m py_compile tools/preview_ui_prototypes.py tools/live_sculpture_bridge.py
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

The subsequent live USB pass generated `Hi.` through the actual API in 11.330
seconds and `Hello.` from desktop and 390-by-844 Safari in about 12.4 seconds.
The browser showed each returned terrain and completed playback. The live
bridge, player and host UI tests passed; independent review covered rejection,
retry, locking and delayed audio activation. [NOTES.md](../NOTES.md) records
the capture nonces and local evidence. Physical iPhone checks remain open.
