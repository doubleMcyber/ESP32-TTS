#!/usr/bin/env python3
"""Capture and verify a fixed-golden sanoTTS stream from an ESP32-S3."""

from __future__ import annotations

import argparse
import hashlib
import io
import json
import math
import os
from pathlib import Path
import re
import secrets
import select
import struct
import sys
import time
from dataclasses import dataclass
from datetime import datetime, timezone
import wave
import zlib


MAGIC = b"SNT1FRM\0"
HEADER = struct.Struct("<8sBBHIII")
VERSION = 1
FRAME_BEGIN = 1
FRAME_PCM = 2
FRAME_END = 3
FRAME_ERROR = 4
FRAME_STAGE = 5
MAX_PAYLOAD = 4096
SAMPLE_RATE = 22050
CHANNELS = 1
BITS_PER_SAMPLE = 16
MIN_RMS_PCM = 32.0
ESPRESSIF_VID = 0x303A
USB_SERIAL_JTAG_PID = 0x1001

REPO_ROOT = Path(__file__).resolve().parents[1]
FIXTURE_DIR = (
    REPO_ROOT / "third_party" / "sanotts" / "mcu" / "test" / "fixtures" / "en_us_r7"
)
RUNS_DIR = REPO_ROOT / "runs"
REQUIRED_SUMS = {
    "e2e_audio.bin",
    "e2e_durs.bin",
    "e2e_ids.bin",
    "front_q8.bin",
    "model_q8.bin",
}
SHA256_RE = re.compile(r"[0-9a-f]{64}")


class CaptureError(Exception):
    """Base class for expected capture failures."""


class ProtocolError(CaptureError):
    """The framed serial stream is malformed or corrupt."""


class ValidationError(CaptureError):
    """A complete stream failed the fixed-golden contract."""


class DeviceReportedError(CaptureError):
    """The device sent an ERROR frame."""


@dataclass(frozen=True)
class Frame:
    frame_type: int
    seq: int
    payload: bytes


@dataclass(frozen=True)
class Fixture:
    hashes: dict[str, str]
    golden_floats: tuple[float, ...]
    golden_pcm: bytes
    expected_frames: int

    @property
    def expected_samples(self) -> int:
        return len(self.golden_floats)


class FrameParser:
    """Incremental parser that keeps non-frame bytes as a raw serial log."""

    def __init__(self) -> None:
        self._buffer = bytearray()
        self._log = bytearray()
        self._state = "search"
        self._frame_type = 0
        self._seq = 0
        self._payload_len = 0
        self._payload_crc = 0
        self._expected_seq = 0

    @property
    def serial_log(self) -> bytes:
        return bytes(self._log)

    def feed(self, data: bytes) -> list[Frame]:
        if not isinstance(data, bytes):
            raise TypeError("parser input must be bytes")
        self._buffer.extend(data)
        frames: list[Frame] = []

        while True:
            if self._state == "search":
                magic_at = self._buffer.find(MAGIC)
                if magic_at < 0:
                    keep = self._magic_prefix_suffix_length()
                    if keep:
                        self._log.extend(self._buffer[:-keep])
                        del self._buffer[:-keep]
                    else:
                        self._log.extend(self._buffer)
                        self._buffer.clear()
                    break
                self._log.extend(self._buffer[:magic_at])
                del self._buffer[:magic_at]
                self._state = "header"

            if self._state == "header":
                if len(self._buffer) < HEADER.size:
                    break
                (
                    magic,
                    version,
                    frame_type,
                    flags,
                    seq,
                    payload_len,
                    payload_crc,
                ) = HEADER.unpack(self._buffer[: HEADER.size])
                if magic != MAGIC:
                    raise ProtocolError("internal parser desynchronization")
                if version != VERSION:
                    raise ProtocolError(f"unsupported frame version {version}")
                if frame_type not in (
                    FRAME_BEGIN, FRAME_PCM, FRAME_END, FRAME_ERROR, FRAME_STAGE
                ):
                    raise ProtocolError(f"unknown frame type {frame_type}")
                if flags != 0:
                    raise ProtocolError(f"frame {seq} has nonzero flags")
                if seq != self._expected_seq:
                    raise ProtocolError(
                        "frame sequence mismatch: "
                        f"expected {self._expected_seq}, got {seq}"
                    )
                if payload_len > MAX_PAYLOAD:
                    raise ProtocolError(
                        f"frame {seq} payload is {payload_len} bytes; "
                        f"maximum is {MAX_PAYLOAD}"
                    )
                del self._buffer[: HEADER.size]
                self._frame_type = frame_type
                self._seq = seq
                self._payload_len = payload_len
                self._payload_crc = payload_crc
                self._state = "payload"

            if self._state == "payload":
                if len(self._buffer) < self._payload_len:
                    break
                payload = bytes(self._buffer[: self._payload_len])
                del self._buffer[: self._payload_len]
                actual_crc = zlib.crc32(payload) & 0xFFFFFFFF
                if actual_crc != self._payload_crc:
                    raise ProtocolError(
                        f"frame {self._seq} CRC32 mismatch: "
                        f"expected 0x{self._payload_crc:08x}, got 0x{actual_crc:08x}"
                    )
                frames.append(Frame(self._frame_type, self._seq, payload))
                self._expected_seq += 1
                self._state = "search"

        return frames

    def finish(self) -> None:
        if self._state == "search":
            self.flush_outside()
            return
        if self._state == "header":
            raise ProtocolError("stream ended in a truncated frame header")
        raise ProtocolError("stream ended in a truncated frame payload")

    def flush_outside(self) -> None:
        if self._state == "search":
            self._log.extend(self._buffer)
            self._buffer.clear()

    def _magic_prefix_suffix_length(self) -> int:
        limit = min(len(self._buffer), len(MAGIC) - 1)
        for size in range(limit, 0, -1):
            if self._buffer[-size:] == MAGIC[:size]:
                return size
        return 0


class CaptureValidator:
    def __init__(self, nonce: str, fixture: Fixture) -> None:
        self.nonce = nonce
        self.fixture = fixture
        self.begin: dict[str, object] | None = None
        self.end: dict[str, object] | None = None
        self.error: dict[str, object] | None = None
        self._pcm = bytearray()
        self._pcm_frames = 0

    @property
    def complete(self) -> bool:
        return self.end is not None

    @property
    def pcm(self) -> bytes:
        return bytes(self._pcm)

    def accept(self, frame: Frame) -> None:
        if self.end is not None:
            raise ProtocolError(f"frame {frame.seq} follows END")

        if frame.frame_type == FRAME_ERROR:
            self.error = decode_json_object(frame.payload, "ERROR")
            raise DeviceReportedError(
                "device ERROR: " + json.dumps(self.error, sort_keys=True)
            )

        if self.begin is None:
            if frame.frame_type != FRAME_BEGIN or frame.seq != 0:
                raise ProtocolError("the first frame must be BEGIN with sequence 0")
            self.begin = decode_json_object(frame.payload, "BEGIN")
            self._validate_begin()
            return

        if frame.frame_type == FRAME_BEGIN:
            raise ProtocolError("duplicate BEGIN frame")
        if frame.frame_type == FRAME_PCM:
            if not frame.payload or len(frame.payload) % 2:
                raise ProtocolError("PCM frame payload must be nonempty PCM16LE")
            self._pcm.extend(frame.payload)
            self._pcm_frames += 1
            if len(self._pcm) // 2 > self.fixture.expected_samples:
                raise ValidationError("PCM exceeds the fixed-golden sample count")
            return
        if frame.frame_type == FRAME_END:
            self.end = decode_json_object(frame.payload, "END")
            self._validate_end()
            return
        raise ProtocolError(f"unexpected frame type {frame.frame_type}")

    def finalize(self, correlate: bool = False) -> dict[str, object]:
        if self.begin is None:
            raise ValidationError("missing BEGIN frame")
        if self.end is None:
            raise ValidationError("missing END frame")
        if not self._pcm_frames:
            raise ValidationError("no PCM frames received")

        pcm = bytes(self._pcm)
        if pcm == self.fixture.golden_pcm:
            raise ValidationError(
                "device PCM is byte-identical to int16-converted e2e_audio.bin"
            )
        metrics = compute_metrics(pcm)
        if metrics["rms"] < MIN_RMS_PCM:
            raise ValidationError(
                "PCM is silent or near-silent "
                f"(RMS {metrics['rms']:.3f} < {MIN_RMS_PCM})"
            )
        if correlate:
            metrics["golden_correlation"] = pearson_correlation(
                unpack_pcm16(pcm), self.fixture.golden_floats
            )
        return metrics

    def firmware_record(self) -> dict[str, object]:
        record: dict[str, object] = {}
        if self.begin is not None:
            record["begin"] = self.begin
        if self.end is not None:
            record["end"] = self.end
        if self.error is not None:
            record["error"] = self.error
        return record

    def _validate_begin(self) -> None:
        assert self.begin is not None
        begin = self.begin
        required = {
            "nonce",
            "sample_rate",
            "channels",
            "bits_per_sample",
            "expected_samples",
            "input_ids_sha256",
            "front_sha256",
            "model_sha256",
            "firmware_commit",
            "boot_id",
            "reset_reason",
            "arena_bytes",
            "kernel_path",
        }
        require_keys(begin, required, "BEGIN")
        require_string(begin, "nonce")
        if begin["nonce"] != self.nonce:
            raise ValidationError("BEGIN nonce does not match the capture command")
        require_exact_int(begin, "sample_rate", SAMPLE_RATE)
        require_exact_int(begin, "channels", CHANNELS)
        require_exact_int(begin, "bits_per_sample", BITS_PER_SAMPLE)
        require_exact_int(begin, "expected_samples", self.fixture.expected_samples)
        require_sha(begin, "input_ids_sha256", self.fixture.hashes["e2e_ids.bin"])
        require_sha(begin, "front_sha256", self.fixture.hashes["front_q8.bin"])
        require_sha(begin, "model_sha256", self.fixture.hashes["model_q8.bin"])
        require_string(begin, "firmware_commit")
        require_string_or_nonnegative_int(begin.get("boot_id"), "boot_id")
        require_string_or_nonnegative_int(begin.get("reset_reason"), "reset_reason")
        require_int(begin, "arena_bytes", minimum=1)
        require_string(begin, "kernel_path")

    def _validate_end(self) -> None:
        assert self.end is not None
        end = self.end
        required = {
            "nonce",
            "frames",
            "samples",
            "elapsed_us",
            "audio_ms",
            "rtf",
            "pcm_crc32",
            "internal_free_before",
            "internal_free_after",
            "psram_free_before",
            "psram_free_after",
        }
        require_keys(end, required, "END")
        require_string(end, "nonce")
        if end["nonce"] != self.nonce:
            raise ValidationError("END nonce does not match the capture command")
        require_exact_int(end, "frames", self.fixture.expected_frames)
        actual_samples = len(self._pcm) // 2
        require_exact_int(end, "samples", actual_samples)
        if actual_samples != self.fixture.expected_samples:
            raise ValidationError(
                f"sample count mismatch: expected {self.fixture.expected_samples}, "
                f"received {actual_samples}"
            )
        elapsed_us = require_int(end, "elapsed_us", minimum=1)
        audio_ms = require_number(end, "audio_ms", minimum=0.0, exclusive=True)
        rtf = require_number(end, "rtf", minimum=0.0)
        expected_audio_ms = actual_samples * 1000.0 / SAMPLE_RATE
        if not math.isclose(audio_ms, expected_audio_ms, rel_tol=0.001, abs_tol=1.0):
            raise ValidationError(
                f"END audio_ms {audio_ms} disagrees with {expected_audio_ms:.6f}"
            )
        expected_rtf = elapsed_us / (expected_audio_ms * 1000.0)
        if not math.isclose(rtf, expected_rtf, rel_tol=0.01, abs_tol=0.002):
            raise ValidationError(f"END rtf {rtf} disagrees with {expected_rtf:.6f}")
        device_crc = require_int(end, "pcm_crc32", minimum=0, maximum=0xFFFFFFFF)
        actual_crc = zlib.crc32(self._pcm) & 0xFFFFFFFF
        if device_crc != actual_crc:
            raise ValidationError(
                f"END pcm_crc32 mismatch: device 0x{device_crc:08x}, "
                f"host 0x{actual_crc:08x}"
            )
        for key in (
            "internal_free_before",
            "internal_free_after",
            "psram_free_before",
            "psram_free_after",
        ):
            require_int(end, key, minimum=0)


def decode_json_object(payload: bytes, label: str) -> dict[str, object]:
    def reject_duplicates(pairs: list[tuple[str, object]]) -> dict[str, object]:
        result: dict[str, object] = {}
        for key, value in pairs:
            if key in result:
                raise ValueError(f"duplicate key {key!r}")
            result[key] = value
        return result

    def reject_constant(constant: str) -> None:
        raise ValueError(f"non-standard number {constant}")

    try:
        text = payload.decode("utf-8")
        value = json.loads(
            text,
            object_pairs_hook=reject_duplicates,
            parse_constant=reject_constant,
        )
    except (UnicodeDecodeError, json.JSONDecodeError, ValueError) as exc:
        raise ProtocolError(f"malformed {label} JSON: {exc}") from exc
    if not isinstance(value, dict):
        raise ProtocolError(f"{label} payload must be a JSON object")
    return value


def require_keys(value: dict[str, object], keys: set[str], label: str) -> None:
    missing = sorted(keys - value.keys())
    if missing:
        fields = ", ".join(missing)
        raise ValidationError(f"{label} is missing required fields: {fields}")


def require_string(value: dict[str, object], key: str) -> str:
    item = value.get(key)
    if not isinstance(item, str) or not item:
        raise ValidationError(f"{key} must be a nonempty string")
    return item


def require_int(
    value: dict[str, object],
    key: str,
    minimum: int | None = None,
    maximum: int | None = None,
) -> int:
    item = value.get(key)
    if isinstance(item, bool) or not isinstance(item, int):
        raise ValidationError(f"{key} must be an integer")
    if minimum is not None and item < minimum:
        raise ValidationError(f"{key} must be at least {minimum}")
    if maximum is not None and item > maximum:
        raise ValidationError(f"{key} must be at most {maximum}")
    return item


def require_exact_int(value: dict[str, object], key: str, expected: int) -> None:
    actual = require_int(value, key)
    if actual != expected:
        raise ValidationError(f"{key} must be {expected}, got {actual}")


def require_number(
    value: dict[str, object],
    key: str,
    minimum: float,
    exclusive: bool = False,
) -> float:
    item = value.get(key)
    if isinstance(item, bool) or not isinstance(item, (int, float)):
        raise ValidationError(f"{key} must be a finite number")
    number = float(item)
    if not math.isfinite(number):
        raise ValidationError(f"{key} must be a finite number")
    if number < minimum or (exclusive and number == minimum):
        comparison = "greater than" if exclusive else "at least"
        raise ValidationError(f"{key} must be {comparison} {minimum}")
    return number


def require_sha(value: dict[str, object], key: str, expected: str) -> None:
    actual = require_string(value, key)
    if SHA256_RE.fullmatch(actual) is None:
        raise ValidationError(f"{key} must be a lowercase SHA-256 digest")
    if actual != expected:
        raise ValidationError(f"{key} does not match the verified local fixture")


def require_string_or_nonnegative_int(value: object, key: str) -> None:
    if isinstance(value, bool):
        raise ValidationError(f"{key} must be a nonempty string or nonnegative integer")
    if isinstance(value, int) and value >= 0:
        return
    if isinstance(value, str) and value:
        return
    raise ValidationError(f"{key} must be a nonempty string or nonnegative integer")


def load_fixture() -> Fixture:
    sums_path = FIXTURE_DIR / "SHA256SUMS"
    try:
        lines = sums_path.read_text(encoding="ascii").splitlines()
    except OSError as exc:
        raise ValidationError(f"cannot read authoritative {sums_path}: {exc}") from exc

    hashes: dict[str, str] = {}
    for line_number, line in enumerate(lines, 1):
        match = re.fullmatch(r"([0-9a-f]{64})  ([^/]+)", line)
        if match is None:
            raise ValidationError(f"malformed SHA256SUMS line {line_number}")
        digest, name = match.groups()
        if name in hashes:
            raise ValidationError(f"duplicate SHA256SUMS entry for {name}")
        hashes[name] = digest
    missing = sorted(REQUIRED_SUMS - hashes.keys())
    if missing:
        raise ValidationError(f"SHA256SUMS is missing: {', '.join(missing)}")

    for name in sorted(REQUIRED_SUMS):
        path = FIXTURE_DIR / name
        try:
            actual = hashlib.sha256(path.read_bytes()).hexdigest()
        except OSError as exc:
            raise ValidationError(f"cannot read fixture {path}: {exc}") from exc
        if actual != hashes[name]:
            raise ValidationError(f"local fixture checksum mismatch for {name}")

    audio_bytes = (FIXTURE_DIR / "e2e_audio.bin").read_bytes()
    if not audio_bytes or len(audio_bytes) % 4:
        raise ValidationError("e2e_audio.bin is not nonempty float32 data")
    golden_floats = tuple(item[0] for item in struct.iter_unpack("<f", audio_bytes))
    if not all(math.isfinite(sample) for sample in golden_floats):
        raise ValidationError("e2e_audio.bin contains a non-finite sample")
    golden_pcm = struct.pack(
        f"<{len(golden_floats)}h",
        *(float_to_pcm16(sample) for sample in golden_floats),
    )

    durations_bytes = (FIXTURE_DIR / "e2e_durs.bin").read_bytes()
    if not durations_bytes or len(durations_bytes) % 4:
        raise ValidationError("e2e_durs.bin is not nonempty int32 data")
    durations = tuple(item[0] for item in struct.iter_unpack("<i", durations_bytes))
    if any(duration < 0 for duration in durations) or sum(durations) <= 0:
        raise ValidationError("e2e_durs.bin contains invalid durations")
    return Fixture(hashes, golden_floats, golden_pcm, sum(durations))


def float_to_pcm16(sample: float) -> int:
    value = round(sample * 32767.0)
    return max(-32768, min(32767, value))


def unpack_pcm16(pcm: bytes) -> tuple[int, ...]:
    if not pcm or len(pcm) % 2:
        raise ValidationError("PCM data must be nonempty and even-length")
    return tuple(item[0] for item in struct.iter_unpack("<h", pcm))


def compute_metrics(pcm: bytes) -> dict[str, object]:
    samples = unpack_pcm16(pcm)
    sample_count = len(samples)
    rms = math.sqrt(math.fsum(sample * sample for sample in samples) / sample_count)
    peak = max(abs(sample) for sample in samples)
    clipped = sum(sample in (-32768, 32767) for sample in samples)
    return {
        "sample_count": sample_count,
        "duration_seconds": sample_count / SAMPLE_RATE,
        "rms": rms,
        "peak": peak,
        "clipping_percent": clipped * 100.0 / sample_count,
        "sha256": hashlib.sha256(pcm).hexdigest(),
    }


def pearson_correlation(
    samples: tuple[int, ...], golden: tuple[float, ...]
) -> float:
    if len(samples) != len(golden) or not samples:
        raise ValidationError("correlation inputs have different sample counts")
    count = len(samples)
    sum_a = math.fsum(samples)
    sum_b = math.fsum(golden)
    sum_aa = math.fsum(sample * sample for sample in samples)
    sum_bb = math.fsum(sample * sample for sample in golden)
    sum_ab = math.fsum(a * b for a, b in zip(samples, golden))
    covariance = sum_ab - sum_a * sum_b / count
    variance_product = (sum_aa - sum_a * sum_a / count) * (
        sum_bb - sum_b * sum_b / count
    )
    if variance_product <= 0.0:
        raise ValidationError("correlation is undefined for constant audio")
    return covariance / math.sqrt(variance_product)


def write_wav(destination: str | io.BytesIO, pcm: bytes) -> None:
    with wave.open(destination, "wb") as wav_file:
        wav_file.setnchannels(CHANNELS)
        wav_file.setsampwidth(BITS_PER_SAMPLE // 8)
        wav_file.setframerate(SAMPLE_RATE)
        wav_file.writeframes(pcm)


def pack_frame(frame_type: int, seq: int, payload: bytes) -> bytes:
    if len(payload) > MAX_PAYLOAD:
        raise ValueError("self-test frame payload is too large")
    return HEADER.pack(
        MAGIC,
        VERSION,
        frame_type,
        0,
        seq,
        len(payload),
        zlib.crc32(payload) & 0xFFFFFFFF,
    ) + payload


def encode_json(value: dict[str, object]) -> bytes:
    return json.dumps(value, sort_keys=True, separators=(",", ":")).encode("utf-8")


def autodetect_port() -> str:
    try:
        from serial.tools import list_ports
    except ImportError as exc:
        raise CaptureError(
            "pyserial 3.5 is required for live capture; install tools/requirements.txt"
        ) from exc
    matches = [
        port.device
        for port in list_ports.comports()
        if port.vid == ESPRESSIF_VID and port.pid == USB_SERIAL_JTAG_PID
    ]
    if len(matches) != 1:
        found = ", ".join(matches) if matches else "none"
        raise CaptureError(
            "expected exactly one Espressif USB Serial/JTAG port "
            f"(VID 0x{ESPRESSIF_VID:04x}, PID 0x{USB_SERIAL_JTAG_PID:04x}); "
            f"found {len(matches)}: {found}"
        )
    return matches[0]


class MacOSRawSerial:
    """Raw ACM transport that never issues DTR/RTS modem-control ioctls."""

    def __init__(self, port: str, baud: int, timeout: float = 0.25) -> None:
        import termios
        import tty

        speed = getattr(termios, f"B{baud}", None)
        if speed is None:
            raise CaptureError(f"macOS termios does not support baud rate {baud}")
        self._termios = termios
        self._timeout = timeout
        self._fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        try:
            tty.setraw(self._fd, when=termios.TCSANOW)
            attributes = termios.tcgetattr(self._fd)
            attributes[2] |= termios.CLOCAL | termios.CREAD
            attributes[2] &= ~termios.HUPCL
            attributes[2] &= ~getattr(termios, "CRTSCTS", 0)
            attributes[4] = speed
            attributes[5] = speed
            termios.tcsetattr(self._fd, termios.TCSANOW, attributes)
        except Exception:
            os.close(self._fd)
            self._fd = -1
            raise

    def write(self, data: bytes) -> int:
        return os.write(self._fd, data)

    def flush(self) -> None:
        self._termios.tcdrain(self._fd)

    def read(self, size: int) -> bytes:
        readable, _, _ = select.select([self._fd], [], [], self._timeout)
        if not readable:
            return b""
        try:
            return os.read(self._fd, size)
        except BlockingIOError:
            return b""

    def close(self) -> None:
        if self._fd >= 0:
            os.close(self._fd)
            self._fd = -1


def open_serial(port: str, baud: int):
    if sys.platform == "darwin":
        return MacOSRawSerial(port, baud)
    try:
        import serial
    except ImportError as exc:
        raise CaptureError(
            "pyserial 3.5 is required for live capture; install tools/requirements.txt"
        ) from exc
    connection = serial.Serial(
        port=None,
        baudrate=baud,
        timeout=0.25,
        write_timeout=2.0,
        rtscts=False,
        dsrdtr=False,
    )
    connection.dtr = False
    connection.rts = False
    connection.port = port
    try:
        connection.open()
    except Exception:
        connection.close()
        raise
    return connection


def create_run_dir() -> Path:
    timestamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S.%fZ")
    run_dir = RUNS_DIR / timestamp
    run_dir.mkdir(parents=True, exist_ok=False)
    return run_dir


def write_json(path: Path, value: dict[str, object]) -> None:
    rendered = json.dumps(value, indent=2, sort_keys=True) + "\n"
    path.write_text(rendered, encoding="utf-8")


def write_partial_evidence(
    run_dir: Path, parser: FrameParser, validator: CaptureValidator
) -> None:
    parser.flush_outside()
    (run_dir / "serial.log").write_bytes(parser.serial_log)
    firmware = validator.firmware_record()
    if firmware:
        write_json(run_dir / "firmware.json", firmware)


def capture(
    port: str,
    baud: int,
    timeout: float,
    correlate: bool,
    phrase_id: int | None = None,
) -> Path:
    fixture = load_fixture()
    nonce = secrets.token_hex(8)
    parser = FrameParser()
    validator = CaptureValidator(nonce, fixture)
    connection = open_serial(port, baud)
    run_dir: Path | None = None
    try:
        run_dir = create_run_dir()
        suffix = "" if phrase_id is None else f" {phrase_id}"
        command = f"S {nonce}{suffix}\n".encode("ascii")
        if connection.write(command) != len(command):
            raise CaptureError("serial command write was incomplete")
        connection.flush()
        deadline = time.monotonic() + timeout
        while not validator.complete:
            if time.monotonic() >= deadline:
                raise CaptureError(f"capture timed out after {timeout:g} seconds")
            chunk = connection.read(4096)
            if not chunk:
                continue
            for frame in parser.feed(chunk):
                validator.accept(frame)
        parser.finish()
        metrics = validator.finalize(correlate=correlate)
        write_wav(str(run_dir / "audio.wav"), validator.pcm)
        write_json(run_dir / "metrics.json", metrics)
        (run_dir / "serial.log").write_bytes(parser.serial_log)
        write_json(run_dir / "firmware.json", validator.firmware_record())
        return run_dir
    except Exception as exc:
        if run_dir is not None:
            write_partial_evidence(run_dir, parser, validator)
            if isinstance(exc, CaptureError):
                raise CaptureError(f"{exc}; partial evidence: {run_dir}") from exc
        raise
    finally:
        connection.close()


def run_self_test() -> None:
    fixture = load_fixture()
    nonce = "0123456789abcdef"
    samples = tuple(
        ((index * 997) % 20001) - 10000
        for index in range(fixture.expected_samples)
    )
    pcm = struct.pack(f"<{len(samples)}h", *samples)
    begin = {
        "nonce": nonce,
        "sample_rate": SAMPLE_RATE,
        "channels": CHANNELS,
        "bits_per_sample": BITS_PER_SAMPLE,
        "expected_samples": fixture.expected_samples,
        "input_ids_sha256": fixture.hashes["e2e_ids.bin"],
        "front_sha256": fixture.hashes["front_q8.bin"],
        "model_sha256": fixture.hashes["model_q8.bin"],
        "firmware_commit": "0123456789abcdef0123456789abcdef01234567",
        "boot_id": 7,
        "reset_reason": 1,
        "arena_bytes": 327680,
        "kernel_path": "self-test/reference",
    }
    elapsed_us = 500000
    audio_ms = fixture.expected_samples * 1000.0 / SAMPLE_RATE
    end = {
        "nonce": nonce,
        "frames": fixture.expected_frames,
        "samples": fixture.expected_samples,
        "elapsed_us": elapsed_us,
        "audio_ms": audio_ms,
        "rtf": elapsed_us / (audio_ms * 1000.0),
        "pcm_crc32": zlib.crc32(pcm) & 0xFFFFFFFF,
        "internal_free_before": 100000,
        "internal_free_after": 90000,
        "psram_free_before": 1000000,
        "psram_free_after": 950000,
    }

    seq = 0
    pieces = [b"boot: ready\n", pack_frame(FRAME_BEGIN, seq, encode_json(begin))]
    seq += 1
    pieces.append(b"begin accepted\n")
    for offset in range(0, len(pcm), MAX_PAYLOAD):
        pieces.append(pack_frame(FRAME_PCM, seq, pcm[offset : offset + MAX_PAYLOAD]))
        seq += 1
        if offset == MAX_PAYLOAD * 2:
            pieces.append(b"pcm: streaming\n")
    pieces.extend((pack_frame(FRAME_END, seq, encode_json(end)), b"complete\n"))
    stream = b"".join(pieces)

    parser = FrameParser()
    validator = CaptureValidator(nonce, fixture)
    chunk_sizes = (1, 7, 23, 4099, 5, 64)
    offset = 0
    chunk_index = 0
    while offset < len(stream):
        size = chunk_sizes[chunk_index % len(chunk_sizes)]
        for frame in parser.feed(stream[offset : offset + size]):
            validator.accept(frame)
        offset += size
        chunk_index += 1
    parser.finish()
    metrics = validator.finalize(correlate=True)
    expected_log = b"boot: ready\nbegin accepted\npcm: streaming\ncomplete\n"
    if parser.serial_log != expected_log:
        raise AssertionError("self-test did not preserve injected serial logs")
    if metrics["sample_count"] != fixture.expected_samples:
        raise AssertionError("self-test metric sample count is wrong")
    if metrics["sha256"] != hashlib.sha256(pcm).hexdigest():
        raise AssertionError("self-test metric SHA-256 is wrong")
    if not math.isclose(metrics["duration_seconds"], len(samples) / SAMPLE_RATE):
        raise AssertionError("self-test duration is wrong")
    if not isinstance(metrics.get("golden_correlation"), float):
        raise AssertionError("self-test correlation was not calculated")
    print("self-test: valid framed stream and injected logs accepted")

    wav_buffer = io.BytesIO()
    write_wav(wav_buffer, pcm)
    wav_buffer.seek(0)
    with wave.open(wav_buffer, "rb") as wav_file:
        if (
            wav_file.getnchannels() != CHANNELS
            or wav_file.getsampwidth() != BITS_PER_SAMPLE // 8
            or wav_file.getframerate() != SAMPLE_RATE
            or wav_file.getnframes() != len(samples)
            or wav_file.readframes(len(samples)) != pcm
        ):
            raise AssertionError("self-test WAV header or PCM payload is wrong")
    print("self-test: WAV header, PCM payload, and metrics verified")

    corrupt = bytearray(pack_frame(FRAME_PCM, 0, b"\x01\x00"))
    corrupt[-1] ^= 0x01
    corrupt_parser = FrameParser()
    try:
        corrupt_parser.feed(bytes(corrupt))
    except ProtocolError:
        pass
    else:
        raise AssertionError("self-test accepted a CRC-corrupt frame")
    print("self-test: CRC corruption rejected")
    print("self-test: PASS")


def positive_int(value: str) -> int:
    parsed = int(value)
    if parsed <= 0:
        raise argparse.ArgumentTypeError("must be greater than zero")
    return parsed


def positive_float(value: str) -> float:
    parsed = float(value)
    if not math.isfinite(parsed) or parsed <= 0:
        raise argparse.ArgumentTypeError("must be a finite number greater than zero")
    return parsed


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--port", help="serial device; otherwise auto-detect by USB VID/PID"
    )
    parser.add_argument("--baud", type=positive_int, default=115200)
    parser.add_argument(
        "--timeout",
        type=positive_float,
        default=300.0,
        help="overall capture timeout in seconds (default: 300)",
    )
    parser.add_argument(
        "--correlate",
        action="store_true",
        help="add Pearson correlation against e2e_audio.bin to metrics.json",
    )
    parser.add_argument(
        "--self-test",
        action="store_true",
        help="run deterministic offline parser/validator/WAV checks",
    )
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    try:
        if args.self_test:
            run_self_test()
            return 0
        port = args.port or autodetect_port()
        run_dir = capture(port, args.baud, args.timeout, args.correlate)
        print(f"capture verified: {run_dir}")
        return 0
    except (CaptureError, OSError) as exc:
        print(f"capture failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
