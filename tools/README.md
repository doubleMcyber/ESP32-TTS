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

On macOS, capture uses a raw POSIX ACM descriptor and does not issue DTR/RTS
ioctls. This avoids the USB Serial/JTAG chip reset that PySerial can trigger
while opening the native ESP32-S3 port. PySerial remains the VID/PID discovery
backend and the serial transport on other hosts.

Run the hardware-free verification with:

```bash
python3 tools/capture_serial.py --self-test
```
