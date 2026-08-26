#!/usr/bin/env python3
"""Capture the complete fixed-phrase demo without altering the golden check."""

from __future__ import annotations

import hashlib
import json
import math
from pathlib import Path
import re
import struct

import capture_serial as serial


REPO_ROOT = Path(__file__).resolve().parents[1]
DEMO_DIR = REPO_ROOT / "demo"
MODEL_DIR = (
    REPO_ROOT / "third_party" / "sanotts" / "mcu" / "test" / "fixtures" / "en_us_r7"
)


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def load_ids() -> tuple[int, ...]:
    source = (DEMO_DIR / "demo_phrase.h").read_text(encoding="ascii")
    match = re.search(r"DEMO_PHRASE_IDS\[[^]]+\]\s*=\s*\{([^}]+)\}", source, re.S)
    if match is None:
        raise serial.ValidationError("cannot parse DEMO_PHRASE_IDS")
    return tuple(int(value) for value in re.findall(r"\b\d+\b", match.group(1)))


def load_demo_fixture() -> serial.Fixture:
    contract_path = DEMO_DIR / "contract.json"
    contract = json.loads(contract_path.read_text(encoding="utf-8"))
    hashes = contract.get("sha256")
    if not isinstance(hashes, dict):
        raise serial.ValidationError("demo contract has no sha256 object")

    ids = load_ids()
    ids_bytes = struct.pack(f"<{len(ids)}i", *ids)
    ids_hash = hashlib.sha256(ids_bytes).hexdigest()
    if len(ids) != contract.get("ids_count") or ids_hash != hashes.get("ids_le_i32"):
        raise serial.ValidationError("demo ID sequence does not match contract.json")

    reference_path = DEMO_DIR / "reference_audio.bin"
    if sha256(reference_path) != hashes.get("reference_audio_f32"):
        raise serial.ValidationError("demo reference audio checksum mismatch")
    audio_bytes = reference_path.read_bytes()
    if not audio_bytes or len(audio_bytes) % 4:
        raise serial.ValidationError("demo reference is not nonempty float32 audio")
    golden_floats = tuple(value[0] for value in struct.iter_unpack("<f", audio_bytes))
    if not all(math.isfinite(sample) for sample in golden_floats):
        raise serial.ValidationError("demo reference contains non-finite audio")
    if len(golden_floats) != contract.get("expected_samples"):
        raise serial.ValidationError("demo reference sample count mismatch")
    if contract.get("sample_rate") != serial.SAMPLE_RATE:
        raise serial.ValidationError("demo contract sample rate mismatch")

    front_hash = sha256(MODEL_DIR / "front_q8.bin")
    model_hash = sha256(MODEL_DIR / "model_q8.bin")
    if front_hash != hashes.get("front_q8") or model_hash != hashes.get("model_q8"):
        raise serial.ValidationError("demo model checksum mismatch")

    golden_pcm = struct.pack(
        f"<{len(golden_floats)}h",
        *(serial.float_to_pcm16(sample) for sample in golden_floats),
    )
    return serial.Fixture(
        hashes={
            "e2e_ids.bin": ids_hash,
            "front_q8.bin": front_hash,
            "model_q8.bin": model_hash,
        },
        golden_floats=golden_floats,
        golden_pcm=golden_pcm,
        expected_frames=int(contract["expected_frames"]),
    )


if __name__ == "__main__":
    serial.load_fixture = load_demo_fixture
    raise SystemExit(serial.main())
