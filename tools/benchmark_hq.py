#!/usr/bin/env python3
"""Capture a comparable HQ timing sweep using the existing strict validator."""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import time

import capture_hq as hq
import capture_serial as transport

ROOT = Path(__file__).resolve().parents[1]
CASES = [("warmup", "Hello.")] + [(f"hello-{i}", "Hello.") for i in range(1, 4)]
CASES += [("marlon", "Marlon."), ("rural", "Rural."), ("why", "Why?")]


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--port", required=True)
    cli.add_argument("--output", required=True, type=Path)
    cli.add_argument("--baseline", type=Path)
    cli.add_argument("--timeout", type=float, default=120)
    args = cli.parse_args()
    if args.baseline:
        prior = json.loads((args.baseline / "summary.json").read_text())
        if prior.get("accepted") is not True:
            raise ValueError("baseline sweep was not accepted")
        for name, _ in CASES:
            if prior["runs"][name].get("accepted") is not True:
                raise ValueError(f"baseline {name} was not accepted")
    args.output.mkdir(parents=True, exist_ok=False)
    summary = {
        "accepted": False, "runs": {},
        "memory_acceptance": "NOT MEASURED; global totals reported",
        "source_commit": subprocess.check_output(
            ["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip(),
        "source_sha256": {name: hashlib.sha256((ROOT / name).read_bytes()).hexdigest()
            for name in ("main/hq_fargan.c", "main/hq_fargan.h", "main/main.c",
                         "main/CMakeLists.txt", "sdkconfig.defaults",
                         "tools/capture_hq.py", "tools/benchmark_hq.py")},
        "baseline": str(args.baseline.resolve()) if args.baseline else None,
    }
    serial = None
    try:
        hashes = hq.manifest_hashes(ROOT)
        serial = transport.open_serial(args.port, 115200)
        startup = bytearray()
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline:
            startup.extend(serial.read(4096))
        (args.output / "startup.raw").write_bytes(startup)
        identity = None
        for name, text in CASES:
            start = time.monotonic()
            result = hq.capture(serial, transport, args.output / name, text,
                b"\n", hashes, args.timeout, text == "Hello.", False, text != "Hello.")
            result["host_wall_s"] = time.monotonic() - start
            summary["runs"][name] = result
            found = (result["begin"]["firmware_commit"], result["begin"]["boot_id"])
            if identity is not None and identity != found:
                raise ValueError("firmware/boot changed during sweep")
            identity = found
            if args.baseline:
                old = prior["runs"][name]
                if result["outcome"] != old["outcome"]:
                    raise ValueError(f"{name}: outcome changed")
                if result["outcome"] == "audio":
                    pcm = (args.output / name / "pcm.raw").read_bytes()
                    if pcm != (args.baseline / name / "pcm.raw").read_bytes():
                        raise ValueError(f"{name}: PCM differs from baseline")
            hq.save(args.output / name / "summary.json", result)
            hq.save(args.output / "summary.json", summary)
            if result["outcome"] == "audio":
                print(name, result["end"]["elapsed_us"], result["crc32"], flush=True)
        summary.update(accepted=True, firmware_commit=identity[0], boot_id=identity[1])
        return 0
    except Exception as error:
        summary["failure"] = str(error)
        raise
    finally:
        hq.save(args.output / "summary.json", summary)
        if serial is not None:
            serial.close()


if __name__ == "__main__":
    raise SystemExit(main())
