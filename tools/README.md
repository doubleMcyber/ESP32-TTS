# Serial capture

Install the sole host dependency and capture the fixed-golden checkpoint:

```bash
python3 -m pip install -r tools/requirements.txt
python3 tools/capture_serial.py --correlate
```

The utility auto-detects exactly one Espressif USB Serial/JTAG device with VID
`0x303a` and PID `0x1001`. Use `--port /dev/cu.usbmodem…` to select a device
explicitly. A successful run writes `audio.wav`, `metrics.json`, `serial.log`,
and `firmware.json` beneath a UTC-stamped directory in `runs/`. `rms` and
`peak` in `metrics.json` are PCM16 amplitude values; `sha256` covers the raw
PCM bytes stored in the WAV data chunk.

Run the hardware-free verification with:

```bash
python3 tools/capture_serial.py --self-test
```
