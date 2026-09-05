#!/usr/bin/env python3
"""Export one deterministic width-64 qdq acoustic fixture."""

from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import sys

import numpy as np
import torch


HELLO_IDS = np.asarray([0, 50, 83, 54, 156, 31, 4, 0], dtype="<i4")


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def load_trainer(path: Path):
    spec = importlib.util.spec_from_file_location("hq_acoustic_trainer", path)
    if spec is None or spec.loader is None:
        raise ImportError(path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


def predicted_grid(torch_module, durations):
    ticks = durations.to(torch_module.int64).cpu().numpy()
    frames = 5 * int(ticks.sum()) // 2
    centers = (np.arange(frames, dtype=np.float64) + 0.5) / 2.5
    boundaries = np.concatenate(([0], np.cumsum(ticks)))
    owner = np.searchsorted(boundaries[1:], centers, side="right")
    phase = (centers - boundaries[owner]) / ticks[owner]
    return (torch_module.tensor(owner, dtype=torch_module.long),
            torch_module.tensor(phase, dtype=torch_module.float32))


@torch.no_grad()
def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("checkpoint", type=Path)
    parser.add_argument("trainer", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    for path in (args.checkpoint, args.trainer):
        if not path.is_file():
            raise FileNotFoundError(path)

    trainer = load_trainer(args.trainer)
    saved = torch.load(args.checkpoint, map_location="cpu", weights_only=False)
    arch = saved["architecture"]
    bounds = arch.get("correlation_bounds_normalized")
    model = trainer.DirectHeart(
        int(arch["vocab_size"]), int(arch["width"]),
        tuple(arch["token_dilations"]), tuple(arch["frame_dilations"]),
        int(arch["kernel_size"]), tuple(bounds) if bounds else None,
        int(arch.get("duration_classes", 0)),
        bool(arch.get("duration_classifier_detach", False)),
        arch.get("duration_decode", "argmax"),
        bool(arch.get("duration_classifier_adapter", False)),
        float(arch.get("duration_temperature", 1.0)), None, False,
        int(arch.get("pitch_adapter_kernel", 1)))
    model.load_state_dict(saved["state_dict"], strict=True)
    model.eval()

    ids = torch.tensor(HELLO_IDS.astype(np.int64), dtype=torch.long)
    _, duration_log, duration_logits = model.encode(ids)
    durations = trainer.predicted_durations(
        duration_log, duration_logits, 80, model.duration_decode,
        model.duration_temperature)
    owner, phase = predicted_grid(torch, durations)
    normalized, _, _ = model(ids, durations, owner, phase)
    stats = saved["train_statistics"]
    mean = torch.as_tensor(stats["mean"], dtype=torch.float32)
    std = torch.as_tensor(stats["std"], dtype=torch.float32)
    features = (normalized * std + mean).cpu().numpy().astype("<f4")
    features[:, 19] = np.clip(features[:, 19], -0.5, 0.5)
    durations_np = durations.cpu().numpy().astype("<i4")

    args.output.mkdir(parents=True, exist_ok=True)
    paths = {
        "ids": args.output / "ids.i32",
        "durations": args.output / "durations.i32",
        "features": args.output / "features.f32",
    }
    paths["ids"].write_bytes(HELLO_IDS.tobytes())
    paths["durations"].write_bytes(durations_np.tobytes())
    paths["features"].write_bytes(features.tobytes())
    manifest = {
        "checkpoint_sha256": sha256(args.checkpoint),
        "ids": HELLO_IDS.tolist(),
        "durations": durations_np.tolist(),
        "frames": len(features),
        "channels": features.shape[1],
        "files": {name: {"bytes": path.stat().st_size, "sha256": sha256(path)}
                  for name, path in paths.items()},
    }
    (args.output / "manifest.json").write_text(
        json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(json.dumps(manifest, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
