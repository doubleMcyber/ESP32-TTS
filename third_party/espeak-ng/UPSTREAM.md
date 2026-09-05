# Isolated eSpeak-ng G2P vendor snapshot

This directory records an intentionally non-integrated import. Existing project
source, build files, tests, fixtures, and partitions are unchanged.

## Pins

- eSpeak-ng source: commit `4870adfa25b1a32b4361592f1be8a40337c58d6c`
  (`1.52.0`), from the supplied checkout
  `/tmp/esp32-tts-g2p.ApGOeP/espeak-ng`.
- sanoTTS port assets: commit
  `27c912252befc9230ddbba43f49f7b3374bc0436`, from the supplied checkout
  `/tmp/esp32-tts-g2p.ApGOeP/sanotts`.

## Imported paths

The eSpeak source import is limited to the three directories named by the
sanoTTS component README:

```text
components/espeak-ng/libespeak-ng/  <- espeak-ng/src/libespeak-ng/
components/espeak-ng/ucd-tools/     <- espeak-ng/src/ucd-tools/src/
components/espeak-ng/include/       <- espeak-ng/src/include/
```

The component metadata is copied from sanoTTS:

```text
components/espeak-ng/CMakeLists.txt
components/espeak-ng/config.h
```

The local component registration adds an ESP-IDF linker fragment. When
`CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY` is enabled, the fragment places
the linked eSpeak archive's BSS/common state in PSRAM. This keeps the neural
runtime's 163,840-byte static arena in internal RAM while recovering 61,886
bytes of linked internal BSS. No pinned eSpeak C source is modified for memory
placement.

The G2P wrapper and Kristin codepoint map are imported from sanoTTS. The
codepoint map remains byte-identical; the local wrapper hardening is documented
below:

```text
main/g2p/esp_g2p.c
main/g2p/esp_g2p.h
main/g2p/cp_id_table.h
```

The minimal English data bundle is copied with its original layout:

```text
spiffs/en_dict
spiffs/intonations
spiffs/lang/gmw/en*
spiffs/phondata
spiffs/phonindex
spiffs/phontab
spiffs/README.md
```

`third_party/espeak-ng/en_extra` is the local source for bounded word-level
pronunciation overrides compiled into `spiffs/en_dict`. It currently makes
"Marlon" rhotic (`m'A@r-l0n`) without changing the pinned `en` voice or the
pronunciation of surrounding words.

## Intentional SPIFFS patch

The original sanoTTS `patch_speech.py` contains a hard-coded Windows path and
was not imported. The equivalent hunk is recorded in
`components/espeak-ng/speech_spi_fs.patch` and applied to the pinned
`components/espeak-ng/libespeak-ng/speech.c`. It preserves the normal directory
test and additionally accepts `/espeak` when `/espeak/phontab` is readable on
SPIFFS. The unpatched source SHA-256 is
`70584c853082141ae4c1de6254e4601085ea0ca06054fb8055852fb2768a70bf`; the
patched file SHA-256 is
`cff42152830b4fa9edee8c7652bafdf4cbd20686ce64c584f25b496f28d6cd6a`.

## Sizes and checksums

The imported eSpeak directories contain 68 lib files (1,049,585 bytes), 7
ucd-tools files (787,986 bytes), and 14 public/include files (51,641 bytes).
The 14 data payload files total 281,248 bytes.

The following SHA-256 values provide direct checks for the port contract:

```text
components/espeak-ng/CMakeLists.txt  c18dfab9fd3546c5c10293ff054c70b83d2906ff86596b54a473bf9f0cfc1471
components/espeak-ng/linker.lf       910323ae6a4033cccf1b02fa4fd3294f807c9220be599518d7506443a033fadf
components/espeak-ng/config.h        0d3bc88283d2801c350b02dc15daf878e43aa0a161c76703f1e85f1665d1d74b
main/g2p/esp_g2p.c                   e4e25931d6622096e136b6ffb0a391716b63efbd6c06c85043cad08b8ad31517
main/g2p/esp_g2p.h                   4a6192caf43d66ee6bd1d3a1c3e0f58a65b58e62ef0fb079c3e77dc61a67b628
main/g2p/cp_id_table.h               1fea3ccb191d623cbf75d2d56ecdf1223d11cf5c6b2d189ceeb7b9b44e735533
spiffs/en_dict                      3dc23bfa97e21d150d8f3d7b00923e77d8b736fcd6bf2412aedd3dfe3f713a28
spiffs/intonations                   031a105bf6bb2ebcd73a2c579ccfb42469b27266db0078af65ae298fd3588b21
spiffs/lang/gmw/en                   4c8f40ba654a18e2e5d7837f55db5df294eba3a731cd861d421ea52516c16677
spiffs/lang/gmw/en-029               d450cc687501aa1c68466958373f2b3acea7eb7b4be0c4f5d04b02ccaed72b95
spiffs/lang/gmw/en-GB-scotland       adbd70bed8594f2ed878121f49a4bd49a41a6564cd1102fc749f92c72c434617
spiffs/lang/gmw/en-GB-x-gbclan       3d3caf12aa3abeb3e13836dee250e98acff3cd7f08d252559332a6d91bf500c5
spiffs/lang/gmw/en-GB-x-gbcwmd       99136e9688eef0ba1ff874f366ee8dff7090e58bd424aa93d22ee2775f16b8c4
spiffs/lang/gmw/en-GB-x-rp           a305a95506b5deef64faf93428690ddfd14da5f3c3f6a23dd0353ccc563e538a
spiffs/lang/gmw/en-Shaw             11b887abe5b3fa11c2bb760fcf545bdbbd053666869f18c67e6ea9f10facec44
spiffs/lang/gmw/en-US                4c5f247313a4206d2d5b2b411b973a007b0617f0633add363a74717aba8d421c
spiffs/lang/gmw/en-US-nyc            62b13f9a239fee09b8ddc230a171ebdcd0cd2f14c4b198ebe0b6f9682ba2f372
spiffs/phondata                      fe985d7ed428c3b4f187a5b90c016409259dcea5f35614ff2903e2f9cdb1eeb6
spiffs/phonindex                     ddaddb27c8f60d788631f219303fdedc894eed5d0499a6f93187e863a11af423
spiffs/phontab                       d15c42e99a6f792775c281173bbc82c86b490c2d4a939215a1d526768c1db8ce
```

## License notices

`components/espeak-ng/COPYING` and `spiffs/COPYING` preserve the eSpeak-ng
GPL-3.0 text. `components/espeak-ng/COPYING.UCD` and `spiffs/COPYING.UCD`
preserve the Unicode data notice. The Apache and BSD notices shipped by the
eSpeak source snapshot are retained beside the component as
`COPYING.APACHE` and `COPYING.BSD2`.

No integration is performed here. Component registration, SPIFFS partitioning,
task/stack placement, and host/board parity validation remain explicit later
steps.

## Local wrapper hardening

`main/g2p/esp_g2p.c` and `main/g2p/esp_g2p.h` intentionally diverge from the
pinned sanoTTS wrapper/header. The local wrapper now rejects invalid arguments,
requires a practical minimum capacity of five IDs, reports not-ready,
conversion, and capacity failures, treats no mapped phonemes and the 256-clause
guard as conversion failures, and reserves one slot for EOS before every
ID/PAD pair. This prevents silent truncation while preserving voice `en`, IPA
conversion, parenthesized-language stripping, punctuation recovery, and the
157-entry `cp_id_table.h` mapping.

Original imported wrapper/header SHA-256 values were:

```text
esp_g2p.c  f6feddb2eb3fad3c3a5e87ccba9d9f1139668eef7906cca19ada9220f30e19c4
esp_g2p.h  75c914fd98a326f45383e70a901be95734bef12e0ff896b96e022b79a2baa330
```

The hardened SHA-256 values are:

```text
esp_g2p.c  e4e25931d6622096e136b6ffb0a391716b63efbd6c06c85043cad08b8ad31517
esp_g2p.h  4a6192caf43d66ee6bd1d3a1c3e0f58a65b58e62ef0fb079c3e77dc61a67b628
```
