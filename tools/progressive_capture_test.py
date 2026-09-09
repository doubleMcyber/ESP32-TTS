#!/usr/bin/env python3
"""Offline checks for provisional HQ PCM capture and NDJSON adaptation."""
import base64
import io
import json
from pathlib import Path
import struct
import tempfile
import zlib

import capture_hq
import capture_serial
import live_sculpture_bridge as live
import preview_ui_prototypes as preview


NONCE = "0123456789abcdef"
TEXT = "Progressive words."
HASHES = {field: character * 64 for field, character in zip(capture_hq.HASH_FIELDS, "abcde")}
PCM = struct.pack("<1600h", *((index % 4000) - 2000 for index in range(1600)))


class ScriptedSerial:
    def __init__(self, chunks):
        self.chunks = list(chunks)
        self.end_returned = False
        self.command = None

    def write(self, command):
        self.command = command
        return len(command)

    def flush(self):
        pass

    def read(self, size):
        assert size == 4096
        if not self.chunks:
            return b""
        label, data = self.chunks.pop(0)
        if label == "end":
            self.end_returned = True
        return data


def packed(kind, seq, value):
    payload = value if isinstance(value, bytes) else capture_serial.encode_json(value)
    return capture_serial.pack_frame(kind, seq, payload)


def metadata(progressive=True):
    value = {
        "nonce": NONCE, "phrase": TEXT, "kernel_path": capture_hq.KERNEL,
        "sample_rate": 16000, "channels": 1, "bits_per_sample": 16,
        "expected_samples": 0, "id_count": 3, "firmware_commit": "test",
        "boot_id": "fedcba9876543210", **HASHES,
    }
    if progressive is not None:
        value["progressive_pcm"] = progressive
    return value


def stage(**changes):
    return {"nonce": NONCE, "stage": "acoustic_complete", "frames": 10,
            "samples": 1600, "elapsed_us": 1234, **changes}


def ending(**changes):
    return {
        "nonce": NONCE, "id_count": 3, "frames": 10, "samples": 1600,
        "pcm_crc32": zlib.crc32(PCM) & 0xffffffff, "elapsed_us": 9876,
        **{key: 1 for key in capture_hq.GLOBAL_KEYS}, **changes,
    }


def fragmented(label, data):
    sizes = (1, 2, 7, 19, 61, 257)
    result, offset, index = [], 0, 0
    while offset < len(data):
        size = sizes[index % len(sizes)]
        result.append((label, data[offset:offset + size]))
        offset += size
        index += 1
    return result


def stream(begin=None, stages=(), blocks=(PCM[:2560], PCM[2560:]), end=None):
    begin = metadata() if begin is None else begin
    end = ending() if end is None else end
    sequence = 0
    chunks = [("data", b"SNT HQ_IDS 1 2 3\n")]
    chunks += fragmented("data", packed(capture_serial.FRAME_BEGIN, sequence, begin))
    sequence += 1
    for value in stages:
        chunks += fragmented("data", packed(capture_serial.FRAME_STAGE, sequence, value))
        sequence += 1
    for block in blocks:
        chunks += fragmented("data", packed(capture_serial.FRAME_PCM, sequence, block))
        sequence += 1
    chunks += [("end", packed(capture_serial.FRAME_END, sequence, end)),
               ("tail", b"SNT SERIAL stack_free_min=20000\n")]
    return chunks


def capture(root, name, chunks, observer=None, allow_frame_limit=False):
    serial = ScriptedSerial(chunks)
    result = capture_hq.capture(
        serial, capture_serial, root / name, TEXT, b"\n", HASHES,
        timeout=1, exact=False, diagnostics=False, observer=observer,
        allow_frame_limit=allow_frame_limit)
    assert serial.command == f"H {NONCE} {TEXT}\n".encode("ascii")
    return serial, result


def expect_failure(root, name, chunks, contains):
    try:
        capture(root, name, chunks)
    except (capture_hq.AcceptanceError, capture_serial.ProtocolError) as exc:
        assert contains in str(exc), str(exc)
        return
    raise AssertionError(f"accepted invalid progressive stream: {name}")


def capture_checks(root):
    events = []
    serial = ScriptedSerial(stream(stages=(stage(),)))

    def observe(event):
        assert not serial.end_returned, "provisional event arrived after END was read"
        events.append(event)

    result = capture_hq.capture(
        serial, capture_serial, root / "progressive", TEXT, b"\n", HASHES,
        timeout=1, exact=False, diagnostics=False, observer=observe)
    assert result["accepted"] and result["outcome"] == "audio"
    assert [event["type"] for event in events] == ["begin", "stage", "pcm", "pcm"]
    assert events[0] == {"type": "begin", "metadata": metadata()}
    assert events[1] == {"type": "stage", **stage()}
    assert [(event["offset"], event["pcm"]) for event in events[2:]] == [
        (0, PCM[:2560]), (1280, PCM[2560:])]
    receipts = [json.loads(line) for line in
                (root / "progressive/event-timing.ndjson").read_text().splitlines()]
    assert [item["event"] for item in receipts] == [
        "begin", "stage", "pcm", "pcm", "end", "accepted"]
    assert all(item["provisional"] for item in receipts[:-1])
    assert receipts[-1]["provisional"] is False

    old_events = []
    _, old_result = capture(root, "old-firmware",
                            stream(begin=metadata(None), stages=()), old_events.append)
    assert old_result["accepted"]
    assert [event["type"] for event in old_events] == ["begin", "pcm", "pcm"]

    limit_events = []
    limit_chunks = [("data", b"SNT HQ_IDS 1 2 3\n"),
                    ("data", packed(capture_serial.FRAME_BEGIN, 0, metadata())),
                    ("end", packed(capture_serial.FRAME_ERROR, 1,
                                   {"nonce": NONCE, "error": "HQ frame limit"})),
                    ("tail", b"SNT SERIAL stack_free_min=20000\n")]
    _, limit_result = capture(root, "early-frame-limit", limit_chunks,
                              limit_events.append, allow_frame_limit=True)
    assert limit_result["outcome"] == "frame_limit"
    assert [event["type"] for event in limit_events] == ["begin"]

    invalid_begin_events = []
    try:
        capture(root, "invalid-begin",
                stream(begin={**metadata(), "kernel_path": "wrong"}, stages=(stage(),)),
                invalid_begin_events.append)
    except capture_hq.AcceptanceError as exc:
        assert "BEGIN kernel_path" in str(exc) and not invalid_begin_events
    else:
        raise AssertionError("invalid BEGIN reached observer")

    expect_failure(root, "missing-stage", stream(stages=()), "before STAGE")
    expect_failure(root, "unadvertised-stage",
                   stream(begin=metadata(None), stages=(stage(),)), "requires advertised")
    expect_failure(root, "wrong-stage-nonce",
                   stream(stages=(stage(nonce="f" * 16),)), "nonce")
    expect_failure(root, "wrong-stage-name",
                   stream(stages=(stage(stage="vocoder"),)), "name")
    for name, changed, message in (
        ("zero-frames", {"frames": 0, "samples": 0}, "frames"),
        ("too-many-frames", {"frames": 295, "samples": 47200}, "frames"),
        ("sample-mismatch", {"samples": 1599}, "samples"),
        ("elapsed-zero", {"elapsed_us": 0}, "elapsed_us"),
    ):
        expect_failure(root, name, stream(stages=(stage(**changed),)), message)
    expect_failure(root, "duplicate-stage", stream(stages=(stage(), stage())), "placement")
    expect_failure(root, "overflow",
                   stream(stages=(stage(frames=9, samples=1440),)), "exceeds STAGE")
    expect_failure(root, "end-disagreement",
                   stream(stages=(stage(),), end=ending(frames=11)), "disagrees with STAGE")
    expect_failure(root, "aggregate-crc",
                   stream(stages=(stage(),), end=ending(pcm_crc32=0)), "END PCM CRC")

    corrupt = bytearray(packed(capture_serial.FRAME_PCM, 2, PCM))
    corrupt[-1] ^= 1
    corrupt_chunks = [("data", b"SNT HQ_IDS 1 2 3\n"),
                      ("data", packed(capture_serial.FRAME_BEGIN, 0, metadata())),
                      ("data", packed(capture_serial.FRAME_STAGE, 1, stage())),
                      ("data", bytes(corrupt))]
    expect_failure(root, "pcm-crc", corrupt_chunks, "CRC32 mismatch")
    sequence_chunks = [("data", b"SNT HQ_IDS 1 2 3\n"),
                       ("data", packed(capture_serial.FRAME_BEGIN, 0, metadata())),
                       ("data", packed(capture_serial.FRAME_STAGE, 2, stage()))]
    expect_failure(root, "stage-sequence", sequence_chunks, "sequence mismatch")
    partial_limit = [("data", b"SNT HQ_IDS 1 2 3\n"),
                     ("data", packed(capture_serial.FRAME_BEGIN, 0, metadata())),
                     ("data", packed(capture_serial.FRAME_STAGE, 1, stage())),
                     ("data", packed(capture_serial.FRAME_ERROR, 2,
                                     {"nonce": NONCE, "error": "HQ frame limit"}))]
    expect_failure(root, "late-frame-limit", partial_limit, "followed progressive")


class EmptySerial:
    def read(self, size):
        return b""

    def close(self):
        pass


def bridge_checks(root):
    port = root / "usb"
    port.touch()
    original_open = live.capture_serial.open_serial
    original_capture = live.capture_hq.capture
    original_hashes = live.capture_hq.manifest_hashes
    observed = []
    try:
        live.capture_serial.open_serial = lambda found, baud: EmptySerial()
        live.capture_hq.manifest_hashes = lambda repo: HASHES

        def fake_capture(*args, observer=None, **kwargs):
            directory, text = args[2], args[3]
            directory.mkdir()
            (directory / "audio.wav").write_bytes(b"RIFFaudio")
            observer({"type": "begin", "metadata": metadata()})
            observer({"type": "stage", **stage()})
            observer({"type": "pcm", "nonce": NONCE, "offset": 0, "pcm": b"\x01\x00"})
            return {"outcome": "audio", "ids": [1, 2, 3], "begin": metadata(),
                    "end": ending()}

        live.capture_hq.capture = fake_capture
        bridge = live.LiveSculptureBridge(str(port), root / "runs")
        result = bridge.generate(TEXT, observer=observed.append)
        assert [event["type"] for event in observed] == ["begin", "stage", "pcm"]
        assert observed[-1] == {"type": "pcm", "nonce": NONCE, "offset": 0,
                               "pcm_base64": base64.b64encode(b"\x01\x00").decode("ascii")}
        assert result["metadata"]["samples"] == 1600 and result["audio_base64"]

        def rejected_frame_limit(*args, **kwargs):
            directory = args[2]
            directory.mkdir()
            (directory / "error.json").write_text(
                json.dumps({"nonce": NONCE, "error": "HQ frame limit"}))
            raise capture_hq.AcceptanceError("HQ frame limit followed progressive audio data")

        live.capture_hq.capture = rejected_frame_limit
        try:
            bridge.generate(TEXT)
        except live.LiveBridgeError as exc:
            assert exc.status == 502
        else:
            raise AssertionError("rejected frame limit was reported as accepted input limit")
    finally:
        live.capture_serial.open_serial = original_open
        live.capture_hq.capture = original_capture
        live.capture_hq.manifest_hashes = original_hashes


class Connection:
    def __init__(self):
        self.timeout = None

    def settimeout(self, value):
        self.timeout = value


class Handler:
    def __init__(self, output=None):
        self.connection = Connection()
        self.wfile = output or io.BytesIO()
        self.headers = []

    def send_response(self, status):
        assert status == 200

    def send_header(self, key, value):
        self.headers.append((key, value))

    def end_headers(self):
        pass


class BrokenWriter:
    def __init__(self):
        self.calls = 0

    def write(self, data):
        self.calls += 1
        raise BrokenPipeError

    def flush(self):
        raise AssertionError("flush follows failed write")


def ndjson_checks():
    assert preview.accepts_ndjson({"Accept": "text/plain, application/x-ndjson; q=1"})
    assert not preview.accepts_ndjson({"Accept": "application/json"})
    handler = Handler()
    stream = preview.NdjsonStream(handler)
    stream.write({"type": "stage", **stage()})
    assert handler.connection.timeout == preview.NDJSON_WRITE_TIMEOUT
    assert ("Content-Type", preview.NDJSON_TYPE) in handler.headers
    assert json.loads(handler.wfile.getvalue()) == {"type": "stage", **stage()}

    broken = BrokenWriter()
    failed = preview.NdjsonStream(Handler(broken))
    failed.write({"type": "pcm"})
    failed.write({"type": "pcm"})
    assert not failed.connected and broken.calls == 1


def main():
    original_nonce = capture_hq.secrets.token_hex
    capture_hq.secrets.token_hex = lambda count: NONCE
    try:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            capture_checks(root)
            bridge_checks(root)
        ndjson_checks()
    finally:
        capture_hq.secrets.token_hex = original_nonce
    print("progressive_capture_test: early PCM, strict gates, bridge, and NDJSON PASS")


if __name__ == "__main__":
    main()
