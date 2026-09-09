# Sound Sculpture prototype

## Surface brief

- **Mode:** Experience. The captured artifact leads; operational controls sit at its edge.
- **Audience and job:** An engineer or evaluator compares the ESP32-S3 recording while seeing a legible, inspectable representation of the returned WAV.
- **Primary action:** Enter a short phrase and Generate on the USB-connected ESP32, then play and inspect the returned WAV.
- **Proof:** The terrain uses a `96 × 32` spectrum of the incoming PCM on a fixed −72 to 0 dBFS scale. The plane follows received audio, then playback position.
- **Constraint:** The browser is the display and speaker. Speech synthesis and phoneme arrays remain on the ESP32.

## Direction

The interface treats the spectrum as a physical plaster relief on a matte optical bench. Its pale facets and etched ridge lines make the surface readable without decorative color, while the single green plane carries current state. The first viewport is almost entirely the object, so this behaves like an exhibit that can be examined rather than a dashboard that reports charts.

After acoustic inference reports the output length, real PCM blocks extend the relief while the vocoder works. The time grid and height scale remain fixed. Partial geometry is provisional; playback unlocks after full validation. The plane follows the received audio boundary, then becomes the playhead. See [the progressive design](sound-sculpture-progressive.md).

## Source and illustration boundary

- Source-derived: terrain height, shape, duration, playback position, and the decoded audio.
- Measured progress: received PCM samples divided by the reported total. This does not predict remaining wall-clock time.
- Before spectrum availability: an empty plinth. A failed generation never loads the saved fixture.
- Frequency is labelled as relative bins `0–31`; the prototype does not invent a hertz scale without a shared FFT mapping contract.

## Gestures and accessibility

- **Rotate:** one-pointer drag. A short, bounded inertial settle follows release when motion is allowed.
- **Zoom:** two-pointer pinch, mouse wheel, `+` / `−` buttons, or keyboard `+` / `−`.
- **Inspect:** choose Inspect, then tap or drag across the sculpture. Selection seeks without playing, preventing rotation from triggering audio.
- **Audition:** use Audition slice after selecting, double-click in Inspect mode, or press Enter while the canvas is focused.
- **Reset:** Reset button or Home key restores the authored camera.
- Arrow keys rotate in Rotate mode or step through time slices in Inspect mode. The canvas has a text equivalent describing its data mapping and controls.

The renderer owns no animation loop. It returns `true` only while bounded inertia is settling; the shared app schedules frames while working, playing, dirty, or requested. Reduced motion disables inertia, and the shared app pauses drawing while hidden.

## Live connection

Run the launcher from this branch with `--serial-port /dev/cu.usbmodem2101`
(use the attached board's actual port). The Mac forwards text through the
HQ serial protocol; synthesis remains on the ESP32. Progressive growth requires
the firmware from this branch; older firmware retains buffered playback.
The phone connects to the Mac preview, not the board's isolated access point.
The complete launch command is in [the comparison guide](ui-prototype-comparison.md).

Requests accept 1–96 printable ASCII characters. The firmware also limits
phoneme IDs and output to 294 frames, at most 2.94 seconds. Start with `Hello.`
or `Hi.`. A phrase that exceeds the model limit returns an instruction to shorten
it. One request runs at a time, including when its browser disconnects.

The bridge checks the fresh nonce, echoed phrase, firmware, model hashes,
frame sequence, sample count and CRC using the existing capture validators.
The browser verifies the returned WAV again. Captures remain under
`--live-output` (default `runs/sound-sculpture-live`); no cloud service is used.
