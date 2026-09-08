#!/usr/bin/env python3
"""Measure ESP32-TTS architecture inputs and verify tutorial coverage.

The default command prints a deterministic JSON inventory.  ``--check`` also
requires every in-scope firmware input to be claimed exactly once by
``docs/architecture/coverage.json``.  Python's standard library is sufficient.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
from collections import Counter
from pathlib import Path
from typing import Any, Iterable


SCRIPT_PATH = Path(__file__).resolve()
REPO_ROOT = SCRIPT_PATH.parents[1]
DEFAULT_COVERAGE = REPO_ROOT / "docs" / "architecture" / "coverage.json"

ROOT_INPUTS = (
    ".pre-commit-config.yaml",
    "CMakeLists.txt",
    "dependencies.lock",
    "partitions.csv",
    "sdkconfig.defaults",
    "sdkconfig.heap-diagnostics",
)
INPUT_ROOTS = (
    "components",
    "demo",
    "main",
    "managed_components/espressif__esp-nn",
    "scripts",
    "spiffs",
    "third_party",
    "tools",
)
IGNORED_NAMES = {
    ".DS_Store",
    ".component_hash",
    ".gitignore",
    "snt_golden_test",
}
IGNORED_PARTS = {"__pycache__"}

CONFIG_KEYS = (
    "CONFIG_IDF_TARGET",
    "CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ",
    "CONFIG_ESPTOOLPY_FLASHSIZE",
    "CONFIG_ESPTOOLPY_FLASHMODE_QIO",
    "CONFIG_ESPTOOLPY_FLASHMODE",
    "CONFIG_ESPTOOLPY_FLASHFREQ",
    "CONFIG_ESPTOOLPY_FLASHFREQ_80M",
    "CONFIG_PARTITION_TABLE_OFFSET",
    "CONFIG_SPIRAM_MODE_QUAD",
    "CONFIG_SPIRAM_TYPE_ESPPSRAM16",
    "CONFIG_SPIRAM_SPEED",
    "CONFIG_SPIRAM_SPEED_80M",
    "CONFIG_SPIRAM_USE_MALLOC",
    "CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL",
    "CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL",
    "CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY",
    "CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY",
    "CONFIG_ESP_MAIN_TASK_STACK_SIZE",
    "CONFIG_FREERTOS_HZ",
    "CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM",
    "CONFIG_ESP32S3_INSTRUCTION_CACHE_SIZE",
    "CONFIG_ESP32S3_INSTRUCTION_CACHE_LINE_SIZE",
    "CONFIG_ESP32S3_DATA_CACHE_SIZE",
    "CONFIG_ESP32S3_DATA_CACHE_LINE_SIZE",
    "CONFIG_MMU_PAGE_SIZE",
)

ARTIFACTS = (
    "demo/reference_audio.bin",
    "main/model/kristin_q8/front_f32.bin",
    "main/model/kristin_q8/meta_q8.bin",
    "main/model/kristin_q8/weights_q8.bin",
    "third_party/sanotts/mcu/test/fixtures/en_us_r7/e2e_audio.bin",
    "third_party/sanotts/mcu/test/fixtures/en_us_r7/e2e_durs.bin",
    "third_party/sanotts/mcu/test/fixtures/en_us_r7/e2e_ids.bin",
    "third_party/sanotts/mcu/test/fixtures/en_us_r7/front_q8.bin",
    "third_party/sanotts/mcu/test/fixtures/en_us_r7/model_q8.bin",
)

RTOS_PATTERNS = {
    "task": re.compile(r"\bxTaskCreate(?:PinnedToCore)?(?:WithCaps)?\s*\("),
    "semaphore": re.compile(r"\bxSemaphoreCreate(?:Mutex|Binary)\s*\("),
    "task-notify": re.compile(r"\b(?:xTaskNotifyGive|ulTaskNotifyTake)\s*\("),
    "allocation": re.compile(r"\bheap_caps_(?:malloc|aligned_alloc)\s*\("),
}


def rel(path: Path) -> str:
    return path.relative_to(REPO_ROOT).as_posix()


def run(command: list[str]) -> str:
    result = subprocess.run(
        command,
        cwd=REPO_ROOT,
        check=False,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    if result.returncode != 0:
        detail = result.stderr.strip() or result.stdout.strip()
        raise RuntimeError(f"{' '.join(command)} failed: {detail}")
    return result.stdout.strip()


def include_path(path: Path) -> bool:
    if not path.is_file() or path.name in IGNORED_NAMES:
        return False
    if any(part in IGNORED_PARTS for part in path.parts):
        return False
    return path.suffix != ".pyc"


def architecture_inputs() -> list[str]:
    found: set[str] = set()
    for name in ROOT_INPUTS:
        path = REPO_ROOT / name
        if include_path(path):
            found.add(rel(path))
    for root_name in INPUT_ROOTS:
        root = REPO_ROOT / root_name
        if not root.exists():
            continue
        for path in root.rglob("*"):
            if include_path(path):
                found.add(rel(path))
    return sorted(found)


def file_sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def config_values(path: Path) -> dict[str, str]:
    values: dict[str, str] = {}
    if not path.exists():
        return values
    for line in path.read_text(encoding="utf-8").splitlines():
        if not line.startswith("CONFIG_") or "=" not in line:
            continue
        key, value = line.split("=", 1)
        if key in CONFIG_KEYS:
            values[key] = value.strip().strip('"')
    return dict(sorted(values.items()))


def idf_version() -> str | None:
    lock = REPO_ROOT / "dependencies.lock"
    if not lock.exists():
        return None
    match = re.search(
        r"(?ms)^\s*idf:\n(?:^[ \t].*\n)*?^[ \t]+version:\s*['\"]?([^'\"\s]+)",
        lock.read_text(encoding="utf-8"),
    )
    return match.group(1) if match else None


def parse_size(value: str) -> int:
    value = value.strip()
    suffixes = {"K": 1024, "M": 1024 * 1024}
    if value[-1:].upper() in suffixes:
        return int(value[:-1], 0) * suffixes[value[-1].upper()]
    return int(value, 0)


def partitions() -> list[dict[str, Any]]:
    result: list[dict[str, Any]] = []
    path = REPO_ROOT / "partitions.csv"
    if not path.exists():
        return result
    for source_line, line in enumerate(
        path.read_text(encoding="utf-8").splitlines(), start=1
    ):
        text = line.strip()
        if not text or text.startswith("#"):
            continue
        fields = [field.strip() for field in text.split(",")]
        if len(fields) < 5:
            raise ValueError(f"partitions.csv:{source_line}: expected five fields")
        offset = parse_size(fields[3])
        size = parse_size(fields[4])
        result.append(
            {
                "name": fields[0],
                "type": fields[1],
                "subtype": fields[2],
                "offset": offset,
                "offset_hex": f"0x{offset:x}",
                "size_bytes": size,
                "size_hex": f"0x{size:x}",
                "end_hex": f"0x{offset + size:x}",
                "source": f"partitions.csv:{source_line}",
                "command": "python3 scripts/arch_inventory.py",
            }
        )
    return result


def artifacts() -> list[dict[str, Any]]:
    result: list[dict[str, Any]] = []
    for name in ARTIFACTS:
        path = REPO_ROOT / name
        if path.exists():
            result.append(
                {
                    "path": name,
                    "bytes": path.stat().st_size,
                    "sha256": file_sha256(path),
                    "command": f"stat -f '%z' {name}; shasum -a 256 {name}",
                }
            )
    return result


def source_occurrences(paths: Iterable[str]) -> list[dict[str, Any]]:
    occurrences: list[dict[str, Any]] = []
    text_suffixes = {".c", ".h", ".S"}
    for name in paths:
        path = REPO_ROOT / name
        if path.suffix not in text_suffixes:
            continue
        try:
            lines = path.read_text(encoding="utf-8").splitlines()
        except UnicodeDecodeError:
            continue
        for line_number, line in enumerate(lines, start=1):
            for kind, pattern in RTOS_PATTERNS.items():
                if pattern.search(line):
                    occurrences.append(
                        {
                            "kind": kind,
                            "path": name,
                            "line": line_number,
                            "text": line.strip(),
                            "command": (
                                "rg -n 'xTaskCreate|xSemaphoreCreate|"
                                "xTaskNotify|ulTaskNotify|heap_caps_' main third_party"
                            ),
                        }
                    )
    return occurrences


def input_summary(paths: list[str]) -> dict[str, Any]:
    buckets: Counter[str] = Counter()
    byte_buckets: Counter[str] = Counter()
    for name in paths:
        bucket = name.split("/", 1)[0]
        buckets[bucket] += 1
        byte_buckets[bucket] += (REPO_ROOT / name).stat().st_size
    return {
        "files": len(paths),
        "bytes": sum(byte_buckets.values()),
        "by_root": {
            name: {"files": buckets[name], "bytes": byte_buckets[name]}
            for name in sorted(buckets)
        },
        "command": "python3 scripts/arch_inventory.py",
    }


def inventory() -> dict[str, Any]:
    paths = architecture_inputs()
    generated_config = REPO_ROOT / "sdkconfig"
    return {
        "schema": 1,
        "repository": {
            "root": str(REPO_ROOT),
            "head": run(["git", "rev-parse", "HEAD"]),
            "describe": run(["git", "describe", "--always", "--dirty"]),
            "status_lines": run(["git", "status", "--short"]).splitlines(),
            "commands": {
                "head": "git rev-parse HEAD",
                "describe": "git describe --always --dirty",
                "status": "git status --short",
            },
        },
        "idf": {
            "version": idf_version(),
            "target": config_values(generated_config).get(
                "CONFIG_IDF_TARGET",
                config_values(REPO_ROOT / "sdkconfig.defaults").get(
                    "CONFIG_IDF_TARGET"
                ),
            ),
            "command": "rg -n 'version: 6.0.2|CONFIG_IDF_TARGET' dependencies.lock sdkconfig",
        },
        "config": {
            "generated": config_values(generated_config),
            "defaults": config_values(REPO_ROOT / "sdkconfig.defaults"),
            "command": (
                "rg -n '^(CONFIG_IDF_TARGET|CONFIG_ESPTOOLPY_FLASH|"
                "CONFIG_SPIRAM|CONFIG_FREERTOS|CONFIG_ESP_MAIN_TASK_STACK|"
                "CONFIG_ESP32S3_.*CACHE|CONFIG_MMU_PAGE)' sdkconfig sdkconfig.defaults"
            ),
        },
        "partitions": partitions(),
        "artifacts": artifacts(),
        "inputs": input_summary(paths),
        "rtos_and_allocations": source_occurrences(paths),
    }


def expand_claim(path_text: str, inputs: set[str]) -> set[str]:
    normalized = Path(path_text).as_posix().rstrip("/")
    path = REPO_ROOT / normalized
    if path.is_file():
        return {normalized} if normalized in inputs else set()
    prefix = normalized + "/"
    return {name for name in inputs if name.startswith(prefix)}


def check_coverage(path: Path) -> tuple[bool, dict[str, Any]]:
    inputs = set(architecture_inputs())
    if not path.exists():
        return False, {"error": f"missing coverage file: {rel(path)}"}
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        return False, {"error": f"cannot read coverage: {error}"}

    claims = data.get("claims")
    if not isinstance(claims, list):
        return False, {"error": "coverage claims must be a list"}

    optional = data.get("optional_paths", {})
    if not isinstance(optional, dict) or any(
        not isinstance(name, str) or not name or
        not isinstance(reason, str) or not reason.strip()
        for name, reason in optional.items()
    ):
        return False, {"error": "optional_paths must map paths to nonempty reasons"}
    unavailable: dict[str, str] = {}
    declared: set[str] = set()

    owners: dict[str, list[str]] = {name: [] for name in inputs}
    errors: list[str] = []
    node_names: set[str] = set()
    for index, claim in enumerate(claims):
        if not isinstance(claim, dict):
            errors.append(f"claim {index} is not an object")
            continue
        node = claim.get("node")
        paths = claim.get("paths")
        if not isinstance(node, str) or not node:
            errors.append(f"claim {index} has no node")
            continue
        if node in node_names:
            errors.append(f"duplicate node: {node}")
        node_names.add(node)
        if not isinstance(paths, list) or not paths:
            errors.append(f"claim {node} has no paths")
            continue
        for item in paths:
            if not isinstance(item, str):
                errors.append(f"claim {node} has a non-string path")
                continue
            declared.add(item)
            matched = expand_claim(item, inputs)
            if not matched:
                if item in optional and not (REPO_ROOT / item).exists():
                    unavailable[item] = optional[item]
                else:
                    errors.append(f"claim {node} path matches no input: {item}")
            for name in matched:
                owners[name].append(node)

    for item in optional.keys() - declared:
        errors.append(f"optional path has no ownership claim: {item}")

    unclaimed = sorted(name for name, nodes in owners.items() if not nodes)
    multiply_claimed = {
        name: nodes for name, nodes in sorted(owners.items()) if len(nodes) > 1
    }
    report = {
        "coverage_file": rel(path),
        "input_files": len(inputs),
        "claimed_once": sum(len(nodes) == 1 for nodes in owners.values()),
        "unclaimed": unclaimed,
        "unavailable_optional": dict(sorted(unavailable.items())),
        "multiply_claimed": multiply_claimed,
        "errors": errors,
        "command": "python3 scripts/arch_inventory.py --check",
    }
    return not unclaimed and not multiply_claimed and not errors, report


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--check",
        action="store_true",
        help="verify docs/architecture/coverage.json and exit nonzero on gaps",
    )
    parser.add_argument(
        "--coverage",
        type=Path,
        default=DEFAULT_COVERAGE,
        help="override the coverage JSON path",
    )
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    output = inventory()
    ok = True
    if args.check:
        coverage_path = args.coverage
        if not coverage_path.is_absolute():
            coverage_path = REPO_ROOT / coverage_path
        ok, report = check_coverage(coverage_path.resolve())
        output["coverage"] = report
    json.dump(output, sys.stdout, indent=2, sort_keys=True)
    sys.stdout.write("\n")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
