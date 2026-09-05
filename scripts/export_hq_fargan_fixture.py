#!/usr/bin/env python3
"""Export a deterministic qdq FARGAN waveform fixture."""

from __future__ import annotations

import argparse
import hashlib
import json
import importlib.util
import sys
from pathlib import Path

import numpy as np
import torch


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


@torch.inference_mode()
def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("features", type=Path)
    parser.add_argument("qdq_checkpoint", type=Path)
    parser.add_argument("fargan_module", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    for path in (args.features, args.qdq_checkpoint, args.fargan_module):
        if not path.is_file():
            raise FileNotFoundError(path)

    spec = importlib.util.spec_from_file_location("hq_fargan_model", args.fargan_module)
    if spec is None or spec.loader is None:
        raise ImportError(args.fargan_module)
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    model = module.PretrainedFargan(module.PretrainedFarganConfig().full_rank())
    ranks = {
        "fwc": 64, "fwc_gate.gate": 32,
        "gru1.input": 96, "gru1.recurrent": 32,
        "gru2.input": 48, "gru2.recurrent": 24,
        "gru3.input": 32, "gru3.recurrent": 24,
        "gru1_gate.gate": 16, "gru2_gate.gate": 16,
        "gru3_gate.gate": 16, "skip": 64, "skip_gate.gate": 16,
    }
    for name, rank in ranks.items():
        parent = model
        parts = name.split(".")
        for part in parts[:-1]:
            parent = getattr(parent, part)
        old = getattr(parent, parts[-1])
        setattr(parent, parts[-1],
                module.FactorizedQuantizedLinear(old.inputs, old.outputs, rank))
    architecture = {"preset": "device", "ranks": ranks}
    saved = torch.load(args.qdq_checkpoint, map_location="cpu", weights_only=False)
    model.load_state_dict(saved["state_dict"], strict=True)
    model.eval()

    features = np.fromfile(args.features, dtype="<f4")
    if features.size % 20:
        raise ValueError("feature fixture is not divisible by 20 channels")
    features = features.reshape(-1, 20)
    value = torch.from_numpy(features.copy())
    padded = torch.cat(
        (value[:1].repeat(5, 1), value[1:], value[-1:].repeat(2, 1)), 0
    )[None]
    raw = model(padded).squeeze(0)
    audio = raw[80:-80].cpu().numpy().astype("<f4")
    if len(audio) != len(features) * 160:
        raise RuntimeError(f"unexpected output length {len(audio)}")

    args.output.mkdir(parents=True, exist_ok=True)
    audio_path = args.output / "audio.f32"
    audio_path.write_bytes(audio.tobytes())
    manifest = {
        "feature_frames": len(features),
        "samples": len(audio),
        "architecture": architecture,
        "inputs": {
            "features": {"path": str(args.features), "sha256": sha256(args.features)},
            "qdq_checkpoint": {"path": str(args.qdq_checkpoint),
                               "sha256": sha256(args.qdq_checkpoint)},
        },
        "audio": {"bytes": audio_path.stat().st_size, "sha256": sha256(audio_path)},
    }
    (args.output / "manifest.json").write_text(
        json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(json.dumps({"frames": len(features), "samples": len(audio),
                      "sha256": manifest["audio"]["sha256"]}, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
