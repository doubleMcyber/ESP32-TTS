# Browser build

Source for the in-browser version of this synthesizer: `bridge.c` (browser host:
in-memory files, bounded PCM16 output, portable matrix kernel), `build.py`
(Emscripten 4.0.23 build that checks every input against the board manifest),
and `verify.mjs` (phoneme-ID, rejection, repeat and checksum checks).

`build.py` expects to run from a site checkout that holds this repository at
`vendor/ESP32-TTS/` and Emscripten at `review/tmp/r2/emsdk-4.0.23/`:

```sh
python3 tools/voice/build.py   # writes engine.wasm, engine.mjs
node tools/voice/verify.mjs
```

The published build was made from firmware revision
`efb6eba2ae874e1e3b7596d4e46abac594eaa514`. Licence: GPL-3.0, see
[../NOTICE.md](../NOTICE.md).
