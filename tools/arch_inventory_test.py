#!/usr/bin/env python3
"""Exercise optional coverage without relaxing required or duplicate ownership."""
import importlib.util
import json
from pathlib import Path
import tempfile

spec = importlib.util.spec_from_file_location(
    "inventory", Path(__file__).resolve().parents[1] / "scripts/arch_inventory.py")
inventory = importlib.util.module_from_spec(spec)
spec.loader.exec_module(inventory)

with tempfile.TemporaryDirectory(prefix="architecture-coverage-") as raw:
    root = Path(raw)
    inventory.REPO_ROOT = root
    inventory.ROOT_INPUTS = ("local.yaml",)
    inventory.INPUT_ROOTS = ("main", "generated")
    (root / "main").mkdir()
    (root / "main/code.c").write_text("/* required source */\n")
    config = root / "coverage.json"
    data = {
        "claims": [{"node": "runtime", "paths": ["main"]},
                   {"node": "local", "paths": ["local.yaml"]},
                   {"node": "dependency", "paths": ["generated"]}],
        "optional_paths": {"local.yaml": "Local configuration",
                           "generated": "Downloaded build dependency"},
    }
    def check(expected):
        config.write_text(json.dumps(data))
        ok, report = inventory.check_coverage(config)
        assert ok is expected, report
        return report

    report = check(True)
    assert report["claimed_once"] == 1
    assert set(report["unavailable_optional"]) == {"local.yaml", "generated"}
    (root / "local.yaml").write_text("local: true\n")
    (root / "generated").mkdir()
    check(False)  # Present but empty is not an unavailable dependency.
    (root / "generated/kernel.c").write_text("/* generated dependency */\n")
    report = check(True)
    assert report["claimed_once"] == 3 and not report["unavailable_optional"]
    data["claims"].append({"node": "duplicate", "paths": ["local.yaml"]})
    assert "local.yaml" in check(False)["multiply_claimed"]
    data["claims"].pop()
    (root / "main/unclaimed.c").write_text("/* still covered by main */\n")
    data["claims"][0]["paths"] = ["main/code.c"]
    assert "main/unclaimed.c" in check(False)["unclaimed"]
    data["claims"][0]["paths"] = ["main", "missing.c"]
    assert any("missing.c" in e for e in check(False)["errors"])
    data["claims"][0]["paths"] = ["main"]
    data["optional_paths"]["unowned"] = "Must have an ownership claim"
    assert any("unowned" in e for e in check(False)["errors"])
    del data["optional_paths"]["unowned"]
    data["optional_paths"]["local.yaml"] = ""
    assert "error" in check(False)
print("architecture coverage: source-only, populated, missing, unclaimed, duplicate PASS")
