# Progressive Sound Sculpture

Sound Sculpture follows real audio production on the USB-connected ESP32.
The browser first waits for speech preparation. Once acoustic inference finishes,
the board reports the predicted output length. The vocoder then generates PCM
in blocks, and each received block extends the visible terrain. Play and slice
audition become available after the complete recording passes validation.

The partial shape represents received audio, not intermediate neural tensors.
Its progress describes samples formed out of the predicted total. It does not
predict how much wall-clock time remains. Before audio is available, the page
shows the actual stage without fabricating a waveform.

## Run

From this branch, keep the ESP32 connected to the Mac by USB:

```sh
python3 tools/serve_ui.py \
  --host 0.0.0.0 --port 8766 \
  --serial-port /dev/cu.usbmodem2101 \
  --live-output /private/tmp/sound-sculpture-progressive-runs
```

Use the attached board's actual USB port. Open `/` on that server.
The previous `/sculpture/` address remains an alias for the main UI.
The phone uses the Mac's LAN address and network. No Mac network changes or
cloud service are needed. Enter `Hello.` and press Generate, then inspect or
play the completed relief. Inputs remain limited to 96 printable ASCII
characters and at most 294 frames, or 2.94 seconds of audio.

This requires the progressive firmware from this branch. Older firmware still
returns valid recordings, but the page waits for completion instead of claiming
to show waveform production live. The native ESP32 HTTP page retains its
buffered response behavior.

## Data and validation

The serial transaction is BEGIN, acoustic-complete STAGE, PCM blocks, then END.
The new stage frame uses the existing framing CRC and sequence checks and carries
the request nonce, frame count, sample count and measured acoustic duration.
The first PCM blocks arrive during vocoder computation. The full float output
buffer and synthesis arithmetic are preserved; the callback sends each completed
1,280-sample block, followed by the remaining tail.

The preview POST streams newline-delimited JSON when the browser requests it.
Partial audio is provisional. Final acceptance still checks model hashes,
request identity, sample count, aggregate CRC, non-silence and stack headroom.
A failed or truncated capture clears the partial terrain. If the browser leaves,
the server continues consuming the device transaction before releasing its lock.

The terrain uses 96 time slices and 32 frequency bins on a fixed scale.
Each slice appears only when its analysis window is available. Earlier sections
keep their position and height as later audio arrives. The green plane follows
the received audio boundary and becomes the playhead after validation.

## Verification

Run the repository's full firmware validation plus the progressive capture,
bridge and UI tests. Physical acceptance must show multiple PCM arrivals before
END and a waveform identical to the accepted buffered output. Browser review
must observe a partial relief while the device is still working. Host simulations
alone do not establish either physical timing or iPhone playback latency.

On September 8, firmware `189edd6` passed physical HQ acceptance. Hello produced
18 PCM blocks, starting around 4.74 seconds and finishing around 11.80 seconds.
Its audio matched the buffered reference byte for byte. Safari showed the relief
at 0.24 seconds formed, 0.72 seconds formed, and completion, including in its
390 by 844 responsive viewport. Actual iPhone playback latency remains unverified.
