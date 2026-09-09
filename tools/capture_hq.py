#!/usr/bin/env python3
"""Capture and validate the physical HQ serial path without resetting USB ACM."""
import argparse, json, re, secrets, sys, time, wave, zlib
from datetime import datetime, timezone
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
HELLO = "Hello."
OVER_LIMIT = "This deliberately longer sentence should exceed the acoustic frame limit."
HELLO_IDS = [0, 50, 83, 54, 156, 31, 4, 0]
FRAMES, SAMPLES, CRC32 = 142, 22720, 2521995372
KERNEL = "width64-q8-f32-lowrank-fargan-lut"
HASH_FIELDS = {"acoustic_weights_sha256": "main/model/hq/acoustic/weights_q8.bin",
    "acoustic_params_sha256": "main/model/hq/acoustic/params_f32.bin",
    "vocoder_weights_sha256": "main/model/hq/vocoder/weights_q8.bin",
    "vocoder_params_sha256": "main/model/hq/vocoder/params_f32.bin",
    "lut_sha256": "main/model/hq_tanh_lut_f32.bin"}
HEAP_KEYS = ("internal_bytes", "internal_blocks", "psram_bytes", "psram_blocks")
GLOBAL_KEYS = ("internal_free_before", "internal_free_after",
               "psram_free_before", "psram_free_after")
HEAP_RE = re.compile(
    rb"(?m)^SNT TASK_HEAP task=snt-serial phase=(before|after) "
    rb"nonce=([0-9a-f]{16}) internal_bytes=(\d+) internal_blocks=(\d+) "
    rb"psram_bytes=(\d+) psram_blocks=(\d+)\r?\n"
)
STACK_RE = re.compile(rb"(?m)^SNT SERIAL stack_free_min=(\d+)\r?\n")
IDS_RE = re.compile(rb"(?m)^SNT HQ_IDS((?: [0-9]+)+)\r?\n")
class AcceptanceError(Exception):
    pass
def save(path, value):
    path.write_text(json.dumps(value, indent=2, sort_keys=True) + "\n")
def manifest_hashes(repo):
    data = json.loads((repo / "main/model/manifest.json").read_text())
    artifacts = {item["path"]: item["sha256"] for item in data["artifacts"]}
    try:
        result = {field: artifacts[path] for field, path in HASH_FIELDS.items()}
    except KeyError as exc:
        raise AcceptanceError(f"manifest lacks HQ artifact {exc}") from exc
    if any(not re.fullmatch(r"[0-9a-f]{64}", value) for value in result.values()):
        raise AcceptanceError("manifest contains an invalid HQ SHA-256")
    return result
def check_begin(begin, nonce, text, hashes, exact):
    if not re.fullmatch(r"[0-9a-f]{16}", nonce): raise AcceptanceError("request nonce is malformed")
    expected = {"nonce": nonce, "phrase": text, "kernel_path": KERNEL, "sample_rate": 16000,
                "channels": 1, "bits_per_sample": 16, "expected_samples": 0,
                **hashes}
    for key, value in expected.items():
        if begin.get(key) != value:
            raise AcceptanceError(f"BEGIN {key}: {begin.get(key)!r} != {value!r}")
    if not isinstance(begin.get("firmware_commit"), str) or not begin["firmware_commit"]: raise AcceptanceError("BEGIN lacks firmware identity")
    boot, count = begin.get("boot_id"), begin.get("id_count")
    if not isinstance(boot, str) or not re.fullmatch(r"[0-9a-f]{16}", boot): raise AcceptanceError("BEGIN boot_id is not 16 lowercase hex digits")
    if isinstance(count, bool) or not isinstance(count, int) or count < 3: raise AcceptanceError("BEGIN id_count is invalid")
    if exact and count != len(HELLO_IDS): raise AcceptanceError("BEGIN Hello id_count is not 8")
def check_stage(stage, nonce):
    if set(stage) != {"nonce", "stage", "frames", "samples", "elapsed_us"}:
        raise AcceptanceError("STAGE fields do not match the acoustic contract")
    if stage.get("nonce") != nonce: raise AcceptanceError("STAGE nonce does not match request")
    if stage.get("stage") != "acoustic_complete": raise AcceptanceError("STAGE name is not acoustic_complete")
    frames, samples, elapsed = stage.get("frames"), stage.get("samples"), stage.get("elapsed_us")
    if isinstance(frames, bool) or not isinstance(frames, int) or not 1 <= frames <= 294:
        raise AcceptanceError("STAGE frames are outside 1..294")
    if isinstance(samples, bool) or not isinstance(samples, int) or samples != frames * 160:
        raise AcceptanceError("STAGE samples do not equal frames * 160")
    if isinstance(elapsed, bool) or not isinstance(elapsed, int) or elapsed <= 0:
        raise AcceptanceError("STAGE elapsed_us is not a positive integer")
def check_end(end, nonce, pcm, id_count, exact):
    if len(pcm) & 1 or end.get("samples") != len(pcm) // 2: raise AcceptanceError("END samples do not match PCM byte count")
    expected = {"nonce": nonce, "id_count": id_count}
    if exact:
        expected.update(frames=FRAMES, samples=SAMPLES, pcm_crc32=CRC32)
    for key, value in expected.items():
        if end.get(key) != value:
            raise AcceptanceError(f"END {key}: {end.get(key)!r} != {value!r}")
    crc = zlib.crc32(pcm) & 0xffffffff
    if end.get("pcm_crc32") != crc: raise AcceptanceError(f"END PCM CRC {end.get('pcm_crc32')!r} != host {crc}")
    totals = {key: end.get(key) for key in GLOBAL_KEYS}
    if any(isinstance(v, bool) or not isinstance(v, int) or v < 0 for v in totals.values()):
        raise AcceptanceError("END global heap totals are missing or invalid")
    return crc, totals
def heap_checkpoints(log, nonce, required):
    phases = {}
    for match in HEAP_RE.finditer(log):
        phase, found = match.group(1).decode(), match.group(2).decode()
        if found != nonce:
            continue
        if phase in phases: raise AcceptanceError(f"duplicate task heap {phase} checkpoint")
        phases[phase] = dict(zip(HEAP_KEYS, map(int, match.groups()[2:])))
    if required and set(phases) != {"before", "after"}:
        raise AcceptanceError(f"missing paired task heap checkpoints: {sorted(phases)}")
    return phases
def growth(checkpoints, allow):
    delta = {key: checkpoints["after"][key] - checkpoints["before"][key]
             for key in HEAP_KEYS}
    if not allow and any(delta.values()): raise AcceptanceError(f"worker-owned allocations did not recover: {delta}")
    return delta
def stack_headroom(log):
    values = [int(value) for value in STACK_RE.findall(log)]
    if not values or values[-1] < 16384: raise AcceptanceError(f"post-terminal stack headroom below 16384: {values[-1] if values else 'missing'}")
    return values[-1]
def save_wav(path, pcm):
    with wave.open(str(path), "wb") as output:
        output.setparams((1, 2, 16000, 0, "NONE", "not compressed"))
        output.writeframes(pcm)
    with wave.open(str(path), "rb") as check:
        shape = (check.getframerate(), check.getnchannels(), check.getsampwidth(), check.getnframes())
        if shape != (16000, 1, 2, len(pcm) // 2) or check.readframes(shape[3]) != pcm: raise AcceptanceError("saved WAV does not match 16 kHz mono PCM16 input")
def capture(serial, transport, directory, text, ending, hashes, timeout, exact,
            diagnostics, allow_frame_limit=False, *, expect_frame_limit=False,
            observer=None):
    directory.mkdir()
    nonce = secrets.token_hex(8)
    result = {"accepted": False, "nonce": nonce, "text": text,
              "command_ending": "CRLF" if ending == b"\r\n" else "LF"}
    parser, raw, pcm = transport.FrameParser(), bytearray(), bytearray()
    begin = stage = end = error = None; post_at = None
    started = time.monotonic(); receipts = []
    def received(kind, **values):
        receipts.append({"event": kind, "receipt_ms": round((time.monotonic() - started) * 1000, 3),
                         "provisional": kind != "accepted", **values})
    print(f"capture {directory.name}: start", flush=True)
    try:
        command = f"H {nonce} {text}".encode("ascii") + ending
        if serial.write(command) != len(command): raise AcceptanceError("serial command write was incomplete")
        serial.flush()
        deadline, terminal = time.monotonic() + timeout, False
        while not terminal:
            if time.monotonic() >= deadline: raise AcceptanceError(f"capture timed out after {timeout:g} seconds")
            chunk = serial.read(4096)
            if not chunk:
                continue
            raw.extend(chunk)
            for byte in chunk:
              for frame in parser.feed(bytes((byte,))):
                if terminal: raise AcceptanceError("unexpected frame after terminal frame")
                if frame.frame_type == transport.FRAME_BEGIN:
                    if begin is not None: raise AcceptanceError("duplicate BEGIN")
                    begin = transport.decode_json_object(frame.payload, "BEGIN")
                    check_begin(begin, nonce, text, hashes, exact)
                    if "progressive_pcm" in begin and not isinstance(begin["progressive_pcm"], bool):
                        raise AcceptanceError("BEGIN progressive_pcm is not boolean")
                    received("begin", nonce=nonce)
                    if observer is not None: observer({"type": "begin", "metadata": dict(begin)})
                elif frame.frame_type == transport.FRAME_STAGE:
                    if begin is None or stage is not None or pcm:
                        raise AcceptanceError("invalid STAGE placement")
                    if begin.get("progressive_pcm") is not True:
                        raise AcceptanceError("STAGE requires advertised progressive_pcm")
                    stage = transport.decode_json_object(frame.payload, "STAGE")
                    check_stage(stage, nonce)
                    received("stage", nonce=nonce, frames=stage["frames"], samples=stage["samples"])
                    if observer is not None: observer({"type": "stage", **stage})
                elif frame.frame_type == transport.FRAME_PCM:
                    if begin is None or end is not None or not frame.payload or len(frame.payload) & 1:
                        raise AcceptanceError("invalid PCM frame placement or length")
                    if begin.get("progressive_pcm") is True and stage is None:
                        raise AcceptanceError("advertised progressive PCM arrived before STAGE")
                    offset = len(pcm) // 2
                    if stage is not None and offset + len(frame.payload) // 2 > stage["samples"]:
                        raise AcceptanceError("PCM exceeds STAGE sample count")
                    pcm.extend(frame.payload)
                    received("pcm", nonce=nonce, offset=offset, samples=len(frame.payload) // 2)
                    if observer is not None:
                        observer({"type": "pcm", "nonce": nonce, "offset": offset,
                                  "pcm": frame.payload})
                elif frame.frame_type == transport.FRAME_END:
                    if begin is None or end is not None: raise AcceptanceError("invalid END placement")
                    end = transport.decode_json_object(frame.payload, "END")
                    if begin.get("progressive_pcm") is True and stage is None:
                        raise AcceptanceError("advertised progressive capture ended without STAGE")
                    if stage is not None and (end.get("frames") != stage["frames"] or
                                              end.get("samples") != stage["samples"]):
                        raise AcceptanceError("END frame or sample count disagrees with STAGE")
                    received("end", nonce=nonce)
                    terminal = True; post_at = len(parser.serial_log)
                elif frame.frame_type == transport.FRAME_ERROR:
                    error = transport.decode_json_object(frame.payload, "ERROR")
                    if error.get("nonce") != nonce or not isinstance(error.get("error"), str): raise AcceptanceError("malformed device ERROR")
                    if (begin is not None and begin.get("progressive_pcm") is True and
                            error["error"] == "HQ frame limit" and (stage is not None or pcm)):
                        raise AcceptanceError("HQ frame limit followed progressive audio data")
                    received("error", nonce=nonce)
                    terminal = True; post_at = len(parser.serial_log)
                else:
                    raise AcceptanceError(f"unexpected frame type {frame.frame_type}")
        tail_deadline = min(deadline, time.monotonic() + 2.0)
        while time.monotonic() < tail_deadline:
            log = parser.serial_log[post_at:]
            after = not diagnostics or any(m.group(1) == b"after" and m.group(2).decode() == nonce
                                           for m in HEAP_RE.finditer(log))
            if STACK_RE.search(log) and after:
                break
            chunk = serial.read(4096)
            if chunk:
                raw.extend(chunk)
                if parser.feed(chunk): raise AcceptanceError("unexpected frame after terminal frame")
        parser.finish()
        if begin is None: raise AcceptanceError("terminal result arrived without BEGIN")
        check_begin(begin, nonce, text, hashes, exact)
        found_ids = IDS_RE.findall(parser.serial_log)
        if not found_ids: raise AcceptanceError("serial log lacks SNT HQ_IDS")
        ids = [int(value) for value in found_ids[-1].split()]
        if len(ids) != begin["id_count"] or exact and ids != HELLO_IDS: raise AcceptanceError(f"HQ IDs disagree with contract: {ids}")
        checkpoints = heap_checkpoints(parser.serial_log, nonce, diagnostics)
        stack = stack_headroom(parser.serial_log[post_at:])
        result.update(begin=begin, ids=ids, task_heap=checkpoints, stack_free_min=stack)
        if error:
            if not (allow_frame_limit or expect_frame_limit) or error["error"] != "HQ frame limit": raise AcceptanceError(f"device ERROR: {error['error']}")
            result.update(accepted=True, outcome="frame_limit", device_error=error)
        else:
            if expect_frame_limit: raise AcceptanceError("over-limit phrase unexpectedly produced audio")
            if end is None or not pcm: raise AcceptanceError("successful result lacks END or PCM")
            save_wav(directory / "audio.wav", bytes(pcm))
            crc, totals = check_end(end, nonce, bytes(pcm), begin["id_count"], exact)
            metrics = transport.compute_metrics(bytes(pcm))
            metrics["duration_seconds"] = len(pcm) / 2 / 16000
            if metrics["rms"] < transport.MIN_RMS_PCM: raise AcceptanceError("captured PCM is silent or near-silent")
            result.update(accepted=True, outcome="audio", end=end, crc32=crc, metrics=metrics,
                          global_heap_totals=totals, global_heap_acceptance="REPORTED ONLY")
        received("accepted", nonce=nonce, outcome=result["outcome"])
        print(f"capture {directory.name}: {result['outcome']}", flush=True)
        return result
    except Exception as exc:
        result["failure"] = str(exc)
        raise
    finally:
        parser.flush_outside()
        (directory / "serial.raw").write_bytes(raw)
        (directory / "serial.log").write_bytes(parser.serial_log)
        if pcm: (directory / "pcm.raw").write_bytes(pcm)
        for name, value in (("begin", begin), ("stage", stage), ("end", end), ("error", error)):
            if value is not None: save(directory / f"{name}.json", value)
        (directory / "event-timing.ndjson").write_text(
            "".join(json.dumps(item, separators=(",", ":")) + "\n" for item in receipts))
        save(directory / "summary.json", result)
def must_fail(name, action, error=AcceptanceError):
    try:
        action()
    except error:
        return
    raise AssertionError(f"negative self-test accepted {name}")
def self_test(transport, hashes):
    nonce, pcm = "a" * 16, b"\x01\x00"
    begin = {"nonce": nonce, "phrase": HELLO, "sample_rate": 16000, "channels": 1,
             "bits_per_sample": 16, "expected_samples": 0, "id_count": 8,
             "firmware_commit": "test", "boot_id": nonce, "kernel_path": KERNEL, **hashes}
    end = {"nonce": nonce, "id_count": 8, "frames": 1, "samples": 1,
           "pcm_crc32": zlib.crc32(pcm) & 0xffffffff, **{k: 1 for k in GLOBAL_KEYS}}
    check_begin(begin, nonce, HELLO, hashes, False); check_end(end, nonce, pcm, 8, False)
    must_fail("malformed nonce", lambda: check_begin({**begin, "nonce": "bad"}, "bad", HELLO, hashes, False))
    must_fail("model path", lambda: check_begin({**begin, "kernel_path": "wrong"}, nonce, HELLO, hashes, False))
    must_fail("model hash", lambda: check_begin({**begin, "lut_sha256": "0" * 64}, nonce, HELLO, hashes, False))
    must_fail("sample metadata", lambda: check_begin({**begin, "sample_rate": 22050}, nonce, HELLO, hashes, False))
    must_fail("PCM CRC", lambda: check_end({**end, "pcm_crc32": 0}, nonce, pcm, 8, False))
    must_fail("sample count", lambda: check_end({**end, "samples": 2}, nonce, pcm, 8, False))
    exact_end = {**end, "frames": FRAMES, "samples": SAMPLES, "pcm_crc32": CRC32}
    must_fail("exact PCM byte count", lambda: check_end(exact_end, nonce, pcm, 8, True))
    def line(phase, values):
        return (f"SNT TASK_HEAP task=snt-serial phase={phase} nonce={nonce} "
                f"internal_bytes={values[0]} internal_blocks={values[1]} "
                f"psram_bytes={values[2]} psram_blocks={values[3]}\n").encode()
    must_fail("missing task counters", lambda: heap_checkpoints(line("before", (1, 1, 2, 2)), nonce, True))
    tracked = heap_checkpoints(line("before", (1, 1, 2, 2)) + line("after", (2, 1, 2, 2)), nonce, True)
    must_fail("growing worker allocation", lambda: growth(tracked, False))
    partial_heap = line("before", (1, 1, 2, 2))[:-1]
    if heap_checkpoints(partial_heap, nonce, False):
        raise AssertionError("fragmented task heap record matched before newline")
    heap_checkpoints(partial_heap + b"\n" + line("after", (1, 1, 2, 2)), nonce, True)
    partial_stack = b"SNT SERIAL stack_free_min=2"
    must_fail("fragmented stack record", lambda: stack_headroom(partial_stack))
    if stack_headroom(partial_stack + b"0000\n") != 20000:
        raise AssertionError("complete fragmented stack record was not accepted")
    probe = transport.FrameParser(); boundary = None
    for byte in b"SNT SERIAL stack_free_min=20000\n" + transport.pack_frame(transport.FRAME_END, 0, b"{}"):
        if probe.feed(bytes((byte,))): boundary = len(probe.serial_log)
    must_fail("stale pre-terminal stack", lambda: stack_headroom(probe.serial_log[boundary:]))
    corrupt = bytearray(transport.pack_frame(transport.FRAME_BEGIN, 0, b"{}")); corrupt[-1] ^= 1
    must_fail("frame payload CRC", lambda: transport.FrameParser().feed(bytes(corrupt)), transport.ProtocolError)
    print("capture_hq self-test: malformed metadata, CRC, and worker allocations rejected; PASS")
def main(argv=None):
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--port"); cli.add_argument("--repo", type=Path, default=ROOT)
    cli.add_argument("--output", type=Path); cli.add_argument("--baud", type=int, default=115200); cli.add_argument("--timeout", type=float, default=90.0)
    cli.add_argument("--heap-diagnostics", action="store_true"); cli.add_argument("--self-test", action="store_true")
    args = cli.parse_args(argv); repo = args.repo.resolve()
    sys.path.insert(0, str(repo / "tools")); import capture_serial as transport
    try:
        hashes = manifest_hashes(repo)
        if args.self_test:
            self_test(transport, hashes); return 0
        if not args.port: raise AcceptanceError("--port is required for physical capture")
        stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S.%fZ")
        output = args.output or repo / "runs" / f"{stamp}-hq-acceptance"
        output.mkdir(parents=True, exist_ok=False)
        summary = {"accepted": False, "heap_diagnostics": args.heap_diagnostics,
                   "memory_acceptance": "PENDING" if args.heap_diagnostics else "NOT MEASURED"}
        serial = None
        try:
            serial = transport.open_serial(args.port, args.baud)
            identity = baseline = None
            def run(name, text=HELLO, ending=b"\n", exact=True, limit=False, recover=False):
                nonlocal identity, baseline
                result = capture(serial, transport, output / name, text, ending, hashes,
                                 args.timeout, exact, args.heap_diagnostics, expect_frame_limit=limit)
                summary.setdefault("runs", {})[name] = result
                try:
                    found = (result["begin"]["firmware_commit"], result["begin"]["boot_id"])
                    if identity is not None and found != identity: raise AcceptanceError(f"boot/firmware identity changed: {identity} -> {found}")
                    identity = found
                    if args.heap_diagnostics:
                        result["worker_allocation_growth"] = growth(result["task_heap"], not recover)
                        if recover and result["task_heap"]["after"] != baseline: raise AcceptanceError("worker-owned allocation baseline changed")
                except Exception as exc:
                    result.update(accepted=False, failure=str(exc)); save(output / name / "summary.json", result)
                    raise
                save(output / name / "summary.json", result); save(output / "summary.json", summary); return result
            warmup = run("warmup-hello")
            if args.heap_diagnostics:
                baseline = warmup["task_heap"]["after"]
                summary["warmup_worker_allocation_growth"] = warmup["worker_allocation_growth"]
            measured = [run(f"hello-{i}", recover=True) for i in range(1, 4)]
            measured += [run("max96-leading-spaces", " " * 90 + HELLO, recover=True),
                         run("crlf-hello", ending=b"\r\n", recover=True)]
            summary["measured_crc32"] = [item["crc32"] for item in measured]
            summary["repeat_crc_equal"] = len(set(summary["measured_crc32"])) == 1
            if not args.heap_diagnostics:
                print("memory acceptance: NOT MEASURED (use --heap-diagnostics with matching firmware)")
            run("quote-backslash", 'Quote: "Hello" \\ test.', exact=False,
                recover=args.heap_diagnostics)
            run("frame-limit", OVER_LIMIT, exact=False, limit=True,
                recover=args.heap_diagnostics)
            if args.heap_diagnostics:
                summary["memory_acceptance"] = "PASS: SNT-SERIAL WORKER-OWNED ALLOCATIONS"
            summary.update(accepted=True, firmware_commit=identity[0], boot_id=identity[1],
                           global_heap_acceptance="REPORTED ONLY; NOT A LEAK GATE",
                           memory_scope="serial worker-owned allocations; HTTP server allocations excluded")
            save(output / "summary.json", summary)
            print(f"HQ physical acceptance PASS: {output}"); return 0
        except Exception as exc:
            summary.update(accepted=False, failure=str(exc)); save(output / "summary.json", summary)
            print(f"HQ physical acceptance FAIL: {exc}; evidence: {output}", file=sys.stderr); return 1
        finally:
            if serial is not None:
                serial.close()
    except (AcceptanceError, OSError, ValueError, KeyError, json.JSONDecodeError) as exc:
        print(f"capture_hq failed before capture: {exc}", file=sys.stderr); return 1
if __name__ == "__main__":
    raise SystemExit(main())
