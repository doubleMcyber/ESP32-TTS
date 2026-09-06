#!/usr/bin/env python3
"""Offline contract checks for the live sculpture bridge."""
import base64
import json
from pathlib import Path
import tempfile

import live_sculpture_bridge as live
import preview_ui_prototypes as preview


class FakeSerial:
    def __init__(self, reads=()):
        self.closed = False
        self.reads = list(reads)
        self.read_calls = 0

    def read(self, size):
        assert size == 4096
        self.read_calls += 1
        return self.reads.pop(0) if self.reads else b""

    def close(self):
        self.closed = True


def expect_status(status, action):
    try:
        action()
    except live.LiveBridgeError as exc:
        assert exc.status == status, (exc.status, exc.message)
        return exc.message
    raise AssertionError(f"expected HTTP {status}")


def main():
    original_open = live.capture_serial.open_serial
    original_capture = live.capture_hq.capture
    original_hashes = live.capture_hq.manifest_hashes
    original_monotonic = live.time.monotonic
    try:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            port, output = root / "usb", root / "runs"
            port.touch()
            serial, opened, captured = FakeSerial([b"stale partial boot output"]), [], []

            def open_serial(found_port, baud):
                opened.append((found_port, baud))
                return serial

            def capture(connection, transport, directory, text, ending, hashes,
                        timeout, exact, diagnostics, allow_frame_limit):
                assert (connection, transport, text, ending, hashes) == (
                    serial, live.capture_serial, "Fresh words.", b"\n", {"verified": True})
                assert (timeout, exact, diagnostics, allow_frame_limit) == (90, False, False, True)
                directory.mkdir()
                (directory / "audio.wav").write_bytes(b"RIFFfresh")
                captured.append(directory)
                return {
                    "outcome": "audio", "ids": [1, 2, 3],
                    "begin": {"phrase": text, "nonce": "0123456789abcdef",
                              "firmware_commit": "abc123", "sample_rate": 16000},
                    "end": {"samples": 4, "pcm_crc32": 0x1234ABCD,
                            "elapsed_us": 99, "frames": 2},
                }

            live.capture_serial.open_serial = open_serial
            live.capture_hq.capture = capture
            live.capture_hq.manifest_hashes = lambda root: {"verified": True}
            bridge = live.LiveSculptureBridge(str(port), output)
            result = bridge.generate("Fresh words.")
            assert result == {
                "metadata": {"phrase": "Fresh words.", "nonce": "0123456789abcdef",
                             "firmware_commit": "abc123", "sample_rate": 16000,
                             "samples": 4, "pcm_crc32": "1234abcd", "elapsed_us": 99,
                             "frames": 2, "ids": [1, 2, 3]},
                "audio_base64": base64.b64encode(b"RIFFfresh").decode("ascii")}
            bridge.generate("Fresh words.")
            assert opened == [(str(port), 115200)] and len(captured) == 2
            assert serial.read_calls == 2 and serial.reads == []

            live._CAPTURE_LOCK.acquire()
            try:
                expect_status(409, lambda: bridge.generate("Fresh words."))
                assert bridge.status()["busy"] is True
                port.unlink()
                expect_status(409, lambda: bridge.generate("Fresh words."))
                assert serial.closed is False
            finally:
                live._CAPTURE_LOCK.release()
            expect_status(503, lambda: bridge.generate("Fresh words."))
            assert serial.closed and bridge.serial is None

            port.touch()
            def frame_limit(*args, **kwargs):
                args[2].mkdir()
                return {"outcome": "frame_limit"}
            live.capture_hq.capture = frame_limit
            expect_status(422, lambda: bridge.generate("Fresh words."))

            def early_error(*args, **kwargs):
                directory = args[2]
                directory.mkdir()
                (directory / "error.json").write_text(json.dumps({"error": "model not ready"}))
                raise live.capture_hq.AcceptanceError("terminal result arrived without BEGIN")
            live.capture_hq.capture = early_error
            message = expect_status(502, lambda: bridge.generate("Fresh words."))
            assert "model not ready" in message and serial.closed

            assert preview.local_request({"Host": "localhost:8766"})
            assert preview.local_request({"Host": "192.168.4.2:8766",
                                          "Origin": "http://192.168.4.2:8766"})
            assert not preview.local_request({"Host": "preview.example:8766"})
            assert not preview.local_request({"Host": "8.8.8.8:8766"})
            assert not preview.local_request({"Host": "localhost:8766",
                                              "Origin": "https://evil.example"})

            noisy = FakeSerial()
            noisy.read = lambda size: b"continuous boot output"
            live.capture_serial.open_serial = lambda found_port, baud: noisy
            ticks = iter([0.0, 0.5, 1.0, 2.0])
            live.time.monotonic = lambda: next(ticks)
            noisy_bridge = live.LiveSculptureBridge(str(port), output)
            message = expect_status(503, lambda: noisy_bridge.generate("Fresh words."))
            assert "did not become idle" in message and noisy.closed
    finally:
        live.capture_serial.open_serial = original_open
        live.capture_hq.capture = original_capture
        live.capture_hq.manifest_hashes = original_hashes
        live.time.monotonic = original_monotonic
    print("live_sculpture_bridge_test: capture, metadata, lock, and errors PASS")


if __name__ == "__main__":
    main()
