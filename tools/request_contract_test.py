#!/usr/bin/env python3
import argparse
import os
import json
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
WEB = ROOT / "main/web.c"
HARNESS = ROOT / "tools/request_contract_test.c"

MARKERS = (
    "static esp_err_t send_json_error(",
    "static int format_model(",
    "static esp_err_t catalog_handler(",
    "static void finish_job(",
    "static esp_err_t submit_job(",
    "static bool content_type_is_text_plain(",
    "static esp_err_t read_text_body(",
    "static esp_err_t speak_text_handler(",
)


def extract_function(source: str, marker: str) -> str:
    start = source.index(marker)
    brace = source.index("{", start)
    depth = 0
    quote = None
    line_comment = False
    block_comment = False
    escaped = False
    i = brace
    while i < len(source):
        char = source[i]
        next_char = source[i + 1] if i + 1 < len(source) else ""
        if line_comment:
            line_comment = char != "\n"
        elif block_comment:
            if char == "*" and next_char == "/":
                block_comment = False
                i += 1
        elif quote:
            if escaped:
                escaped = False
            elif char == "\\":
                escaped = True
            elif char == quote:
                quote = None
        elif char == "/" and next_char == "/":
            line_comment = True
            i += 1
        elif char == "/" and next_char == "*":
            block_comment = True
            i += 1
        elif char in "\"'":
            quote = char
        elif char == "{":
            depth += 1
        elif char == "}":
            depth -= 1
            if depth == 0:
                return source[start : i + 1]
        i += 1
    raise ValueError(f"unterminated function: {marker}")


parser = argparse.ArgumentParser()
parser.add_argument("--catalog-out", type=Path)
args = parser.parse_args()
source = WEB.read_text()
with tempfile.TemporaryDirectory(prefix="esp32-request-contract-") as directory:
    temporary = Path(directory)
    extracted = temporary / "web_under_test.inc"
    extracted.write_text("\n\n".join(extract_function(source, m) for m in MARKERS))
    (temporary / "freertos").mkdir()
    (temporary / "freertos/FreeRTOS.h").write_text("")
    compiler = os.environ.get("CC", "cc")

    def build_and_run(name, defines, catalog_path):
        binary = temporary / f"request_contract_test-{name}"
        subprocess.run(
            [compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
             "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
             *defines, "-I", str(temporary), "-I", str(ROOT / "main"),
             str(HARNESS), "-o", str(binary)], check=True)
        subprocess.run([str(binary), str(catalog_path)], check=True)
        return json.loads(catalog_path.read_text())

    def check_catalog(catalog, simd, dual_core):
        text = catalog["text_input"]
        assert text["max_bytes"] == 96
        assert text["max_frames"] == 294
        assert text["frame_samples"] == 160
        assert set(catalog["models"]) == {"legacy", "hq"}
        for model_id, artifact_count in (("legacy", 2), ("hq", 5)):
            model = catalog["models"][model_id]
            assert model["id"] == model_id and model["sample_rate"] > 0
            assert model["max_frames"] == (184 if model_id == "legacy" else 294)
            assert model["simd"] is simd
            assert model["dual_core"] is (dual_core if model_id == "legacy" else False)
            assert len(model["artifacts"]) == artifact_count
            assert all(a["bytes"] > 0 and len(a["sha256"]) == 64
                       for a in model["artifacts"])

    scalar_path = temporary / "catalog-scalar.json"
    scalar = build_and_run("scalar", [], scalar_path)
    check_catalog(scalar, False, False)
    catalog_path = args.catalog_out or temporary / "catalog-production.json"
    production = build_and_run(
        "production", ["-DESP_PLATFORM", "-DSNT_HQ_FARGAN_Q8_TILE",
                       "-DSNT_PIPERLITE_Q8_PARALLEL"],
        catalog_path)
    check_catalog(production, True, True)
    if args.catalog_out:
        print(f"catalog_json={args.catalog_out}")
