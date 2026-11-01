#!/usr/bin/env python3
"""Run two sequential ABBA blocks of bounded F1 cache measurements."""
from __future__ import annotations

import hashlib
import subprocess
import sys
import traceback
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TRAINER = ROOT / "build-f1/examples/RelWithDebInfo/texas_multiway_train.exe"
RUNNER = ROOT / "scripts/python/run_f1_measurement.py"
RUNS = (("A1", "off"), ("B1", "on"), ("B2", "on"), ("A2", "off"),
        ("A3", "off"), ("B3", "on"), ("B4", "on"), ("A4", "off"))


def main() -> None:
    trainer = TRAINER.resolve(strict=True)
    if not trainer.is_file():
        raise ValueError(f"Trainer is not a file: {trainer}")
    digest = hashlib.sha256()
    with trainer.open("rb") as source:
        for block in iter(lambda: source.read(4 * 1024 * 1024), b""):
            digest.update(block)
    print(f"Trainer: {trainer}\nSHA256: {digest.hexdigest().upper()}", flush=True)

    for name, mode in RUNS:
        run_id = f"f1_measurement_cache_{name}"
        command = [sys.executable, str(RUNNER), "--trainer", str(trainer),
                   "--seconds", "300", "--batch-cap", "20",
                   "--negative-row-cache", mode, "--run-id", run_id]
        print(f"\nStarting {run_id} (negative row cache: {mode})", flush=True)
        subprocess.run(command, cwd=ROOT, check=True)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("\nComparison interrupted.", file=sys.stderr, flush=True)
        sys.exit(130)
    except Exception:
        print("\nComparison failed:", file=sys.stderr, flush=True)
        traceback.print_exc()
        sys.exit(1)
