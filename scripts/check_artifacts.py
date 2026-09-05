#!/usr/bin/env python3
"""Verify firmware artifact coverage, hashes, and manifest-derived constants."""

from __future__ import annotations

import hashlib
import json
from pathlib import Path
import re
import sys


ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "main/model/manifest.json"
HEADER = ROOT / "main/model/hq_manifest.h"
FIXED_ARTIFACTS = {
    "third_party/sanotts/mcu/test/fixtures/en_us_r7/front_q8.bin",
    "third_party/sanotts/mcu/test/fixtures/en_us_r7/model_q8.bin",
    "main/model/kristin_q8/front_f32.bin",
    "main/model/kristin_q8/meta_q8.bin",
    "main/model/kristin_q8/weights_q8.bin",
    "main/model/hq/acoustic/weights_q8.bin",
    "main/model/hq/acoustic/params_f32.bin",
    "main/model/hq/vocoder/weights_q8.bin",
    "main/model/hq/vocoder/params_f32.bin",
    "main/model/hq_tanh_lut_f32.bin",
}
HEADER_MACROS = (
    ("SNT_HQ_ACOUSTIC_WEIGHTS_SHA256", "main/model/hq/acoustic/weights_q8.bin"),
    ("SNT_HQ_ACOUSTIC_PARAMS_SHA256", "main/model/hq/acoustic/params_f32.bin"),
    ("SNT_HQ_VOCODER_WEIGHTS_SHA256", "main/model/hq/vocoder/weights_q8.bin"),
    ("SNT_HQ_VOCODER_PARAMS_SHA256", "main/model/hq/vocoder/params_f32.bin"),
    ("SNT_HQ_TANH_LUT_SHA256", "main/model/hq_tanh_lut_f32.bin"),
)
SHA256_RE = re.compile(r"[0-9a-f]{64}\Z")


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def render_header(artifacts: dict[str, dict[str, object]]) -> str:
    lines = [
        "/* Generated from main/model/manifest.json; verified by scripts/check_artifacts.py. */",
        "#ifndef SNT_HQ_MANIFEST_H",
        "#define SNT_HQ_MANIFEST_H",
        "",
    ]
    lines.extend(f'#define {macro} "{artifacts[path]["sha256"]}"'
                 for macro, path in HEADER_MACROS)
    lines.extend(("", "#endif", ""))
    return "\n".join(lines)


def main() -> int:
    errors: list[str] = []
    try:
        document = json.loads(MANIFEST.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        print(f"artifact check: cannot read {MANIFEST}: {exc}", file=sys.stderr)
        return 1
    if not isinstance(document, dict) or document.get("schema_version") != 1:
        print("artifact check: unsupported manifest schema", file=sys.stderr)
        return 1

    provenance = document.get("provenance")
    if not isinstance(provenance, dict):
        provenance = {}
        errors.append("manifest provenance must be an object")
    else:
        for name, record in provenance.items():
            if not isinstance(name, str) or not isinstance(record, dict) or not record:
                errors.append(f"invalid provenance record: {name!r}")

    entries = document.get("artifacts")
    if not isinstance(entries, list):
        print("artifact check: artifacts must be an array", file=sys.stderr)
        return 1
    artifacts: dict[str, dict[str, object]] = {}
    for index, entry in enumerate(entries):
        if not isinstance(entry, dict) or not isinstance(entry.get("path"), str):
            errors.append(f"artifact {index} has no valid path")
            continue
        relative = entry["path"]
        if relative in artifacts:
            errors.append(f"duplicate artifact path: {relative}")
            continue
        artifacts[relative] = entry
        path = (ROOT / relative).resolve()
        try:
            path.relative_to(ROOT)
        except ValueError:
            errors.append(f"artifact escapes repository: {relative}")
            continue
        if not path.is_file():
            errors.append(f"missing artifact: {relative}")
            continue
        size = entry.get("bytes")
        if type(size) is not int or size < 0:
            errors.append(f"invalid byte count: {relative}")
        elif path.stat().st_size != size:
            errors.append(f"size mismatch: {relative}: expected {size}, got {path.stat().st_size}")
        expected_hash = entry.get("sha256")
        if not isinstance(expected_hash, str) or not SHA256_RE.fullmatch(expected_hash):
            errors.append(f"invalid sha256: {relative}")
        else:
            actual_hash = sha256(path)
            if actual_hash != expected_hash:
                errors.append(f"sha256 mismatch: {relative}: expected {expected_hash}, got {actual_hash}")
        source = entry.get("provenance")
        if not isinstance(source, str) or source not in provenance:
            errors.append(f"unknown provenance for {relative}: {source!r}")

    spiffs_root = ROOT / "spiffs"
    if not spiffs_root.is_dir():
        errors.append("missing SPIFFS data directory: spiffs")
        expected_paths = FIXED_ARTIFACTS
    else:
        spiffs_paths = {path.relative_to(ROOT).as_posix()
                        for path in spiffs_root.rglob("*") if path.is_file()}
        expected_paths = FIXED_ARTIFACTS | spiffs_paths
    missing = expected_paths - artifacts.keys()
    extra = artifacts.keys() - expected_paths
    errors.extend(f"manifest missing artifact: {path}" for path in sorted(missing))
    errors.extend(f"manifest has unexpected artifact: {path}" for path in sorted(extra))

    if all(path in artifacts and isinstance(artifacts[path].get("sha256"), str)
           for _, path in HEADER_MACROS):
        try:
            actual_header = HEADER.read_text(encoding="utf-8")
        except OSError as exc:
            errors.append(f"cannot read generated header: {exc}")
        else:
            expected_header = render_header(artifacts)
            if actual_header != expected_header:
                errors.append("main/model/hq_manifest.h does not match manifest-derived constants")

    if errors:
        for error in errors:
            print(f"artifact check: {error}", file=sys.stderr)
        return 1
    print(f"artifact check: verified {len(artifacts)} files and {len(HEADER_MACROS)} constants")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
