# ESP32-TTS build notes

This file records only facts verified during the current physical bring-up. Items
not yet exercised on the attached board are explicitly marked pending.

## Protected board inventory

- Inspection date: 2026-08-26 (Asia/Shanghai)
- USB port: `/dev/cu.usbmodem1101`
- USB identity: Espressif USB JTAG/serial debug unit, VID `0x303a`, PID `0x1001`
- Device MAC: `e4:b0:63:a9:70:a8`
- Chip: ESP32-S3 QFN56, revision v0.2
- CPU/features reported by esptool: dual-core + LP core, 240 MHz, Wi-Fi,
  Bluetooth LE
- Crystal: 40 MHz
- Embedded PSRAM reported by esptool: 2 MB, AP_3v3
- SPI flash: 8 MB, Quad (4 data lines), 3.3 V

The complete pre-project flash was read before any erase or write:

- Local path: `backups/board-e4b063a970a8/flash-before-tts-20260826.bin`
- Exact size: 8,388,608 bytes
- SHA-256: `04bb4fa4a69a83665946aec994914f2e6200ca95dff7c2fe191b365a1a10fc15`
- The raw image is intentionally Git-ignored because unknown existing flash may
  contain private device data.
- Restore command (not run):
  `uvx --from esptool esptool --port /dev/cu.usbmodem1101 write-flash 0x0 backups/board-e4b063a970a8/flash-before-tts-20260826.bin`

The first read at a forced 921600 baud failed at 26.6% with
`Serial data stream stopped: Possible serial noise or corruption.` Esptool
removed the incomplete output. Repeating once at its default baud completed in
48.0 seconds; no flash write or erase occurred.

## Host tools

- Host: Apple silicon (`arm64`), macOS 26.6.1 build 25G76
- Git: 2.55.0
- Python: 3.11.9 (pyenv)
- uv: 0.11.28
- esptool: 5.3.1, invoked ephemerally with `uvx --from esptool`
- CMake: 4.3.4
- Ninja: 1.13.0.git.kitware.jobserver-pipe-1
- Arduino CLI: 1.5.1; no platform cores installed at inventory time
- ESP-IDF: pending installation/pinning

## Firmware and model provenance

- sanoTTS repository and commit: pending authoritative upstream inspection
- ESP32-S3 port commit: pending
- `front_q8.bin` SHA-256 and size: pending
- `model_q8.bin` SHA-256 and size: pending
- Firmware commit/tag: pending physical neural-WAV checkpoint

## N8R2 configuration contract

The build must target exactly 8 MB Quad flash and 2 MB Quad PSRAM. PSRAM is to
run at a supported Quad speed (initially 40 MHz). No Octal-PSRAM configuration
is acceptable. These settings remain pending firmware/runtime verification.
