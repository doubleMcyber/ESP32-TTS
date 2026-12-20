# Licence and credits

Copyright 2026 Marlon Moenius.

This repository is free software under the GNU General Public License,
version 3 ([LICENSE](LICENSE)). That covers the firmware sources, the browser
build in [browser/](browser/), the scripts, and the HQ model weights I trained
(the width-64 acoustic model and the low-rank FARGAN vocoder export). The
combined firmware and the in-browser WebAssembly build are distributed under
GPL-3.0 because they include the GPL-3.0 components below.

Third-party parts keep their own licences:

| Part | Where | Licence |
| --- | --- | --- |
| [eSpeak-ng](https://github.com/espeak-ng/espeak-ng) English front end | `components/espeak-ng` | GPL-3.0-or-later, see `components/espeak-ng/COPYING` |
| [sanoTTS](https://github.com/Ampixa/sanoTTS) (Ampixa), commit `27c9122`: MCU engine, phoneme mapping, and the `voices-v1` Kristin 745k int8 model used by the eight legacy phrases | `third_party/sanotts` | GPL-3.0, see `third_party/sanotts/LICENSE` and `UPSTREAM.md` |
| [Kokoro-82M](https://huggingface.co/hexgrad/Kokoro-82M) (hexgrad), Heart voice: the teacher whose output trained the HQ acoustic model | training only, no Kokoro weights are included | Apache-2.0 |
| [Opus](https://github.com/xiph/opus) FARGAN (Xiph.Org and contributors): architecture and the checkpoint the HQ vocoder was adapted from | weights in `main/model/hq/vocoder` | BSD-3-Clause, see [LICENSES/opus-BSD-3-Clause.txt](LICENSES/opus-BSD-3-Clause.txt) |
| [Emscripten](https://github.com/emscripten-core/emscripten) runtime and musl libc, browser build only | linked into the WebAssembly | MIT / NCSA, musl MIT |

The browser build in `browser/` compiles the same firmware translation units,
models, and dictionary for WebAssembly, replacing SPIFFS and the audio sink with
in-memory buffers and the Xtensa matrix kernel with portable C. It matches the
board's input data and C pipeline; it is not bit-identical to the board on
every input.
