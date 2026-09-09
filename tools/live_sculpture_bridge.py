#!/usr/bin/env python3
"""Serialize validated browser-triggered HQ captures from one configured ESP32."""
import base64
from datetime import datetime, timezone
import json
from pathlib import Path
import secrets
import threading
import time

import capture_hq
import capture_serial

ROOT = Path(__file__).resolve().parents[1]
_CAPTURE_LOCK = threading.Lock()


class LiveBridgeError(Exception):
    def __init__(self, status, message):
        super().__init__(message)
        self.status = status
        self.message = message


class LiveSculptureBridge:
    def __init__(self, port, output):
        self.port = port
        self.output = Path(output)
        self.serial = None

    def status(self):
        return {"configured": bool(self.port),
                "available": bool(self.port and Path(self.port).exists()),
                "busy": _CAPTURE_LOCK.locked()}

    def close(self):
        if self.serial is not None:
            try:
                self.serial.close()
            except OSError:
                pass
            self.serial = None

    @staticmethod
    def _drain_stale_input(serial):
        deadline = time.monotonic() + 2.0
        while True:
            if not serial.read(4096):
                return
            if time.monotonic() >= deadline:
                raise LiveBridgeError(
                    503, "ESP32 serial output did not become idle; wait for boot to finish and retry."
                )

    @staticmethod
    def _firmware_error(directory):
        try:
            value = json.loads((directory / "error.json").read_text())
        except (OSError, ValueError):
            return None
        message = value.get("error")
        return message if isinstance(message, str) and message else None

    def generate(self, text, observer=None):
        if not _CAPTURE_LOCK.acquire(blocking=False):
            raise LiveBridgeError(409, "ESP32 is busy generating another phrase; retry shortly.")
        directory = None
        try:
            if not self.port or not Path(self.port).exists():
                self.close()
                raise LiveBridgeError(503, "ESP32 unavailable; reconnect the configured USB device.")
            self.output.mkdir(parents=True, exist_ok=True)
            stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S.%fZ")
            directory = self.output / f"{stamp}-{secrets.token_hex(4)}"
            if self.serial is None:
                try:
                    self.serial = capture_serial.open_serial(self.port, 115200)
                    self._drain_stale_input(self.serial)
                except LiveBridgeError:
                    self.close()
                    raise
                except (OSError, capture_serial.CaptureError) as exc:
                    self.close()
                    raise LiveBridgeError(
                        503, "ESP32 unavailable; reconnect the configured USB device."
                    ) from exc
            try:
                arguments = (
                    self.serial, capture_serial, directory, text, b"\n",
                    capture_hq.manifest_hashes(ROOT))
                options = dict(timeout=90, exact=False, diagnostics=False,
                               allow_frame_limit=True)
                if observer is None:
                    result = capture_hq.capture(*arguments, **options)
                else:
                    def forward(event):
                        if event["type"] != "pcm":
                            observer(event)
                            return
                        observer({"type": "pcm", "nonce": event["nonce"],
                                  "offset": event["offset"],
                                  "pcm_base64": base64.b64encode(event["pcm"]).decode("ascii")})
                    result = capture_hq.capture(*arguments, **options, observer=forward)
            except Exception as exc:
                self.close()
                firmware_error = self._firmware_error(directory)
                if firmware_error:
                    raise LiveBridgeError(
                        502, f"ESP32 reported: {firmware_error}; adjust the text and retry."
                    ) from exc
                if isinstance(exc, OSError) or not Path(self.port).exists():
                    raise LiveBridgeError(
                        503, "ESP32 disconnected during capture; reconnect it and retry."
                    ) from exc
                raise LiveBridgeError(
                    502, "ESP32 capture failed validation; retry once after the board is ready."
                ) from exc
            if result["outcome"] == "frame_limit":
                raise LiveBridgeError(
                    422, "Text exceeds the device frame limit; try a shorter phrase."
                )
            begin, end = result["begin"], result["end"]
            metadata = {
                "phrase": begin["phrase"], "nonce": begin["nonce"],
                "firmware_commit": begin["firmware_commit"],
                "sample_rate": begin["sample_rate"], "samples": end["samples"],
                "pcm_crc32": f"{end['pcm_crc32']:08x}",
                "elapsed_us": end["elapsed_us"], "frames": end["frames"],
                "ids": result["ids"],
            }
            audio = base64.b64encode((directory / "audio.wav").read_bytes()).decode("ascii")
            return {"metadata": metadata, "audio_base64": audio}
        except LiveBridgeError:
            raise
        except Exception as exc:
            self.close()
            raise LiveBridgeError(
                500, "Live capture service failed; restart the preview and retry."
            ) from exc
        finally:
            _CAPTURE_LOCK.release()
