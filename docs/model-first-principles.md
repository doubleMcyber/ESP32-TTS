# ESP32-S3 TTS model and architecture from first principles

## The shortest correct mental model

The device runs a deterministic program whose behavior is parameterized by learned numbers:

```text
speech = algorithm(text, learned_weights, temporary_state)
```

- The **algorithm** is the C code: loops, convolutions, rounding, bounds checks, buffer allocation, and WAV packing.
- The **learned weights** are constants exported after model training and embedded in flash.
- The **temporary state** contains activations, predicted durations, recurrent memory, and generated samples for one utterance.

Nothing learns on the ESP32. Given identical inputs, artifacts, and arithmetic, inference should produce identical output.

## The current posted-text path

```text
HTTP text
   ↓
eSpeak pronunciation rules
   ↓
Kokoro phoneme IDs
   ↓
HQ acoustic model
   ├─ predicts duration
   └─ predicts vocoder features
   ↓
FARGAN recurrent vocoder
   ↓
floating-point waveform
   ↓
PCM16 samples + WAV container
```

The HTTP worker selects this route by calling `esp_g2p_text_to_kokoro_ids()` followed by `snt_run_ids_hq()`. See [`run_worker_job`](../main/web.c#L304).

## 1. Text admission

Before invoking speech code, the HTTP handler bounds and validates the request. It hands accepted work to a dedicated worker through semaphores. This keeps expensive inference off the HTTP server task and ensures only one shared job is active. See [`run_worker_job`](../main/web.c#L304).

First principle: reject cheap invalid states before allocating memory or running large numbers of multiply-add operations.

## 2. Graphemes become phonemes

Written letters are not model inputs. The pronunciation of a word can depend on context, and spelling alone does not describe its sound.

eSpeak-ng applies English pronunciation rules and produces IPA code points. The adapter then performs explicit IPA rewrites and looks each resulting symbol up in the Kokoro vocabulary table. See [`kokoro_phonemize_span`](../main/g2p/esp_g2p.c#L157).

This stage is algorithmic rather than neural:

```text
"hello" → pronunciation rules → IPA symbols → integer IDs
```

The ID mapping is a semantic ABI. If an integer meant one phoneme during training but the firmware assigns it another, inference can still succeed: it selects the wrong embedding row and produces incorrect speech without a runtime error.

## 3. IDs become vectors

A neural network cannot directly operate on a symbolic phoneme. Each ID selects an **embedding**: a learned vector representing how that token behaves acoustically.

The acoustic runtime combines the embedding with authored position and utterance-length features, then projects the result into its internal representation. See [`hq_acoustic_predict`](../main/hq_acoustic.c#L258).

Conceptually:

```text
embedding = learned_table[token_id]
token_state = weighted_sum(embedding, position, utterance_length)
```

A weighted sum is the basic neural primitive:

```text
output[row] = Σ input[column] × weight[row,column]
```

Biases shift the result. Nonlinear functions let stacked layers represent more than one large linear transformation.

## 4. Convolutions add context

Speech sounds depend on neighboring phonemes. A convolution lets each token inspect a local temporal neighborhood.

The acoustic model runs residual convolution blocks with increasing dilation. Dilation spaces the convolution taps apart, allowing a small kernel to observe progressively wider context without requiring a huge dense layer. See [`residual_blocks`](../main/hq_acoustic.c#L195).

A residual block adds its transformation back to its input:

```text
next = current + scale × transform(current)
```

This preserves an easy information path while allowing the model to learn refinements.

## 5. The duration head creates time

A token sequence has no waveform duration yet. The model therefore predicts how long each token should last.

The duration head:

1. Applies a convolution to contextual token vectors.
2. Applies a nonlinear activation.
3. Produces one duration value per token.
4. Converts the logarithmic prediction back with `expm1`.
5. Rounds and clamps it.
6. Rejects the utterance if expansion would exceed the frame budget.

See [`hq_acoustic_predict`](../main/hq_acoustic.c#L306).

The important separation is:

```text
phoneme identity ≠ phoneme duration
```

The same vowel can retain its identity while being spoken quickly or slowly.

## 6. Token time becomes frame time

After durations are known, the model expands token representations across acoustic frames.

For each output frame, the code determines:

- Which token owns this moment.
- Where the moment lies inside that token.
- Where it lies inside the utterance.
- How long the owning token is.

That information passes through another residual convolution stack and becomes the conditioning vector consumed by the vocoder. See [`hq_acoustic_predict`](../main/hq_acoustic.c#L323).

Reproduce the relevant declared dimensions with:

```sh
rg -n 'HQ_ACOUSTIC_(CHANNELS|WIDTH|VOCAB)|HQ_FARGAN_(FEATURES|FRAME_SAMPLES)' \
  main/hq_acoustic.h main/hq_fargan.h
```

## 7. FARGAN turns acoustic descriptions into samples

The acoustic model describes what the voice should do at each frame. It does not directly produce a WAV file.

FARGAN is a recurrent neural vocoder. It consumes acoustic features while maintaining short-term state representing recent waveform behavior. Its implementation contains frame conditioning, pitch-period extraction, factorized dense layers, gated linear units, recurrent gated units, pitch memory, a learned waveform head, and deemphasis. See [`period_from_features`](../main/hq_fargan.c#L163) and [`run_subframe`](../main/hq_fargan.c#L228).

Why recurrence? A waveform sample is strongly related to preceding samples. Rather than generating every instant independently, the vocoder carries state forward:

```text
new_state, samples = vocoder(features, previous_state, pitch_memory)
```

That state is temporary. `hq_fargan_synthesize()` clears it at the beginning of every utterance, so one request should not leak voice state into the next. See [`hq_fargan_synthesize`](../main/hq_fargan.c#L359).

## 8. Quantization makes the model practical

Model weights normally use floating-point values. Storing every weight that way consumes more flash bandwidth and memory.

This implementation stores many weights as signed bytes and keeps floating-point scales separately:

```text
real_weight ≈ integer_weight × row_scale
```

The acoustic model multiplies floating activations by byte weights and rescales each output row. See [`linear`](../main/hq_acoustic.c#L154).

FARGAN also quantizes selected activations. Integer products accumulate into a wider integer accumulator, then return to floating point using the scale. On ESP32-S3, the inner matrix-vector operation calls the LX7-oriented assembly kernel. See [`dense_quantized`](../main/hq_fargan.c#L125).

Quantization trades representational precision for smaller artifacts, less memory traffic, and faster packed arithmetic. Its main quality risks are clipping, coarse rounding, and badly calibrated scales.

## 9. Samples become a WAV

FARGAN returns floating-point waveform samples. The shared callback scales each sample, rounds it, clips overflow, and stores a signed PCM sample. See [`float_pcm_callback`](../main/main.c#L166).

The web worker buffers those samples in PSRAM and writes a RIFF/WAVE header after synthesis succeeds. See [`run_worker_job`](../main/web.c#L342).

A WAV is a container:

```text
WAV = format header + PCM sample bytes
```

Changing the header can repair playback metadata, but it cannot repair raspiness already present in the PCM.

## Where everything lives

- Learned acoustic and vocoder artifacts are embedded into the application image by [`main/CMakeLists.txt`](../main/CMakeLists.txt).
- `snt_run_ids_hq()` allocates acoustic scratch, feature storage, vocoder state, and the temporary float waveform as one aligned PSRAM allocation. See [`snt_run_ids_hq`](../main/main.c#L376).
- A synthesis mutex gives one utterance exclusive ownership of the runtime. See [`snt_run_ids_hq`](../main/main.c#L390).
- The completed HTTP WAV is buffered separately in PSRAM. See [`snt_web_start`](../main/web.c#L621).

The older internal SRAM arena belongs primarily to the legacy stored-phrase sanoTTS path, not the current HQ HTTP workspace.

## Why there are multiple model routes

The repository contains intentionally distinct systems:

- **Posted text:** eSpeak → Kokoro IDs → HQ acoustic model → FARGAN.
- **Stored phrase:** compiled legacy IDs → duration/acoustic spectral student → iSTFT.
- **Serial Kristin experiment:** float front end → wider-activation quantized decoder → framed serial PCM.

The selection is explicit in `run_worker_job()`: stored jobs call `snt_run_phrase()`, while posted text calls `snt_run_ids_hq()`. Kristin is entered through the serial command loop. See [`run_worker_job`](../main/web.c#L315) and [`app_main`](../main/main.c#L744).

This distinction matters because performance, memory, output quality, and golden-test conclusions from one route cannot automatically be attributed to another.

## Suggested reading order in the source

1. [`main/web.c`](../main/web.c): begin at `run_worker_job` to see route selection.
2. [`main/g2p/esp_g2p.c`](../main/g2p/esp_g2p.c): follow text through IPA into Kokoro IDs.
3. [`main/main.c`](../main/main.c): inspect `snt_run_ids_hq` for ownership, allocation, timing, and callbacks.
4. [`main/hq_acoustic.c`](../main/hq_acoustic.c): read `hq_acoustic_predict` from IDs through durations into frame features.
5. [`main/hq_fargan.c`](../main/hq_fargan.c): read `condition_frame`, `gru`, `run_subframe`, and `hq_fargan_synthesize`.
6. Return to [`main/main.c`](../main/main.c) and [`main/web.c`](../main/web.c) to follow float samples into PCM16 and WAV bytes.

For the interactive version, open [`architecture.html`](architecture.html) and select **Machine map → Posted text · HQ**.
