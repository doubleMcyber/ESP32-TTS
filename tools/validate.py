#!/usr/bin/env python3
"""Run the complete repeatable hardware-free ESP32-TTS validation suite."""

from __future__ import annotations

import os
from pathlib import Path
import re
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

            lut = temp / "fargan-lut"
            compile_case("HQ vocoder LUT diagnostic build", lut,
                         ["tools/hq_fargan_lut_host_test.c", "main/hq_fargan.c"],
                         ["-O2", "-std=c99", "-Wall", "-Imain"])
            diagnostic = run("HQ vocoder LUT diagnostic", [str(lut), *HQ_VOCODER,
                *FARGAN_FIXTURE, "main/model/hq_tanh_lut_f32.bin"], 1, True)
            shape = re.search(r"frames=142 samples=22720 rc=0 max_abs=\S+ "
                              r"rmse=\S+ corr=\S+", diagnostic.stdout or "")
            if not shape:
                raise ValidationFailure("HQ vocoder LUT: unexpected failure shape")
            print("[NUMERICAL FAIL] HQ vocoder LUT: rc=1 at unchanged thresholds; "
                  "documented perceptual acceptance remains in effect")

            cache = temp / "cache"
            compile_case("HQ cache equivalence sanitized build", cache,
                         ["tools/hq_cache_test.c", "main/hq_fargan.c"],
                         ["-O1", "-std=c11", "-Wall", "-Wextra", "-Werror",
                          *SAN_FLAGS, "-Imain"])
            run("HQ cache equivalence sanitized", [str(cache), *HQ_VOCODER,
                FARGAN_FIXTURE[0], "main/model/hq_tanh_lut_f32.bin"])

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
            run("browser request and WAV contracts", ["node", "tools/web_ui_test.js"])
        print("\nValidation complete: all fatal gates passed; the LUT diagnostic "
              "remains NUMERICAL FAIL with documented perceptual acceptance.")
        return 0
    except ValidationFailure as error:
        print(f"\n[FATAL] {error}")
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
