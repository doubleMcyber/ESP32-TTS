#!/usr/bin/env python3
"""Export the fixed float32 tanh interpolation table used by HQ FARGAN."""

from __future__ import annotations

import argparse
from pathlib import Path

import numpy as np


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    value = np.linspace(-8.0, 8.0, 8193, dtype=np.float64)
    table = np.tanh(value).astype("<f4")
    if table.nbytes != 32772 or not np.all(np.diff(table) >= 0):
        raise RuntimeError("invalid tanh table")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(table.tobytes())
    print(f"{args.output} bytes={table.nbytes}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
