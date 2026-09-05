# Sound Sculpture prototype

## Surface brief

- **Mode:** Experience. The captured artifact leads; operational controls sit at its edge.
- **Audience and job:** An engineer or evaluator compares the ESP32-S3 recording while seeing a legible, inspectable representation of the returned WAV.
- **Primary action:** Replay the recorded synthesis sequence, then play the captured WAV.
- **Proof:** The terrain uses the normalized `96 × 32` spectrum computed by the shared player from the actual decoded PCM fixture. Playback position and the scan plane stay linked.
- **Constraint:** The browser is the display and speaker. Speech synthesis and phoneme arrays remain on the ESP32.

## Direction

The interface treats the spectrum as a physical plaster relief on a matte optical bench. Its pale facets and etched ridge lines make the surface readable without decorative color, while the single green plane carries current state. The first viewport is almost entirely the object, so this behaves like an exhibit that can be examined rather than a dashboard that reports charts.

The memorable transition is the synthesis replay: the already captured terrain is reconstructed one time slice at a time and intersected by a scan plane. This timing is explicitly labelled **illustrative replay**. It does not claim to expose live inference frames. Once ready, the plane becomes the audio playhead.

## Source and illustration boundary

- Source-derived: terrain height, shape, duration, playback position, and the decoded audio.
- Illustrative: the paced terrain reveal and its alignment to the three replay stages.
- Fallback before spectrum availability: a deterministic example relief, replaced as soon as the shared engine provides the captured signal.
- Frequency is labelled as relative bins `0–31`; the prototype does not invent a hertz scale without a shared FFT mapping contract.

## Gestures and accessibility

- **Rotate:** one-pointer drag. A short, bounded inertial settle follows release when motion is allowed.
- **Zoom:** two-pointer pinch, mouse wheel, `+` / `−` buttons, or keyboard `+` / `−`.
- **Inspect:** choose Inspect, then tap or drag across the sculpture. Selection seeks without playing, preventing rotation from triggering audio.
- **Audition:** use Audition slice after selecting, double-click in Inspect mode, or press Enter while the canvas is focused.
- **Reset:** Reset button or Home key restores the authored camera.
- Arrow keys rotate in Rotate mode or step through time slices in Inspect mode. The canvas has a text equivalent describing its data mapping and controls.

The renderer owns no animation loop. It returns `true` only while bounded inertia is settling; the shared app schedules frames while working, playing, dirty, or requested. Reduced motion disables inertia, and the shared app pauses drawing while hidden.
