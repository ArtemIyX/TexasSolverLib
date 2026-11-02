#!/usr/bin/env python3
"""Run one fresh, bounded F1 ExternalCompactInt32 measurement prefix."""
from __future__ import annotations

import argparse
import csv
import hashlib
import json
import os
import platform
import queue
import shutil
import subprocess
import sys
import threading
import time
import zipfile
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[2]
TEMPLATE = ROOT / "configs/multiway/f1_checkpoint_qualification_50k_v1.cfg"
BUCKETS = ROOT / "artifacts/f1_sizing_v1/buckets/buckets.bin"


def utc_now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(4 * 1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest().upper()


def fnv_valid(data: bytes) -> bool:
    if len(data) < 8:
        return False
    value = 14695981039346656037
    for byte in data[:-8]:
        value = ((value ^ byte) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    stored = int.from_bytes(data[-8:], "little")
    return (value or 1) == stored


def physical_memory_total() -> int | None:
    if os.name == "nt":
        import ctypes
        from ctypes import wintypes
        class MemoryStatus(ctypes.Structure):
            _fields_ = [("dwLength", wintypes.DWORD), ("dwMemoryLoad", wintypes.DWORD),
                        ("ullTotalPhys", ctypes.c_ulonglong), ("ullAvailPhys", ctypes.c_ulonglong),
                        ("ullTotalPageFile", ctypes.c_ulonglong), ("ullAvailPageFile", ctypes.c_ulonglong),
                        ("ullTotalVirtual", ctypes.c_ulonglong), ("ullAvailVirtual", ctypes.c_ulonglong),
                        ("ullAvailExtendedVirtual", ctypes.c_ulonglong)]
        status = MemoryStatus(); status.dwLength = ctypes.sizeof(status)
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel.GlobalMemoryStatusEx.argtypes = [ctypes.POINTER(MemoryStatus)]
        kernel.GlobalMemoryStatusEx.restype = wintypes.BOOL
        return int(status.ullTotalPhys) if kernel.GlobalMemoryStatusEx(ctypes.byref(status)) else None
    try:
        return os.sysconf("SC_PHYS_PAGES") * os.sysconf("SC_PAGE_SIZE")
    except (ValueError, OSError):
        return None


def stable_store_usage(store: Path) -> dict[str, int]:
    names = ("TRAINING_CURRENT", "catalog/CURRENT", "rows/CURRENT", "pages/CURRENT")
    before: list[bytes | None] = []
    for name in names:
        path = store / name
        if name != "TRAINING_CURRENT" and not path.is_file():
            before.append(None)
        else:
            before.append(path.read_bytes())
    training = before[0]
    if training is None or len(training) not in (104, 112) or training[:8] != b"TXMWGEN1" or int.from_bytes(training[8:12], "little") not in (1, 2) or not fnv_valid(training):
        raise ValueError("invalid external training manifest")
    training_generation = int.from_bytes(training[16:24], "little")
    live_bytes = 0
    temp_bytes = 0
    for component in ("catalog", "rows", "pages"):
        raw = before[names.index(f"{component}/CURRENT")]
        if raw is None:
            continue
        if len(raw) < 48 or raw[:8] != b"TXMWEXT1" or int.from_bytes(raw[8:12], "little") != 1 or not fnv_valid(raw):
            raise ValueError(f"invalid storage manifest: {component}/CURRENT")
        payload_bytes = int.from_bytes(raw[12:16], "little")
        count = int.from_bytes(raw[24:32], "little")
        if count > 1_000_000 or len(raw) != 48 + count * 24:
            raise ValueError(f"invalid storage reference count: {component}/CURRENT")
        for index in range(count):
            offset = 40 + index * 24
            generation = int.from_bytes(raw[offset:offset + 8], "little")
            records = int.from_bytes(raw[offset + 8:offset + 16], "little")
            base = store / component / f"run_{generation}"
            expected_data = records * (payload_bytes + 8)
            expected_index = records * 8
            if (base.with_suffix(".dat").stat().st_size != expected_data or
                    base.with_suffix(".idx").stat().st_size != expected_index):
                raise ValueError(f"storage segment length mismatch: {base}")
            live_bytes += expected_data + expected_index
        for temporary in (store / component).glob("*.tmp"):
            if temporary.name.startswith("run_") and temporary.name.endswith((".dat.tmp", ".idx.tmp")):
                temp_bytes += temporary.stat().st_size
    stored_bytes = sum(path.stat().st_size for path in store.rglob("*") if path.is_file())
    after = []
    for name in names:
        path = store / name
        if name != "TRAINING_CURRENT" and not path.is_file():
            after.append(None)
        else:
            after.append(path.read_bytes())
    if before != after:
        raise RuntimeError("storage manifests changed during observation")
    if live_bytes <= 0:
        raise ValueError("live storage bytes unavailable")
    return {"live_bytes": live_bytes, "store_bytes": stored_bytes, "compaction_temp_bytes": temp_bytes,
            "training_generation": training_generation}


def p99_stop(cycles: list[dict[str, float]]) -> str | None:
    cohorts = []
    for index in range(0, len(cycles) - 1, 2):
        pair = cycles[index:index + 2]
        cohorts.append({"first_cycle": index + 1, "p99_ms": max(x["duration_ms"] for x in pair),
                        "live_bytes": max(x["live_bytes"] for x in pair)})
    for index in range(2, len(cohorts)):
        first, second, third = cohorts[index - 2:index + 1]
        if (first["p99_ms"] < second["p99_ms"] < third["p99_ms"] and
                first["live_bytes"] < second["live_bytes"] < third["live_bytes"]):
            return "three increasing P99 cohorts"
    if len(cycles) >= 5 and len(cycles) % 2 == 1 and len(cohorts) >= 2:
        first, second = cohorts[-2:]
        partial = cycles[-1]
        if (first["p99_ms"] < second["p99_ms"] < partial["duration_ms"] and
                first["live_bytes"] < second["live_bytes"] < partial["live_bytes"]):
            return "third P99 cohort lower bound increased"
    return None


def process_sample(pid: int, process: subprocess.Popen[bytes]) -> dict[str, Any]:
    if os.name == "nt":
        import ctypes
        from ctypes import wintypes

        class Counters(ctypes.Structure):
            _fields_ = [("cb", wintypes.DWORD), ("PageFaultCount", wintypes.DWORD),
                        ("PeakWorkingSetSize", ctypes.c_size_t), ("WorkingSetSize", ctypes.c_size_t),
                        ("QuotaPeakPagedPoolUsage", ctypes.c_size_t), ("QuotaPagedPoolUsage", ctypes.c_size_t),
                        ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t), ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
                        ("PagefileUsage", ctypes.c_size_t), ("PeakPagefileUsage", ctypes.c_size_t),
                        ("PrivateUsage", ctypes.c_size_t)]

        class IoCounters(ctypes.Structure):
            _fields_ = [(name, ctypes.c_ulonglong) for name in
                        ("ReadOperationCount", "WriteOperationCount", "OtherOperationCount", "ReadTransferCount", "WriteTransferCount", "OtherTransferCount")]

        class MemoryStatus(ctypes.Structure):
            _fields_ = [("dwLength", wintypes.DWORD), ("dwMemoryLoad", wintypes.DWORD),
                        ("ullTotalPhys", ctypes.c_ulonglong), ("ullAvailPhys", ctypes.c_ulonglong),
                        ("ullTotalPageFile", ctypes.c_ulonglong), ("ullAvailPageFile", ctypes.c_ulonglong),
                        ("ullTotalVirtual", ctypes.c_ulonglong), ("ullAvailVirtual", ctypes.c_ulonglong),
                        ("ullAvailExtendedVirtual", ctypes.c_ulonglong)]
        handle = wintypes.HANDLE(int(process._handle))
        counters = Counters(); counters.cb = ctypes.sizeof(counters)
        io = IoCounters(); mem = MemoryStatus(); mem.dwLength = ctypes.sizeof(mem)
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        psapi = ctypes.WinDLL("psapi", use_last_error=True)
        psapi.GetProcessMemoryInfo.argtypes = [wintypes.HANDLE, ctypes.POINTER(Counters), wintypes.DWORD]
        psapi.GetProcessMemoryInfo.restype = wintypes.BOOL
        kernel.GlobalMemoryStatusEx.argtypes = [ctypes.POINTER(MemoryStatus)]
        kernel.GlobalMemoryStatusEx.restype = wintypes.BOOL
        kernel.GetProcessIoCounters.argtypes = [wintypes.HANDLE, ctypes.POINTER(IoCounters)]
        kernel.GetProcessIoCounters.restype = wintypes.BOOL
        class FileTime(ctypes.Structure):
            _fields_ = [("low", wintypes.DWORD), ("high", wintypes.DWORD)]
        kernel.GetProcessTimes.argtypes = [wintypes.HANDLE, ctypes.POINTER(FileTime), ctypes.POINTER(FileTime), ctypes.POINTER(FileTime), ctypes.POINTER(FileTime)]
        kernel.GetProcessTimes.restype = wintypes.BOOL
        if not psapi.GetProcessMemoryInfo(handle, ctypes.byref(counters), counters.cb):
            raise OSError(ctypes.get_last_error(), "GetProcessMemoryInfo failed")
        if not kernel.GlobalMemoryStatusEx(ctypes.byref(mem)):
            raise OSError(ctypes.get_last_error(), "GlobalMemoryStatusEx failed")
        io_ok = bool(kernel.GetProcessIoCounters(handle, ctypes.byref(io)))
        created, exited, kernel_time, user_time = FileTime(), FileTime(), FileTime(), FileTime()
        cpu_ok = bool(kernel.GetProcessTimes(handle, ctypes.byref(created), ctypes.byref(exited), ctypes.byref(kernel_time), ctypes.byref(user_time)))
        def filetime_seconds(value: FileTime) -> float:
            return ((value.high << 32) | value.low) / 10_000_000
        return {"working_set_bytes": counters.WorkingSetSize, "peak_working_set_bytes": counters.PeakWorkingSetSize,
                "private_commit_bytes": counters.PrivateUsage, "available_physical_bytes": mem.ullAvailPhys,
                "user_cpu_seconds": filetime_seconds(user_time) if cpu_ok else None,
                "kernel_cpu_seconds": filetime_seconds(kernel_time) if cpu_ok else None,
                "read_operations": io.ReadOperationCount if io_ok else None,
                "write_operations": io.WriteOperationCount if io_ok else None,
                "other_operations": io.OtherOperationCount if io_ok else None,
                "read_bytes": io.ReadTransferCount if io_ok else None,
                "write_bytes": io.WriteTransferCount if io_ok else None,
                "other_bytes": io.OtherTransferCount if io_ok else None,
                "io_semantics": "process I/O, not physical-device traffic"}
    stat = Path(f"/proc/{pid}/stat").read_text().split()
    status = {}
    for line in Path(f"/proc/{pid}/status").read_text().splitlines():
        key, _, value = line.partition(":")
        status[key] = value.strip()
    io_data = {}
    try:
        for line in Path(f"/proc/{pid}/io").read_text().splitlines():
            key, value = line.split(":", 1); io_data[key] = int(value)
    except OSError:
        pass
    available = None
    for line in Path("/proc/meminfo").read_text().splitlines():
        if line.startswith("MemAvailable:"):
            available = int(line.split()[1]) * 1024
            break
    page = os.sysconf("SC_PAGE_SIZE")
    return {"working_set_bytes": int(status["VmRSS"].split()[0]) * 1024,
            "peak_working_set_bytes": int(status["VmHWM"].split()[0]) * 1024 if "VmHWM" in status else None,
            "private_commit_bytes": int(status["VmData"].split()[0]) * 1024 if "VmData" in status else None,
            "available_physical_bytes": available,
            "user_cpu_seconds": int(stat[13]) / os.sysconf("SC_CLK_TCK"),
            "kernel_cpu_seconds": int(stat[14]) / os.sysconf("SC_CLK_TCK"),
            "read_operations": io_data.get("syscr"), "write_operations": io_data.get("syscw"),
            "other_operations": None, "read_bytes": io_data.get("read_bytes"),
            "write_bytes": io_data.get("write_bytes"), "other_bytes": None,
            "io_semantics": "Linux process counters; not physical-device traffic"}


def analyze(run_dir: Path) -> None:
    command = [sys.executable, str(Path(__file__).with_name("analyze_f1_measurements.py")), "--run-dir", str(run_dir)]
    result = subprocess.run(command, cwd=ROOT)
    if result.returncode:
        raise RuntimeError(f"offline analyzer failed with exit code {result.returncode}")


def copy_tracy_output(process: subprocess.Popen[bytes], output_path: Path,
                      events: queue.Queue[tuple[str, float, str]]) -> None:
    if process.stdout is None:
        return
    with output_path.open("wb") as output:
        for line in iter(process.stdout.readline, b""):
            output.write(line)
            output.flush()
            if b"Timer resolution:" in line or b"Connected to " in line:
                events.put(("connected", time.monotonic(), utc_now()))


def export_tracy_zones(exporter: Path, trace_path: Path, run_dir: Path) -> list[str]:
    errors: list[str] = []
    for suffix, extra in (("inclusive", []), ("self", ["-e"])):
        output_path = run_dir / f"tracy_zones_{suffix}.raw.csv"
        error_path = run_dir / f"tracy_zones_{suffix}.stderr.log"
        command = [str(exporter), *extra, "-f", "mw.", str(trace_path)]
        try:
            with output_path.open("wb") as output, error_path.open("wb") as error:
                result = subprocess.run(command, cwd=ROOT, stdout=output, stderr=error,
                                        timeout=120, check=False)
            if result.returncode != 0:
                errors.append(f"Tracy {suffix} zone export exited with code {result.returncode}")
            elif output_path.stat().st_size == 0:
                errors.append(f"Tracy {suffix} zone export produced an empty CSV")
        except subprocess.TimeoutExpired:
            errors.append(f"Tracy {suffix} zone export exceeded 120 seconds")
        except OSError as exc:
            errors.append(f"Tracy {suffix} zone export failed: {exc}")
    return errors


def training_config_lines(template_text: str, replacements: dict[str, Path], *,
                          profile_search_stages: bool, negative_row_cache: bool,
                          profile_external_row_lookups: bool,
                          profile_external_row_lookup_detail: bool) -> list[str]:
    """Build measurement config overrides without changing the F1 workload profile."""
    seen: set[str] = set()
    lines: list[str] = []
    forbidden = ("profile_search_stages", "negative_row_cache_enabled", "profile_external_row_lookups",
                 "profile_external_row_lookup_detail")
    for line in template_text.splitlines():
        key, separator, _ = line.partition("=")
        if separator and key in forbidden:
            raise RuntimeError(f"F1 template must not set {key}")
        if separator and key in replacements:
            if key in seen:
                raise RuntimeError(f"duplicate configuration key: {key}")
            seen.add(key)
            line = f"{key}={replacements[key]}"
        lines.append(line)
    if seen != replacements.keys():
        raise RuntimeError(f"missing configuration keys: {sorted(replacements.keys() - seen)}")
    if profile_search_stages:
        lines.append("profile_search_stages=true")
    lines.append(f"negative_row_cache_enabled={'true' if negative_row_cache else 'false'}")
    lines.append(f"profile_external_row_lookups={'true' if profile_external_row_lookups else 'false'}")
    lines.append(f"profile_external_row_lookup_detail={'true' if profile_external_row_lookup_detail else 'false'}")
    return lines


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--trainer", required=True, type=Path)
    parser.add_argument("--seconds", type=int, default=180)
    parser.add_argument("--batch-cap", type=int, default=8)
    parser.add_argument("--workers", type=int, default=1,
                        help="requested training worker count (1..16; capped by batch-cap)")
    parser.add_argument("--run-id")
    parser.add_argument("--negative-row-cache", choices=("on", "off"), default="on",
                        help="enable or disable negative row caching for a controlled comparison")
    parser.add_argument("--profile-search-stages", action="store_true",
                        help="enable intrusive per-decision stage clocks for diagnostic runs")
    parser.add_argument("--profile-external-row-lookups", action="store_true",
                        help="enable intrusive per-store-lookup clocks for diagnostic runs")
    parser.add_argument("--profile-external-row-lookup-detail", action="store_true",
                        help="enable detailed row index/data lookup counters and stage timings for diagnostic runs")
    parser.add_argument("--tracy", action="store_true",
                        help="capture an explicit Tracy-enabled F1 trainer")
    parser.add_argument("--tracy-capture-path", type=Path,
                        help="Tracy 0.14.1 tracy-capture executable")
    parser.add_argument("--tracy-csvexport-path", type=Path,
                        help="Tracy 0.14.1 tracy-csvexport executable")
    parser.add_argument("--tracy-port", type=int, default=8086)
    args = parser.parse_args()
    if not 1 <= args.seconds <= 600 or not 1 <= args.batch_cap < 50:
        parser.error("seconds must be 1..600 and batch-cap must be 1..49")
    if not 1 <= args.workers <= 16:
        parser.error("workers must be 1..16")
    effective_workers = min(args.workers, args.batch_cap)
    if not 1 <= args.tracy_port <= 65535:
        parser.error("tracy-port must be in 1..65535")
    trainer = args.trainer.resolve(strict=True)
    if not trainer.is_file() or (os.name == "nt" and trainer.suffix.lower() != ".exe"):
        parser.error("trainer must be an existing executable")
    tracy_capture: Path | None = None
    tracy_csvexport: Path | None = None
    if args.tracy:
        if trainer.stem != "texas_multiway_train_tracy" or "RelWithDebInfo" not in trainer.parts:
            parser.error("--tracy requires the RelWithDebInfo texas_multiway_train_tracy executable")
        executable_suffix = ".exe" if os.name == "nt" else ""
        capture_candidate = args.tracy_capture_path or (ROOT / "build-tracy-capture" / "RelWithDebInfo" / f"tracy-capture{executable_suffix}")
        csv_candidate = args.tracy_csvexport_path or (ROOT / "build-tracy-csvexport" / "RelWithDebInfo" / f"tracy-csvexport{executable_suffix}")
        try:
            tracy_capture = capture_candidate.resolve(strict=True)
            tracy_csvexport = csv_candidate.resolve(strict=True)
        except OSError as exc:
            parser.error(f"Tracy capture/export tool unavailable: {exc}")
        if not tracy_capture.is_file() or tracy_capture.stem != "tracy-capture":
            parser.error("Tracy capture path must name an existing tracy-capture executable")
        if not tracy_csvexport.is_file() or tracy_csvexport.stem != "tracy-csvexport":
            parser.error("Tracy CSV path must name an existing tracy-csvexport executable")
    elif args.tracy_capture_path or args.tracy_csvexport_path:
        parser.error("--tracy-capture-path and --tracy-csvexport-path require --tracy")
    if not TEMPLATE.is_file() or not BUCKETS.is_file():
        parser.error("missing F1 50K config template or bucket artifact")
    run_id = args.run_id or "f1_measurement_" + datetime.now().strftime("%Y%m%d_%H%M%S")
    if not run_id.startswith("f1_measurement_") or any(c not in "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-" for c in run_id):
        parser.error("run-id must start with f1_measurement_ and contain only letters, digits, '_' or '-'")
    run_dir = ROOT / "tmp" / run_id
    if run_dir.exists():
        parser.error(f"refusing to reuse existing output directory: {run_dir}")
    required = 16 * 1024**3 + 320 * 1024**2
    if shutil.disk_usage(run_dir.parent).free < required:
        parser.error("insufficient free disk for the 50K storage preflight and reserve")
    run_dir.mkdir(parents=True)
    store = run_dir / "store"
    config = run_dir / "training.conf"
    replacements = {"storage_directory": store, "output_path": run_dir / "policy.mwfb",
                    "report_path": run_dir / "report.json", "checkpoint_dir": run_dir / "checkpoints",
                    "log_path": run_dir / "training.log"}
    config_lines = training_config_lines(TEMPLATE.read_text(encoding="utf-8"), replacements,
        profile_search_stages=args.profile_search_stages,
        negative_row_cache=args.negative_row_cache == "on",
        profile_external_row_lookups=args.profile_external_row_lookups,
        profile_external_row_lookup_detail=args.profile_external_row_lookup_detail)
    config.write_text("\n".join(config_lines) + "\n", encoding="utf-8")
    trainer_hash, bucket_hash = sha256(trainer), sha256(BUCKETS)
    config_hash = sha256(config)
    argv = [str(trainer), "--config", str(config), "--batches", str(args.batch_cap), "--threads", str(effective_workers),
            "--scheduler", "fixed", "--pb12-targeted-coverage", "--pb12-disk-amplification-bound",
            "--progress", "true", "--progress-every", "1", "--progress-memory", "true", "--progress-speed", "true"]
    manifest = {"schema_version": 1, "run_id": run_id, "measurement_only": True,
                "created_utc": utc_now(), "deadline_seconds": args.seconds, "batch_cap": args.batch_cap,
                "source_profile_id": "F1-QUAL-50K-12-v1", "profile_target_trajectories": 50000,
                "executable": str(trainer), "executable_sha256": trainer_hash,
                "build_configuration": next((part for part in trainer.parts if part in ("Debug", "Release", "RelWithDebInfo", "MinSizeRel")), "unknown; see trainer provenance log"), "configuration": str(config),
                "configuration_sha256": config_hash, "input": str(BUCKETS), "input_bytes": BUCKETS.stat().st_size,
                "input_sha256": bucket_hash, "command_arguments": argv[1:], "machine": {
                    "computer": platform.node(), "os": platform.platform(), "logical_processors": os.cpu_count()},
                "fixed_profile": {"players": 6, "bucket_counts": "12/12/12", "backend": "ExternalCompactInt32",
                    "worker_count": effective_workers, "trajectories_per_batch": 1000, "seed": 1, "checkpoint_interval": 1,
                    "synchronous_durability": True, "maximum_public_states": 5_000_000,
                    "maximum_sparse_rows": 5_000_000, "maximum_sparse_values": 100_000_000,
                    "public_catalog_cache_bytes": 67_108_864, "row_page_cache_bytes": 268_435_456},
                "diagnostic_overrides": {"batch_argument": args.batch_cap, "deadline_seconds": args.seconds,
                    "requested_worker_count": args.workers, "effective_worker_count": effective_workers,
                    "fresh_output_paths": str(run_dir), "profile_search_stages": args.profile_search_stages,
                    "profile_external_row_lookups": args.profile_external_row_lookups,
                    "external_row_lookup_profile_scope": "per row-index ExternalRecordStore lookup under the store lock; includes cache/filter/index/run/read work, excludes mutex wait, and overlaps lower-level read timers",
                    "external_row_lookup_profile_overhead": "disabled by default; enabled mode adds steady_clock reads around every row-presence store lookup and can materially perturb lookup-heavy timings",
                    "profile_external_row_lookup_detail": args.profile_external_row_lookup_detail,
                    "external_row_lookup_detail_profile_scope": "opt-in scalar and bulk row-store cache/search composition with run-size bins, plus bounded catalog compaction input lineage, accounted bytes, and phase timings; excludes mutex wait",
                    "external_row_lookup_detail_profile_overhead": "disabled by default; enabled mode adds row lookup counter updates, two steady_clock reads per scalar index/data operation, and four phase intervals per catalog compaction with a fixed 16-event history; use diagnostic runs only",
                    "negative_row_cache_enabled": args.negative_row_cache == "on"}, "input_hashing": "completed before trainer launch; may warm the OS file cache",
                "total_physical_memory_bytes": physical_memory_total()}
    if args.tracy:
        trace_path = run_dir / f"{run_id}.tracy"
        manifest["tracy"] = {"enabled": True, "client_version": "0.14.1",
            "capture_executable": str(tracy_capture), "capture_sha256": sha256(tracy_capture),
            "capture_arguments": ["-o", str(trace_path), "-a", "127.0.0.1", "-p", str(args.tracy_port),
                                  "-f", "-s", str(args.seconds + 30), "-m", "6"],
            "csv_export_executable": str(tracy_csvexport), "csv_export_sha256": sha256(tracy_csvexport),
            "trace_path": str(trace_path), "trace_in_handoff": False,
            "sampling": False, "callstacks": False, "allocation_events": False,
            "capture_memory_limit_percent": 6,
            "connection_timeout_seconds": min(60, args.seconds)}
    else:
        manifest["tracy"] = {"enabled": False}
    (run_dir / "measurement_manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    started_wall = time.time(); started_mono = time.monotonic(); deadline = started_mono + args.seconds
    monitor_path = run_dir / "monitor.jsonl"
    journal_path: Path | None = None
    journal_offset = 0; pending = b""; batches = 0; checkpoints = 0; generation = 0
    journal_checkpoint_generations: set[int] = set()
    seen_manifests: set[str] = set(); missing_since: float | None = None
    checkpoint_path = run_dir / "checkpoints/latest.bin"
    last_checkpoint_stamp: tuple[int, int] | None = None; previous_checkpoint_time: float | None = None
    cycles: list[dict[str, float]] = []; last_disk_time = 0.0; last_disk: dict[str, int] | None = None
    resources_path = run_dir / "resources.csv"
    resource_fields = ["utc", "elapsed_seconds", "collector_cost_ms", "working_set_bytes", "peak_working_set_bytes",
        "private_commit_bytes", "available_physical_bytes", "user_cpu_seconds", "kernel_cpu_seconds", "read_operations",
        "write_operations", "other_operations", "read_bytes", "write_bytes", "other_bytes", "io_semantics"]
    stop_reason = "trainer failure"; stop_class = "failure"; exit_code: int | None = None
    max_rss = 0; max_private = 0; min_available: int | None = None
    events: list[dict[str, Any]] = []
    process: subprocess.Popen[bytes] | None = None
    tracy_process: subprocess.Popen[bytes] | None = None
    tracy_reader: threading.Thread | None = None
    tracy_events: queue.Queue[tuple[str, float, str]] = queue.Queue()
    tracy_connected_at: float | None = None
    tracy_connect_deadline: float | None = None
    tracy_connect_timeout_seconds = min(60, args.seconds)
    tracy_errors: list[str] = []
    tracy_capture_ended_before_trainer = False
    trace_path = run_dir / f"{run_id}.tracy" if args.tracy else None
    deadline_event = threading.Event()
    scan_jobs: queue.Queue[tuple[str, float, int] | None] = queue.Queue(maxsize=1)
    scan_results: queue.Queue[tuple[str, float, int, dict[str, int] | None, str | None]] = queue.Queue()
    scan_inflight_since: float | None = None
    scan_worker_stop = threading.Event()

    def scan_worker() -> None:
        while not scan_worker_stop.is_set():
            try:
                request = scan_jobs.get(timeout=0.1)
            except queue.Empty:
                continue
            if request is None:
                return
            kind, checkpoint_time, checkpoint_generation = request
            retry_deadline = time.monotonic() + 25
            while True:
                try:
                    usage = stable_store_usage(store)
                    scan_results.put((kind, checkpoint_time, checkpoint_generation, usage, None))
                    break
                except RuntimeError as exc:
                    if "changed during observation" not in str(exc) or time.monotonic() >= retry_deadline:
                        scan_results.put((kind, checkpoint_time, checkpoint_generation, None, str(exc)))
                        break
                    time.sleep(0.025)
                except FileNotFoundError as exc:
                    if time.monotonic() >= retry_deadline:
                        scan_results.put((kind, checkpoint_time, checkpoint_generation, None, str(exc)))
                        break
                    time.sleep(0.025)
                except Exception as exc:
                    scan_results.put((kind, checkpoint_time, checkpoint_generation, None, str(exc)))
                    break

    threading.Thread(target=scan_worker, name="f1-store-observer", daemon=True).start()
    start_mon = {"event": "start", "utc": utc_now(), "deadline_seconds": args.seconds,
                 "executable_sha256": trainer_hash, "configuration_sha256": config_hash,
                 "input_sha256": bucket_hash, "p99_gate": "active"}

    def emit(event: dict[str, Any]) -> None:
        events.append(event)
        with monitor_path.open("a", encoding="utf-8", newline="\n") as out:
            out.write(json.dumps(event, separators=(",", ":")) + "\n")
            out.flush(); os.fsync(out.fileno())

    emit(start_mon)
    try:
        if args.tracy:
            assert tracy_capture is not None and trace_path is not None
            tracy_arguments = [str(tracy_capture), *manifest["tracy"]["capture_arguments"]]
            if os.name == "nt":
                capture_flags = getattr(subprocess, "CREATE_NEW_PROCESS_GROUP", 0)
                with (run_dir / "tracy_capture.stderr.log").open("wb") as capture_stderr:
                    tracy_process = subprocess.Popen(tracy_arguments, cwd=ROOT, stdout=subprocess.PIPE,
                                                     stderr=capture_stderr, creationflags=capture_flags)
            else:
                with (run_dir / "tracy_capture.stderr.log").open("wb") as capture_stderr:
                    tracy_process = subprocess.Popen(tracy_arguments, cwd=ROOT, stdout=subprocess.PIPE,
                                                     stderr=capture_stderr, start_new_session=True)
            tracy_reader = threading.Thread(target=copy_tracy_output,
                args=(tracy_process, run_dir / "tracy_capture.stdout.log", tracy_events),
                name="f1-tracy-output", daemon=True)
            tracy_reader.start()
            emit({"event": "tracy_capture_started", "utc": utc_now(), "pid": tracy_process.pid,
                  "path": str(tracy_capture), "trace_path": str(trace_path), "arguments": tracy_arguments[1:]})
        if os.name == "nt":
            creationflags = getattr(subprocess, "CREATE_NEW_PROCESS_GROUP", 0)
            process = subprocess.Popen(argv, cwd=ROOT, stdout=(run_dir / "stdout.log").open("wb"),
                                       stderr=(run_dir / "stderr.log").open("wb"), creationflags=creationflags)
        else:
            process = subprocess.Popen(argv, cwd=ROOT, stdout=(run_dir / "stdout.log").open("wb"),
                                       stderr=(run_dir / "stderr.log").open("wb"), start_new_session=True)
        def enforce_deadline() -> None:
            deadline_event.set()
            if process and process.poll() is None:
                try: process.terminate()
                except OSError: pass

        watchdog = threading.Timer(max(0.0, deadline - time.monotonic()), enforce_deadline)
        watchdog.daemon = True
        watchdog.start()
        if args.tracy:
            tracy_connect_deadline = time.monotonic() + tracy_connect_timeout_seconds
        emit({"event": "process", "pid": process.pid, "process_start_utc": utc_now(), "process_path": str(trainer)})
        with resources_path.open("w", newline="", encoding="utf-8") as csv_file:
            writer = csv.DictWriter(csv_file, fieldnames=resource_fields); writer.writeheader()
            last_sample = 0.0
            while process.poll() is None:
                loop_start = time.monotonic(); now = time.time()
                if args.tracy:
                    while True:
                        try:
                            event_name, connected_at, connected_utc = tracy_events.get_nowait()
                        except queue.Empty:
                            break
                        if event_name == "connected" and tracy_connected_at is None:
                            tracy_connected_at = connected_at
                            connection_gap = max(0.0, connected_at - started_mono)
                            manifest["tracy"]["connection_gap_seconds"] = connection_gap
                            manifest["tracy"]["connected_utc"] = connected_utc
                            emit({"event": "tracy_connected", "utc": connected_utc,
                                  "connection_gap_seconds": connection_gap, "capture_pid": tracy_process.pid if tracy_process else None})
                    if not tracy_capture_ended_before_trainer and (tracy_process is None or tracy_process.poll() is not None):
                        tracy_capture_ended_before_trainer = True
                        exit_code_capture = tracy_process.returncode if tracy_process else None
                        message = ("Tracy capture ended before the trainer; training continued without further capture. "
                                   f"Capture exit code: {exit_code_capture}; configured memory cap: "
                                   f"{manifest['tracy']['capture_memory_limit_percent']}% of physical memory. "
                                   "The capture may have reached its memory cap or disconnected.")
                        tracy_errors.append(message)
                        emit({"event": "tracy_capture_ended_early", "utc": utc_now(),
                              "reason": message, "exit_code": exit_code_capture,
                              "memory_limit_percent": manifest["tracy"]["capture_memory_limit_percent"]})
                        continue
                    if (not tracy_capture_ended_before_trainer and tracy_connected_at is None
                            and tracy_connect_deadline is not None and time.monotonic() >= tracy_connect_deadline):
                        tracy_capture_ended_before_trainer = True
                        message = ("Tracy collector did not connect before its bounded timeout; "
                                   "training continued without Tracy.")
                        tracy_errors.append(message)
                        emit({"event": "tracy_connection_timeout", "utc": utc_now(),
                              "reason": message, "timeout_seconds": tracy_connect_timeout_seconds})
                        tracy_process.terminate()
                        try: tracy_process.wait(timeout=3)
                        except subprocess.TimeoutExpired:
                            tracy_process.kill()
                            try: tracy_process.wait(timeout=3)
                            except subprocess.TimeoutExpired: tracy_errors.append("Tracy capture process could not be reaped after connection timeout")
                        continue
                if time.monotonic() >= deadline:
                    stop_reason = "absolute trainer deadline reached"; stop_class = "deadline"
                    emit({"event": "deadline_stop", "utc": utc_now(), "seconds": args.seconds})
                    process.terminate()
                    try: process.wait(timeout=10)
                    except subprocess.TimeoutExpired: process.kill(); process.wait(timeout=5)
                    break
                if scan_inflight_since is not None and time.monotonic() - scan_inflight_since > 30:
                    stop_reason = "stable storage observation exceeded 30 seconds"; stop_class = "hard_gate"
                    process.terminate()
                    try: process.wait(timeout=10)
                    except subprocess.TimeoutExpired: process.kill(); process.wait(timeout=5)
                    emit({"event": "disk_monitor_stop", "utc": utc_now(), "reason": stop_reason})
                    break
                while True:
                    try:
                        kind, checkpoint_time, checkpoint_generation, usage, scan_error = scan_results.get_nowait()
                    except queue.Empty:
                        break
                    scan_inflight_since = None
                    if scan_error or usage is None:
                        stop_reason = "disk telemetry unavailable"; stop_class = "hard_gate"
                        emit({"event": "disk_monitor_stop", "utc": utc_now(), "kind": kind, "error": scan_error})
                        process.terminate()
                        try: process.wait(timeout=10)
                        except subprocess.TimeoutExpired: process.kill(); process.wait(timeout=5)
                        break
                    if kind == "checkpoint" and usage.get("training_generation") != checkpoint_generation:
                        stop_reason = "checkpoint and stable store generation mismatch"; stop_class = "hard_gate"
                        emit({"event": "generation_mismatch", "utc": utc_now(), "checkpoint_generation": checkpoint_generation,
                              "store_generation": usage.get("training_generation")})
                        process.terminate()
                        try: process.wait(timeout=10)
                        except subprocess.TimeoutExpired: process.kill(); process.wait(timeout=5)
                        break
                    last_disk = usage
                    ratio = usage["store_bytes"] / usage["live_bytes"]
                    emit({"event": "disk", "utc": utc_now(), **usage, "amplification": ratio, "kind": kind})
                    if ratio > 3:
                        stop_reason = "disk amplification exceeded 3x"; stop_class = "hard_gate"
                        process.terminate()
                        try: process.wait(timeout=10)
                        except subprocess.TimeoutExpired: process.kill(); process.wait(timeout=5)
                        break
                    if kind == "checkpoint":
                        checkpoints += 1
                        if previous_checkpoint_time is not None:
                            cycle = {"duration_ms": (checkpoint_time - previous_checkpoint_time) * 1000,
                                     "live_bytes": float(usage["live_bytes"])}
                            if cycle["duration_ms"] <= 0: raise ValueError("checkpoint cycle timestamp invalid")
                            cycles.append(cycle)
                            emit({"event": "checkpoint_cycle", "ordinal": len(cycles), **cycle})
                            gate = p99_stop(cycles)
                            if gate:
                                stop_reason = gate; stop_class = "hard_gate"
                                emit({"event": "p99_stop", "utc": utc_now(), "reason": gate})
                                process.terminate()
                                try: process.wait(timeout=10)
                                except subprocess.TimeoutExpired: process.kill(); process.wait(timeout=5)
                                break
                        emit({"event": "checkpoint_observed", "ordinal": checkpoints, "utc": utc_now(),
                              "storage_generation": checkpoint_generation, "live_bytes": usage["live_bytes"]})
                        previous_checkpoint_time = checkpoint_time
                    if process.poll() is not None:
                        break
                if process.poll() is not None:
                    break
                sample = process_sample(process.pid, process)
                rss = sample.get("working_set_bytes") or 0; private = sample.get("private_commit_bytes")
                if rss > 40 * 1024**3 or (private is not None and private > 48 * 1024**3) or (sample.get("available_physical_bytes") is not None and sample["available_physical_bytes"] < 3 * 1024**3):
                    stop_reason = "existing memory hard gate exceeded"; stop_class = "hard_gate"
                    process.terminate()
                    try: process.wait(timeout=10)
                    except subprocess.TimeoutExpired: process.kill(); process.wait(timeout=5)
                    emit({"event": "memory_stop", "utc": utc_now(), "reason": stop_reason})
                    break
                max_rss = max(max_rss, rss)
                if private is not None: max_private = max(max_private, private)
                available = sample.get("available_physical_bytes")
                if available is not None: min_available = available if min_available is None else min(min_available, available)
                if time.monotonic() - last_sample >= 1:
                    sample.update({"event": "resources", "utc": utc_now(), "elapsed_seconds": time.monotonic() - started_mono,
                                   "collector_cost_ms": (time.monotonic() - loop_start) * 1000})
                    writer.writerow({key: value for key, value in sample.items() if key in resource_fields}); csv_file.flush()
                    emit(sample); last_sample = time.monotonic()
                journals = list(run_dir.glob("training.log.diagnostics.*.jsonl"))
                if len(journals) > 1: raise RuntimeError("multiple trainer diagnostic journals appeared")
                if journals:
                    journal_path = journals[0]
                    with journal_path.open("rb") as jf:
                        jf.seek(journal_offset); data = jf.read(65536); journal_offset += len(data)
                    lines = (pending + data).split(b"\n"); pending = lines.pop()
                    for raw in lines:
                        if not raw: continue
                        item = json.loads(raw)
                        if not isinstance(item, dict) or "event" not in item: raise ValueError("journal record has no event field")
                        if item["event"] == "batch":
                            if item.get("workflow_batch") != batches + 1 or item.get("storage_generation", 0) <= generation: raise ValueError("invalid journal batch/generation sequence")
                            batches += 1; generation = int(item["storage_generation"])
                        elif item["event"] == "checkpoint":
                            if item.get("workflow_batch") != batches or item.get("storage_generation") != generation: raise ValueError("checkpoint generation mismatch")
                            journal_checkpoint_generations.add(generation)
                names = ("TRAINING_CURRENT", "catalog/CURRENT", "rows/CURRENT", "pages/CURRENT")
                present = {name for name in names if (store / name).is_file()}
                missing = len(seen_manifests - present)
                seen_manifests |= present
                has_files = store.exists() and next((path for path in store.rglob("*") if path.is_file()), None) is not None
                training_present = (store / "TRAINING_CURRENT").is_file()
                if has_files and not training_present:
                    missing_since = missing_since or time.monotonic()
                else:
                    missing_since = None
                if missing or (has_files and not training_present and missing_since and time.monotonic() - missing_since > 30):
                    stop_reason = "storage manifest disappeared or remained unavailable"; stop_class = "hard_gate"
                    process.terminate()
                    try: process.wait(timeout=10)
                    except subprocess.TimeoutExpired: process.kill(); process.wait(timeout=5)
                    emit({"event": "manifest_stop", "utc": utc_now(), "reason": stop_reason}); break
                # One asynchronous stable scan at a time; no recursive scan is started per sample.
                if training_present and time.monotonic() - last_disk_time >= 1:
                    last_disk_time = time.monotonic()
                    if scan_inflight_since is None:
                        scan_jobs.put_nowait(("periodic", 0.0, 0))
                        scan_inflight_since = time.monotonic()
                if checkpoint_path.exists():
                    info = checkpoint_path.stat(); stamp = (info.st_size, info.st_mtime_ns)
                    if stamp != last_checkpoint_stamp:
                        header = checkpoint_path.read_bytes()[:88]
                        if len(header) != 88 or header[:8] != b"TXMWCP61" or int.from_bytes(header[8:12], "little") != 6:
                            raise ValueError("invalid external checkpoint header")
                        generation_at_checkpoint = int.from_bytes(header[72:80], "little")
                        if generation_at_checkpoint not in journal_checkpoint_generations:
                            time.sleep(0.01)
                            continue
                        checkpoint_time = info.st_mtime_ns / 1e9
                        if scan_inflight_since is None:
                            scan_jobs.put_nowait(("checkpoint", checkpoint_time, generation_at_checkpoint))
                            scan_inflight_since = time.monotonic()
                            last_checkpoint_stamp = stamp
                time.sleep(max(0.01, min(0.25, deadline - time.monotonic())))
            if process.poll() is None:
                process.wait(timeout=10)
            exit_code = process.returncode
            watchdog.cancel()
            scan_worker_stop.set()
            if deadline_event.is_set() and stop_class == "failure":
                stop_class = "deadline"; stop_reason = "absolute trainer deadline reached"
            if stop_class == "failure":
                if exit_code == 0: stop_class = "diagnostic_completion"; stop_reason = "trainer completed"
                elif stop_reason == "trainer failure": stop_reason = f"trainer exited with code {exit_code}"
    except Exception as exc:
        stop_reason = str(exc); stop_class = "failure"
        if process and process.poll() is None:
            process.terminate()
            try: process.wait(timeout=10)
            except subprocess.TimeoutExpired: process.kill(); process.wait(timeout=5)
        emit({"event": "collector_error", "utc": utc_now(), "message": stop_reason})
    finally:
        if args.tracy and tracy_process is not None:
            while True:
                try:
                    event_name, connected_at, connected_utc = tracy_events.get_nowait()
                except queue.Empty:
                    break
                if event_name == "connected" and tracy_connected_at is None:
                    tracy_connected_at = connected_at
                    connection_gap = max(0.0, connected_at - started_mono)
                    manifest["tracy"]["connection_gap_seconds"] = connection_gap
                    manifest["tracy"]["connected_utc"] = connected_utc
                    emit({"event": "tracy_connected", "utc": connected_utc,
                          "connection_gap_seconds": connection_gap, "capture_pid": tracy_process.pid})
            if tracy_connected_at is not None and tracy_process.poll() is None:
                try:
                    tracy_process.wait(timeout=20)
                except subprocess.TimeoutExpired:
                    tracy_errors.append("Tracy capture did not finish within 20 seconds after trainer shutdown")
            if tracy_process.poll() is None:
                tracy_process.terminate()
                try: tracy_process.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    tracy_process.kill()
                    try: tracy_process.wait(timeout=3)
                    except subprocess.TimeoutExpired: tracy_errors.append("Tracy capture process could not be reaped")
            if tracy_reader is not None:
                tracy_reader.join(timeout=2)
            trace_bytes = trace_path.stat().st_size if trace_path is not None and trace_path.is_file() else 0
            if tracy_process.returncode not in (0, None):
                tracy_errors.append(f"Tracy capture exited with code {tracy_process.returncode}")
            if trace_bytes <= 0:
                tracy_errors.append("Tracy capture did not produce a nonempty trace")
            manifest["tracy"].update({"capture_pid": tracy_process.pid,
                "capture_exit_code": tracy_process.returncode, "trace_bytes": trace_bytes,
                "capture_ended_before_trainer": tracy_capture_ended_before_trainer,
                "connection_gap_seconds": manifest["tracy"].get("connection_gap_seconds")})
            emit({"event": "tracy_capture_stopped", "utc": utc_now(), "pid": tracy_process.pid,
                  "exit_code": tracy_process.returncode, "trace_path": str(trace_path), "trace_bytes": trace_bytes,
                  "errors": list(tracy_errors)})
        scan_worker_stop.set()
        elapsed = time.monotonic() - started_mono
        end = {"event": "end", "utc": utc_now(), "reason": stop_reason, "stop_class": stop_class,
               "exit_code": exit_code, "elapsed_seconds": elapsed, "completed_batches": batches,
               "checkpoints": checkpoints, "cycles_observed": len(cycles),
               "p99_gate": f"active; {len(cycles)} cycles observed; prefix nonqualifying",
               "sampled_peak_working_set_bytes": max_rss, "sampled_peak_private_commit_bytes": max_private,
               "minimum_available_physical_bytes": min_available, "last_disk_observation": last_disk}
        emit(end)
    if args.tracy:
        assert trace_path is not None and tracy_csvexport is not None
        if trace_path.is_file() and trace_path.stat().st_size > 0:
            tracy_errors.extend(export_tracy_zones(tracy_csvexport, trace_path, run_dir))
        elif not tracy_errors:
            tracy_errors.append("Tracy trace is unavailable; zone export skipped")
        if tracy_errors:
            (run_dir / "tracy_collector_errors.log").write_text("\n".join(tracy_errors) + "\n", encoding="utf-8")
        manifest["tracy"]["errors"] = tracy_errors
        manifest["tracy"]["zone_csv_paths"] = [str(run_dir / "tracy_zones_inclusive.raw.csv"),
                                                   str(run_dir / "tracy_zones_self.raw.csv")]
        emit({"event": "tracy_zone_export", "utc": utc_now(), "errors": list(tracy_errors)})
        (run_dir / "measurement_manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    analyze(run_dir)
    handoff = run_dir / "handoff.zip"
    print(f"Results directory: {run_dir}")
    print(f"AI handoff: {handoff}")
    print(f"Summary: {run_dir / 'summary.md'}")
    if stop_class == "failure":
        print(f"Measurement failed: {stop_reason}", file=sys.stderr)
        print(f"Trainer exit code: {exit_code}", file=sys.stderr)
        stderr_path = run_dir / "stderr.log"
        stdout_path = run_dir / "stdout.log"
        journal_paths = sorted(run_dir.glob("training.log.diagnostics.*.jsonl"), key=lambda path: path.stat().st_mtime)
        print(f"Trainer stderr: {stderr_path}", file=sys.stderr)
        print(f"Trainer stdout: {stdout_path}", file=sys.stderr)
        stderr_text = stderr_path.read_text(encoding="utf-8", errors="replace") if stderr_path.is_file() else ""
        stdout_text = stdout_path.read_text(encoding="utf-8", errors="replace") if stdout_path.is_file() else ""
        diagnostic_text = stderr_text.strip() or stdout_text.strip()
        if diagnostic_text:
            print("Trainer output tail:", file=sys.stderr)
            print("\n".join(line[:500] for line in diagnostic_text.splitlines()[-12:]), file=sys.stderr)
        else:
            print("Trainer stdout and stderr contained no error text.", file=sys.stderr)
        if journal_paths:
            print(f"Latest trainer diagnostic journal: {journal_paths[-1]}", file=sys.stderr)
        print(f"Monitor events: {monitor_path}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
