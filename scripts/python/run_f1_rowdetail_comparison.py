#!/usr/bin/env python3
"""Run two sequential ABBA blocks of bounded F1 row-detail measurements."""
from __future__ import annotations

import argparse
import hashlib
import subprocess
import sys
import traceback
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TRAINER = ROOT / "build-f1/examples/RelWithDebInfo/texas_multiway_train.exe"
RUNNER = ROOT / "scripts/python/run_f1_measurement.py"
RUNS = (("A1", False), ("B1", True), ("B2", True), ("A2", False),
        ("A3", False), ("B3", True), ("B4", True), ("A4", False))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stem", default="rowdetail", help="unique run ID stem")
    args = parser.parse_args()
    trainer = TRAINER.resolve(strict=True)
    if not trainer.is_file():
        raise ValueError(f"Trainer is not a file: {trainer}")
    digest = hashlib.sha256()
    with trainer.open("rb") as source:
        for block in iter(lambda: source.read(4 * 1024 * 1024), b""):
            digest.update(block)
    print(f"Trainer: {trainer}\nSHA256: {digest.hexdigest().upper()}", flush=True)

    for name, enabled in RUNS:
        run_id = f"f1_measurement_{args.stem}_{name}"
        command = [sys.executable, str(RUNNER), "--trainer", str(trainer),
                   "--seconds", "300", "--batch-cap", "20",
                   "--negative-row-cache", "on", "--run-id", run_id]
        if enabled:
            command.append("--profile-external-row-lookup-detail")
        print(f"\nStarting {run_id} (row detail: {'on' if enabled else 'off'})", flush=True)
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
