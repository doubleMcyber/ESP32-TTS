#!/usr/bin/env python3
"""Run the complete repeatable hardware-free ESP32-TTS validation suite."""

from __future__ import annotations

import os
from pathlib import Path
import math
import re
import struct
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
CC = os.environ.get("CC", "cc")
FIXTURE = "third_party/sanotts/mcu/test/fixtures/en_us_r7"
SANOTTS = [
    "third_party/sanotts/mcu/src/snt_tts.c",
    "third_party/sanotts/mcu/src/snt_kernels_ref.c",
    "third_party/sanotts/mcu/ports/host/snt_port_host.c",
]
HQ_ACOUSTIC = [
    "main/model/hq/acoustic/weights_q8.bin",
    "main/model/hq/acoustic/params_f32.bin",
]
HQ_VOCODER = [
    "main/model/hq/vocoder/weights_q8.bin",
    "main/model/hq/vocoder/params_f32.bin",
]
ACOUSTIC_FIXTURE = [
    "tools/fixtures/hq_acoustic/ids.i32",
    "tools/fixtures/hq_acoustic/durations.i32",
    "tools/fixtures/hq_acoustic/features.f32",
]
FARGAN_FIXTURE = [
    "tools/fixtures/hq_acoustic/features.f32",
    "tools/fixtures/hq_fargan/audio.f32",
]
ESPEAK_NAMES = """common mnemonics error ieee80 compiledata compiledict
dictionary encoding intonation langopts numbers phoneme phonemelist readclause
setlengths soundicon spect ssml synthdata synthesize tr_languages translate
translateword voices wavegen speech espeak_api""".split()
ESPEAK_SOURCES = [f"components/espeak-ng/libespeak-ng/{name}.c"
                   for name in ESPEAK_NAMES]
ESPEAK_SOURCES += [f"components/espeak-ng/ucd-tools/{name}.c" for name in
                   "case categories ctype proplist scripts tostring".split()]
SAN_FLAGS = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
KNOWN_LUT_DIAGNOSTIC = {
    "max_abs": (0.228855401, 0.000001),
    "rmse": (0.0204251801, 0.0000001),
    "corr": (0.877365673485, 0.000001),
}


class ValidationFailure(RuntimeError):
    pass


def run(label: str, command: list[str], expected: int = 0,
        capture: bool = False) -> subprocess.CompletedProcess[str]:
    print(f"\n=== {label} ===", flush=True)
    result = subprocess.run(command, cwd=ROOT, text=True,
                            stdout=subprocess.PIPE if capture else None,
                            stderr=subprocess.STDOUT if capture else None,
                            check=False)
    if capture and result.stdout:
        print(result.stdout, end="" if result.stdout.endswith("\n") else "\n")
    if result.returncode != expected:
        raise ValidationFailure(
            f"{label}: expected rc={expected}, got rc={result.returncode}")
    if expected == 0:
        print(f"[OK] {label}")
    return result


def compile_case(label: str, output: Path, sources: list[str],
                 flags: list[str]) -> None:
    run(label, [CC, *flags, *sources, "-lm", "-o", str(output)])


def mutate_float(source: str, destination: Path, index: int, value: float) -> None:
    data = bytearray((ROOT / source).read_bytes())
    struct.pack_into("<f", data, index * struct.calcsize("<f"), value)
    destination.write_bytes(data)


def validate_known_lut_diagnostic(output: str) -> dict[str, float]:
    shape = re.search(
        r"frames=142 samples=22720 rc=0 max_abs=(\S+) rmse=(\S+) corr=(\S+) "
        r"lut_integrity=ok lut_max_error=(\S+) reference_finite=yes "
        r"audio_finite=yes non_silent=yes", output)
    if not shape:
        raise ValidationFailure("HQ vocoder LUT: unexpected failure shape")
    values = dict(zip(("max_abs", "rmse", "corr", "lut_error"),
                      map(float, shape.groups())))
    if not all(math.isfinite(value) for value in values.values()):
        raise ValidationFailure("HQ vocoder LUT: non-finite diagnostic")
    for name, (expected, tolerance) in KNOWN_LUT_DIAGNOSTIC.items():
        if abs(values[name] - expected) > tolerance:
            raise ValidationFailure(
                f"HQ vocoder LUT: {name}={values[name]:.12g} outside "
                f"known {expected:.12g} +/- {tolerance:.1g}")
    return values


def report_unavailable_vendor_targets() -> None:
    targets = {
        "vendor PiperLite fp32 golden": [
            "third_party/sanotts/mcu/src/snt_piperlite.c",
            "third_party/sanotts/mcu/test/piperlite_golden_test.c",
            "third_party/sanotts/mcu/test/golden_piperlite",
        ],
        "vendor PiperLite q8 golden": [
            "third_party/sanotts/mcu/test/piperlite_q8_golden_test.c",
            "third_party/sanotts/mcu/test/golden_piperlite",
        ],
        "vendor float frontend golden": [
            "third_party/sanotts/mcu/test/front_golden_test.c",
            "third_party/sanotts/mcu/test/golden_front",
        ],
    }
    for label, paths in targets.items():
        missing = [path for path in paths if not (ROOT / path).exists()]
        if not missing:
            raise ValidationFailure(f"{label}: sources appeared; add its gate")
        print(f"[UNAVAILABLE] {label}: missing {', '.join(missing)}")


def main() -> int:
    try:
        run("artifact manifest", ["python3", "scripts/check_artifacts.py"])
        report_unavailable_vendor_targets()
        with tempfile.TemporaryDirectory(prefix="esp32-tts-validate-", dir="/tmp") as raw:
            temp = Path(raw)
            common = ["-O2", "-std=c99", "-Wall", "-DFSD_FAST_MATH",
                      "-Ithird_party/sanotts/mcu/include",
                      "-Ithird_party/sanotts/mcu/src"]
            golden = temp / "golden"
            compile_case("legacy golden build", golden,
                         [*SANOTTS, "third_party/sanotts/mcu/test/golden_main.c"], common)
            run("legacy golden", [str(golden), FIXTURE])

            phrase = temp / "all8"
            compile_case("legacy all8 build", phrase,
                         ["tools/validate_phrase_set.c", "main/phrases.c", *SANOTTS],
                         [*common, "-Imain", "-Idemo"])
            for index in range(8):
                run(f"legacy preset {index}", [str(phrase), FIXTURE, str(index)])

            demo = temp / "demo"
            compile_case("demo parity build", demo,
                         ["tools/render_demo_reference.c", *SANOTTS],
                         [*common, "-Idemo"])
            rendered = temp / "demo-reference.f32"
            run("demo render", [str(demo), FIXTURE, str(rendered)])
            run("demo byte parity", ["cmp", "-s", str(rendered),
                                     "demo/reference_audio.bin"])
            run("serial fixed-golden self-test",
                ["python3", "tools/capture_serial.py", "--self-test"])
            run("serial demo self-test",
                ["python3", "tools/capture_demo.py", "--self-test"])
            run("HQ capture negative checks",
                ["python3", "tools/capture_hq.py", "--self-test"])

            kristin = temp / "kristin"
            compile_case("Kristin build", kristin,
                         ["tools/kristin_q8_host_test.c",
                          "third_party/sanotts/mcu/src/snt_front_f32.c",
                          "third_party/sanotts/mcu/src/snt_piperlite_q8.c",
                          "third_party/sanotts/mcu/src/snt_kristin_q8.c"],
                         ["-O2", "-std=c11", "-Wall",
                          "-Ithird_party/sanotts/mcu/include"])
            run("Kristin", [str(kristin), "main/model/kristin_q8/front_f32.bin",
                            "main/model/kristin_q8/meta_q8.bin",
                            "main/model/kristin_q8/weights_q8.bin"])

            for name, extra in (("default", []),
                                ("FAST_MATH", ["-DHQ_ACOUSTIC_FAST_MATH"])):
                acoustic = temp / f"acoustic-{name}"
                compile_case(f"HQ acoustic {name} build", acoustic,
                             ["tools/hq_acoustic_host_test.c", "main/hq_acoustic.c"],
                             ["-O2", "-std=c99", "-Wall", *extra, "-Imain"])
                run(f"HQ acoustic {name}",
                    [str(acoustic), *HQ_ACOUSTIC, *ACOUSTIC_FIXTURE])

            bounds = temp / "acoustic-bounds"
            compile_case("HQ acoustic bounds sanitized build", bounds,
                         ["tools/hq_acoustic_bounds_test.c", "main/hq_acoustic.c"],
                         ["-std=c11", "-Wall", "-Wextra", "-Werror", *SAN_FLAGS,
                          "-Imain"])
            run("HQ acoustic bounds sanitized",
                [str(bounds), *HQ_ACOUSTIC, ACOUSTIC_FIXTURE[0]])

            fargan = temp / "fargan"
            compile_case("HQ vocoder exact build", fargan,
                         ["tools/hq_fargan_host_test.c", "main/hq_fargan.c"],
                         ["-O2", "-std=c99", "-Wall", "-Imain"])
            run("HQ vocoder exact", [str(fargan), *HQ_VOCODER, *FARGAN_FIXTURE])

            progressive = temp / "fargan-progressive"
            compile_case("HQ progressive vocoder build", progressive,
                         ["tools/hq_progressive_test.c", "main/hq_fargan.c"],
                         ["-O2", "-std=c11", "-Wall", "-Wextra", "-Werror",
                          "-Imain"])
            run("HQ progressive vocoder", [str(progressive), *HQ_VOCODER,
                                             FARGAN_FIXTURE[0]])

            nan_params = temp / "vocoder-params-nan.f32"
            mutate_float(HQ_VOCODER[1], nan_params, 384, float("nan"))
            rejected = run("HQ vocoder rejects NaN output", [str(fargan),
                HQ_VOCODER[0], str(nan_params), *FARGAN_FIXTURE], 1, True)
            if "audio_finite=no" not in (rejected.stdout or ""):
                raise ValidationFailure("HQ vocoder NaN-output mutation did not reach output")

            for kind, value in (("NaN", float("nan")), ("Inf", float("inf"))):
                bad_reference = temp / f"vocoder-reference-{kind.lower()}.f32"
                mutate_float(FARGAN_FIXTURE[1], bad_reference, 0, value)
                rejected = run(f"HQ vocoder rejects {kind} reference",
                    [str(fargan), *HQ_VOCODER, FARGAN_FIXTURE[0],
                     str(bad_reference)], 1, True)
                if "reference_finite=no" not in (rejected.stdout or ""):
                    raise ValidationFailure(
                        f"HQ vocoder {kind}-reference mutation was not detected")

            zero_weights = temp / "vocoder-weights-zero.bin"
            zero_params = temp / "vocoder-params-zero.f32"
            zero_reference = temp / "vocoder-reference-zero.f32"
            zero_weights.write_bytes(bytes((ROOT / HQ_VOCODER[0]).stat().st_size))
            zero_params.write_bytes(bytes((ROOT / HQ_VOCODER[1]).stat().st_size))
            zero_reference.write_bytes(bytes((ROOT / FARGAN_FIXTURE[1]).stat().st_size))
            rejected = run("HQ vocoder rejects silent output/reference",
                [str(fargan), str(zero_weights), str(zero_params),
                 FARGAN_FIXTURE[0], str(zero_reference)], 1, True)
            if "non_silent=no" not in (rejected.stdout or ""):
                raise ValidationFailure("HQ vocoder silent mutation was not detected")

            lut = temp / "fargan-lut"
            compile_case("HQ vocoder LUT diagnostic build", lut,
                         ["tools/hq_fargan_lut_host_test.c", "main/hq_fargan.c"],
                         ["-O2", "-std=c99", "-Wall", "-Imain"])
            diagnostic = run("HQ vocoder LUT diagnostic", [str(lut), *HQ_VOCODER,
                *FARGAN_FIXTURE, "main/model/hq_tanh_lut_f32.bin"], 1, True)
            lut_metrics = validate_known_lut_diagnostic(diagnostic.stdout or "")
            print("[NUMERICAL FAIL] HQ vocoder LUT: rc=1 at unchanged thresholds; "
                  f"known corr={lut_metrics['corr']:.3f} diagnostic is unchanged")

            half_lut = bytearray(
                (ROOT / "main/model/hq_tanh_lut_f32.bin").read_bytes())
            for offset in range(0, len(half_lut), struct.calcsize("<f")):
                value = struct.unpack_from("<f", half_lut, offset)[0]
                struct.pack_into("<f", half_lut, offset, value * 0.5)
            half_lut_path = temp / "tanh-lut-half.f32"
            half_lut_path.write_bytes(half_lut)
            corrupted = run("HQ vocoder rejects halved LUT", [str(lut),
                *HQ_VOCODER, *FARGAN_FIXTURE, str(half_lut_path)], 3, True)
            if "lut_integrity=fail" not in (corrupted.stdout or ""):
                raise ValidationFailure("HQ vocoder halved LUT was not detected")

            wrong_reference = temp / "vocoder-reference-half.f32"
            reference = bytearray((ROOT / FARGAN_FIXTURE[1]).read_bytes())
            for offset in range(0, len(reference), struct.calcsize("<f")):
                value = struct.unpack_from("<f", reference, offset)[0]
                struct.pack_into("<f", reference, offset, value * 0.5)
            wrong_reference.write_bytes(reference)
            unrelated = run("HQ vocoder unrelated LUT numerical failure",
                [str(lut), *HQ_VOCODER, FARGAN_FIXTURE[0], str(wrong_reference),
                 "main/model/hq_tanh_lut_f32.bin"], 1, True)
            try:
                validate_known_lut_diagnostic(unrelated.stdout or "")
            except ValidationFailure:
                print("[OK] HQ vocoder LUT runner rejected unrelated numeric failure")
            else:
                raise ValidationFailure(
                    "HQ vocoder LUT runner accepted unrelated numeric failure")

            lut_nonfinite = run("HQ vocoder LUT rejects NaN reference", [str(lut),
                *HQ_VOCODER, FARGAN_FIXTURE[0],
                str(temp / "vocoder-reference-nan.f32"),
                "main/model/hq_tanh_lut_f32.bin"], 4, True)
            if "reference_finite=no" not in (lut_nonfinite.stdout or ""):
                raise ValidationFailure("HQ vocoder LUT NaN reference was not detected")

            cache = temp / "cache"
            compile_case("HQ cache equivalence sanitized build", cache,
                         ["tools/hq_cache_test.c", "main/hq_fargan.c"],
                         ["-O1", "-std=c11", "-Wall", "-Wextra", "-Werror",
                          *SAN_FLAGS, "-Imain"])
            run("HQ cache equivalence sanitized", [str(cache), *HQ_VOCODER,
                FARGAN_FIXTURE[0], "main/model/hq_tanh_lut_f32.bin"])

            dense_float = temp / "dense-float"
            compile_case("HQ dense float exact sanitized build", dense_float,
                         ["tools/hq_dense_float_exact_test.c"],
                         ["-O2", "-std=c11", "-Wall", "-Wextra", "-Werror",
                          *SAN_FLAGS, "-Imain"])
            run("HQ dense float exact sanitized", [str(dense_float), *HQ_VOCODER])

            invalid_layout = run("HQ resident cache boundary compile rejection",
                [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Imain",
                 "-DSNT_HQ_FARGAN_Q8_TILE", "-DSNT_HQ_FARGAN_Q8_RESIDENT",
                 "-DSNT_HQ_FARGAN_FLOAT_CACHE_LIMIT=22353", "-c",
                 "main/hq_fargan.c", "-o", str(temp / "invalid-cache.o")], 1, True)
            if "resident q8 layout leaves less than the minimum tile" not in (
                    invalid_layout.stdout or ""):
                raise ValidationFailure("HQ invalid resident layout lacked diagnostic")

            cache_configs = (
                ("production resident-20560", ["-DSNT_HQ_FARGAN_Q8_RESIDENT",
                                                "-DSNT_HQ_FARGAN_FLOAT_CACHE_LIMIT=20560"]),
                ("resident boundary-22352", ["-DSNT_HQ_FARGAN_Q8_RESIDENT",
                                              "-DSNT_HQ_FARGAN_FLOAT_CACHE_LIMIT=22352"]),
                ("tile-only-20560", ["-DSNT_HQ_FARGAN_FLOAT_CACHE_LIMIT=20560"]),
            )
            for name, configuration in cache_configs:
                production_cache = temp / f"cache-{name}"
                compile_case(f"HQ {name} sanitized build", production_cache,
                             ["tools/hq_runtime_experiment_test.c",
                              "main/hq_fargan.c"],
                             ["-O1", "-std=c11", "-Wall", "-Wextra", "-Werror",
                              *SAN_FLAGS, "-Imain",
                              "-DSNT_HQ_FARGAN_HOST_MATVEC",
                              "-DSNT_HQ_FARGAN_Q8_TILE", *configuration])
                run(f"HQ {name} sanitized", [str(production_cache),
                    *HQ_VOCODER, FARGAN_FIXTURE[0],
                    "main/model/hq_tanh_lut_f32.bin"])

            g2p_obj, test_obj, g2p = temp / "g2p.o", temp / "g2p-test.o", temp / "g2p"
            g2p_inc = ["-Itools/host_stubs", "-Imain/g2p",
                       "-Icomponents/espeak-ng/include",
                       "-Icomponents/espeak-ng/include/compat"]
            strict = ["-std=gnu11", "-Wall", "-Wextra", "-Werror", *SAN_FLAGS]
            run("G2P production wrapper sanitized build", [CC, *strict, *g2p_inc,
                "-Despeak_ng_InitializePath=host_espeak_ng_InitializePath", "-c",
                "main/g2p/esp_g2p.c", "-o", str(g2p_obj)])
            run("G2P regression harness sanitized build", [CC, *strict, *g2p_inc,
                "-c", "tools/g2p_runtime_test.c", "-o", str(test_obj)])
            vendor_inc = ["-Icomponents/espeak-ng/include/compat",
                          "-Icomponents/espeak-ng/include",
                          "-Icomponents/espeak-ng/ucd-tools/include",
                          "-Icomponents/espeak-ng/libespeak-ng",
                          "-Icomponents/espeak-ng"]
            run("vendored eSpeak G2P sanitized link", [CC, "-std=gnu11", "-w",
                "-DHAVE_CONFIG_H", "-DLIBESPEAK_NG_EXPORT=1", *SAN_FLAGS,
                *vendor_inc, *ESPEAK_SOURCES, str(g2p_obj), str(test_obj),
                "-pthread", "-lm", "-o", str(g2p)])
            run("G2P production regression sanitized", [str(g2p), "spiffs"])
            run("HTTP and serial request contracts sanitized",
                ["python3", "tools/request_contract_test.py"])
            run("binary serial transport sanitized", ["python3", "tools/serial_tx_test.py"])
            run("browser request and WAV contracts", ["node", "tools/web_ui_test.js"])
            run("progressive capture and stream contracts", ["python3", "tools/progressive_capture_test.py"])
            run("progressive sculpture contracts", ["node", "tools/progressive_ui_test.js"])
            run("architecture inventory regressions",
                ["python3", "tools/arch_inventory_test.py"])
        print("\nValidation complete: all fatal gates passed; the LUT diagnostic "
              "remains NUMERICAL FAIL with documented perceptual acceptance.")
        return 0
    except ValidationFailure as error:
        print(f"\n[FATAL] {error}")
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
