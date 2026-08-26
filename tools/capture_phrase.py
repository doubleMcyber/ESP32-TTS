#!/usr/bin/env python3
"""Capture and verify one selectable phrase over USB serial."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import re

import capture_demo
import capture_serial as serial


REPO_ROOT = Path(__file__).resolve().parents[1]
PHRASES_SOURCE = REPO_ROOT / "main" / "phrases.c"


def phrase_specs() -> list[tuple[str, int, str]]:
    demo = capture_demo.load_demo_fixture()
    demo_header = (REPO_ROOT / "demo" / "demo_phrase.h").read_text(encoding="ascii")
    text_match = re.search(r'#define DEMO_PHRASE_TEXT "([^"]+)"', demo_header)
    if text_match is None:
        raise serial.ValidationError("cannot parse demo phrase text")
    specs = [(text_match.group(1), demo.expected_frames, demo.hashes["e2e_ids.bin"])]
    source = PHRASES_SOURCE.read_text(encoding="ascii")
    specs.extend(
        (text, int(frames), digest)
        for text, frames, digest in re.findall(
            r'\.text = "([^"]+)",.*?\.expected_frames = (\d+),.*?'
            r'\.ids_sha256 = "([0-9a-f]{64})"',
            source,
            re.S,
        )
    )
    return specs


def fixture_for(phrase_id: int) -> tuple[serial.Fixture, str]:
    specs = phrase_specs()
    if phrase_id < 0 or phrase_id >= len(specs):
        raise serial.ValidationError(f"phrase ID must be 0-{len(specs) - 1}")
    if phrase_id == 0:
        return capture_demo.load_demo_fixture(), specs[0][0]
    text, frames, ids_hash = specs[phrase_id]
    demo = capture_demo.load_demo_fixture()
    samples = frames * 256
    fixture = serial.Fixture(
        hashes={
            "e2e_ids.bin": ids_hash,
            "front_q8.bin": demo.hashes["front_q8.bin"],
            "model_q8.bin": demo.hashes["model_q8.bin"],
        },
        golden_floats=(0.0,) * samples,
        golden_pcm=b"\0\0" * samples,
        expected_frames=frames,
    )
    return fixture, text


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("phrase_id", type=int)
    parser.add_argument("--port")
    parser.add_argument("--baud", type=serial.positive_int, default=115200)
    parser.add_argument("--timeout", type=serial.positive_float, default=300.0)
    args = parser.parse_args()
    try:
        fixture, expected_text = fixture_for(args.phrase_id)
        serial.load_fixture = lambda: fixture
        port = args.port or serial.autodetect_port()
        run_dir = serial.capture(
            port, args.baud, args.timeout, False, phrase_id=args.phrase_id
        )
        firmware = json.loads((run_dir / "firmware.json").read_text(encoding="utf-8"))
        if firmware["begin"].get("phrase") != expected_text:
            raise serial.ValidationError("device returned the wrong phrase text")
        print(f"phrase {args.phrase_id} capture verified: {run_dir}")
        return 0
    except (serial.CaptureError, OSError, KeyError, ValueError) as exc:
        print(f"capture failed: {exc}")
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
