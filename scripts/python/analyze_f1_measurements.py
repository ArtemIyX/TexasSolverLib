#!/usr/bin/env python3
"""Create compact offline summaries for a bounded F1 measurement directory."""
from __future__ import annotations

import argparse
import csv
import json
import math
import statistics
import zipfile
from datetime import datetime
from pathlib import Path
from typing import Any


def read_jsonl(path: Path) -> tuple[list[dict[str, Any]], list[str]]:
    rows, errors = [], []
    if not path.exists():
        return rows, [f"missing {path.name}"]
    with path.open("r", encoding="utf-8", errors="replace") as stream:
        for number, line in enumerate(stream, 1):
            if not line.endswith("\n"):
                errors.append(f"truncated final line at {path.name}:{number}")
                continue
            try:
                value = json.loads(line)
                if isinstance(value, dict):
                    rows.append(value)
            except json.JSONDecodeError as exc:
                errors.append(f"invalid JSON at {path.name}:{number}: {exc.msg}")
    return rows, errors


def quantiles(values: list[float]) -> dict[str, float | int | None]:
    if not values:
        return {"n": 0, "mean": None, "median": None, "p50": None, "p90": None, "p95": None}
    ordered = sorted(values)

    def percentile(p: float) -> float:
        return ordered[max(0, math.ceil(p * len(ordered)) - 1)]

    return {"n": len(values), "total": sum(values), "mean": statistics.fmean(values), "median": statistics.median(values),
            "p50": percentile(.50), "p90": percentile(.90), "p95": percentile(.95)}


def write_csv(path: Path, rows: list[dict[str, Any]], fields: list[str]) -> None:
    with path.open("w", newline="", encoding="utf-8") as stream:
        writer = csv.DictWriter(stream, fieldnames=fields, extrasaction="ignore")
        writer.writeheader()
        writer.writerows(rows)


def tracy_zone_report(root: Path, errors: list[str]) -> tuple[list[dict[str, Any]], list[dict[str, Any]]]:
    tables: dict[str, dict[tuple[str, str, str], dict[str, str]]] = {}
    for kind in ("inclusive", "self"):
        path = root / f"tracy_zones_{kind}.raw.csv"
        rows: dict[tuple[str, str, str], dict[str, str]] = {}
        if path.exists():
            try:
                with path.open(newline="", encoding="utf-8", errors="replace") as stream:
                    reader = csv.DictReader(stream)
                    if not reader.fieldnames or not {"name", "total_ns", "counts"}.issubset(reader.fieldnames):
                        errors.append(f"invalid Tracy {kind} zone CSV schema")
                    else:
                        for row in reader:
                            key = (row.get("name", ""), row.get("src_file", ""), row.get("src_line", ""))
                            if key[0]:
                                rows[key] = row
            except OSError as exc:
                errors.append(f"could not read Tracy {kind} zone CSV: {exc}")
        elif manifest_tracy_enabled(root):
            errors.append(f"missing Tracy {kind} zone CSV")
        tables[kind] = rows

    inclusive, self_time = tables["inclusive"], tables["self"]
    def total(row: dict[str, str] | None) -> int:
        try:
            return int(row["total_ns"]) if row else 0
        except (KeyError, TypeError, ValueError):
            return 0

    selected = set(sorted(inclusive, key=lambda key: total(inclusive[key]), reverse=True)[:100])
    selected.update(sorted(self_time, key=lambda key: total(self_time[key]), reverse=True)[:100])
    combined: list[dict[str, Any]] = []
    for key in selected:
        inc = inclusive.get(key, {})
        own = self_time.get(key, {})
        combined.append({"name": key[0], "src_file": key[1], "src_line": key[2],
            "inclusive_total_ns": inc.get("total_ns"), "inclusive_total_pct": inc.get("total_perc"),
            "inclusive_count": inc.get("counts"), "inclusive_mean_ns": inc.get("mean_ns"),
            "inclusive_min_ns": inc.get("min_ns"), "inclusive_max_ns": inc.get("max_ns"),
            "self_total_ns": own.get("total_ns"), "self_total_pct": own.get("total_perc"),
            "self_count": own.get("counts"), "self_mean_ns": own.get("mean_ns"),
            "self_min_ns": own.get("min_ns"), "self_max_ns": own.get("max_ns")})
    combined.sort(key=lambda row: max(total(inclusive.get((row["name"], row["src_file"], row["src_line"]))),
                                      total(self_time.get((row["name"], row["src_file"], row["src_line"])))), reverse=True)
    fields = ["name", "src_file", "src_line", "inclusive_total_ns", "inclusive_total_pct", "inclusive_count",
              "inclusive_mean_ns", "inclusive_min_ns", "inclusive_max_ns", "self_total_ns", "self_total_pct",
              "self_count", "self_mean_ns", "self_min_ns", "self_max_ns"]
    if combined:
        write_csv(root / "tracy_zones.csv", combined, fields)
    top_self = sorted((row for row in combined if row.get("self_total_ns")),
                      key=lambda row: total({"total_ns": row["self_total_ns"]}), reverse=True)[:10]
    return combined, top_self


def manifest_tracy_enabled(root: Path) -> bool:
    path = root / "measurement_manifest.json"
    if not path.exists():
        return False
    try:
        return bool(json.loads(path.read_text(encoding="utf-8")).get("tracy", {}).get("enabled"))
    except (OSError, json.JSONDecodeError, AttributeError):
        return False


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--run-dir", required=True, type=Path)
    args = parser.parse_args()
    root = args.run_dir.resolve()
    if not root.is_dir():
        parser.error(f"run directory does not exist: {root}")
    errors: list[str] = []
    manifest_path = root / "measurement_manifest.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8")) if manifest_path.exists() else {}
    tracy_manifest = manifest.get("tracy", {}) if isinstance(manifest.get("tracy", {}), dict) else {}
    tracy_enabled = bool(tracy_manifest.get("enabled"))
    if tracy_enabled:
        errors.extend(str(error) for error in tracy_manifest.get("errors", []))
    monitor, monitor_errors = read_jsonl(root / "monitor.jsonl")
    errors.extend(monitor_errors)
    journals = sorted(root.glob("training.log.diagnostics.*.jsonl"))
    journal: list[dict[str, Any]] = []
    for path in journals:
        records, found = read_jsonl(path)
        journal.extend(records)
        errors.extend(found)
    if not journals:
        errors.append("missing trainer diagnostic journal; completed batches and checkpoint timing unavailable")
    resources_path = root / "resources.csv"
    resources: list[dict[str, Any]] = [r for r in monitor if r.get("event") == "resources"]
    if resources:
        resource_fields = sorted({key for row in resources for key in row})
        write_csv(resources_path, resources, resource_fields)
    elif resources_path.exists():
        with resources_path.open(newline="", encoding="utf-8") as stream:
            resources = list(csv.DictReader(stream))
    else:
        errors.append("missing resource samples")
    batches = [r for r in journal if r.get("event") == "batch"]
    checkpoints = [r for r in journal if r.get("event") == "checkpoint"]
    starts = [r for r in journal if r.get("event") == "start"]
    complete = []
    previous_elapsed: float | None = None
    for row in batches:
        scheduled = 1000
        elapsed_ns = row.get("elapsed_since_previous_batch_ns")
        duration = float(elapsed_ns) / 1e9 if isinstance(elapsed_ns, (int, float)) else None
        if duration is None or duration <= 0:
            errors.append(f"batch {row.get('workflow_batch')} has no valid duration")
            continue
        complete.append({"workflow_batch": row.get("workflow_batch"), "invocation_batch": row.get("invocation_batch"),
                         "storage_generation": row.get("storage_generation"), "store_committed_batch": row.get("store_committed_batch"),
                         "scheduled_trajectories": scheduled, "attempted_trajectories": None,
                         "accepted_trajectories": None, "discarded_trajectories": None,
                         "duration_seconds": duration, "scheduled_per_second": scheduled / duration,
                         "worker_active_ns": row.get("worker_active_ns"), "admission_ns": row.get("admission_ns"),
                         "merge_ns": row.get("merge_ns"), "aggregate_commit_ns": row.get("aggregate_commit_ns"),
                         "catalog_read_ns": (row.get("catalog") or {}).get("read_ns"),
                         "rows_read_ns": (row.get("rows") or {}).get("read_ns"), "pages_read_ns": (row.get("pages") or {}).get("read_ns"),
                         "checkpoint_ns": None, "phase_schema": "legacy journal; accepted/attempted/discarded counts unavailable"})
        previous_elapsed = duration
    end_record = next((r for r in reversed(monitor) if r.get("event") == "end"), {})
    deadline_hit = any(r.get("event") == "deadline_stop" for r in monitor) or "deadline" in str(end_record.get("reason", "")).lower()
    if deadline_hit and complete:
        last_batch = max(int(r.get("workflow_batch", 0)) for r in complete)
        if not any(int(r.get("workflow_batch", -1)) == last_batch for r in checkpoints):
            complete = [r for r in complete if int(r.get("workflow_batch", 0)) != last_batch]
            errors.append(f"batch {last_batch} excluded as incomplete at deadline (no matching checkpoint record)")
    by_batch = {int(r["workflow_batch"]): r for r in complete if r.get("workflow_batch") is not None}
    for cp in checkpoints:
        batch = by_batch.get(int(cp.get("workflow_batch", -1)))
        if batch is not None:
            batch["checkpoint_ns"] = cp.get("checkpoint_ns")
    batch_fields = ["workflow_batch", "invocation_batch", "storage_generation", "store_committed_batch", "scheduled_trajectories", "attempted_trajectories", "accepted_trajectories", "discarded_trajectories", "duration_seconds", "scheduled_per_second", "worker_active_ns", "admission_ns", "merge_ns", "aggregate_commit_ns", "catalog_read_ns", "rows_read_ns", "pages_read_ns", "checkpoint_ns", "phase_schema"]
    write_csv(root / "batches.csv", complete, batch_fields)
    resource_fields = list(resources[0]) if resources else ["utc", "elapsed_seconds", "collector_cost_ms", "working_set_bytes", "peak_working_set_bytes", "private_commit_bytes", "available_physical_bytes", "user_cpu_seconds", "kernel_cpu_seconds", "read_operations", "write_operations", "other_operations", "read_bytes", "write_bytes", "other_bytes"]
    write_csv(root / "resources.csv", resources, resource_fields)

    def numeric(name: str) -> list[float]:
        result = []
        for row in resources:
            try:
                value = float(row[name])
                if math.isfinite(value):
                    result.append(value)
            except (KeyError, TypeError, ValueError):
                continue
        return result

    started = next((r for r in monitor if r.get("event") == "start"), {})
    ended = next((r for r in reversed(monitor) if r.get("event") == "end"), {})
    elapsed = float(ended["elapsed_seconds"]) if ended.get("elapsed_seconds") is not None else None
    accepted = None
    scheduled = len(complete) * 1000
    aggregate_rate = scheduled / elapsed if elapsed and elapsed > 0 else None
    user, kernel = numeric("user_cpu_seconds"), numeric("kernel_cpu_seconds")
    cpu_cores = None
    wall_values = numeric("elapsed_seconds")
    if len(user) >= 2 and len(kernel) >= 2 and len(wall_values) >= 2:
        cpu_cores = ((user[-1] + kernel[-1]) - (user[0] + kernel[0])) / (wall_values[-1] - wall_values[0]) if wall_values[-1] > wall_values[0] else None
    disk_observations = [r for r in monitor if r.get("event") == "disk"]
    cycles_observed = [r for r in monitor if r.get("event") == "checkpoint_cycle"]
    p99_trigger = next((r for r in monitor if r.get("event") == "p99_stop"), None)
    p99_status = (f"triggered: {p99_trigger.get('reason')}" if p99_trigger else
                  f"not triggered; only {len(cycles_observed)} checkpoint cycles observed, prefix is inconclusive")
    complete_intervals = len(complete) == len(batches) and len(checkpoints) >= len(complete)
    checkpoint_inclusive_rate = scheduled / elapsed if complete_intervals and elapsed and elapsed > 0 else None
    report_path = root / "report.json"
    report = json.loads(report_path.read_text(encoding="utf-8")) if report_path.exists() else {}
    tracy_zones, top_self_zones = tracy_zone_report(root, errors)
    accepted_total = report.get("accepted_trajectories") if isinstance(report.get("accepted_trajectories"), int) else None
    stop_reason = ended.get("stop_reason", ended.get("reason"))
    stop_class = ended.get("stop_class")
    if not stop_class:
        stop_class = "deadline" if deadline_hit else ("hard_gate" if any(r.get("event") in ("p99_stop", "memory_stop", "manifest_stop", "disk_monitor_stop") for r in monitor) or stop_reason else ("diagnostic_completion" if ended.get("exit_code") == 0 else "failure"))
    accepted_rate = accepted_total / elapsed if accepted_total is not None and elapsed and elapsed > 0 else None
    summary = {
        "run_id": manifest.get("run_id"), "stop_reason": stop_reason, "stop_class": stop_class,
        "exit_code": ended.get("exit_code"), "elapsed_seconds": elapsed, "startup_seconds": None,
        "completed_batches": len(complete), "accepted_trajectories_completed": accepted_total, "scheduled_trajectories_completed": scheduled,
        "discarded_trajectories": report.get("discarded_trajectories"),
        "aggregate_accepted_per_second_over_invocation_elapsed": accepted_rate,
        "aggregate_scheduled_per_second_over_invocation_elapsed": aggregate_rate,
        "checkpoint_inclusive_scheduled_per_second": checkpoint_inclusive_rate,
        "per_batch_scheduled_rate_statistics": quantiles([float(r["scheduled_per_second"]) for r in complete]),
        "phase_nanoseconds": {key: quantiles([float(r[key]) for r in complete if isinstance(r.get(key), (int, float))]) for key in ("worker_active_ns", "admission_ns", "merge_ns", "aggregate_commit_ns")},
        "checkpoint_write_nanoseconds": quantiles([float(r.get("checkpoint_ns")) for r in complete if isinstance(r.get("checkpoint_ns"), (int, float))]),
        "checkpoint_cycle_duration_ms": quantiles([float(r.get("duration_ms")) for r in monitor if r.get("event") == "checkpoint_cycle" and isinstance(r.get("duration_ms"), (int, float))]),
        "disk_space_amplification": quantiles([float(r.get("amplification")) for r in disk_observations if isinstance(r.get("amplification"), (int, float))]),
        "cpu_core_equivalents_sampled_interval": cpu_cores,
        "sampled_peak_working_set_bytes": max([int(float(r["working_set_bytes"])) for r in resources if r.get("working_set_bytes")], default=None),
        "os_process_lifetime_peak_working_set_bytes_max_sample": max([int(float(r["peak_working_set_bytes"])) for r in resources if r.get("peak_working_set_bytes")], default=None),
        "sampled_peak_private_commit_bytes": max([int(float(r["private_commit_bytes"])) for r in resources if r.get("private_commit_bytes")], default=None),
        "minimum_available_physical_bytes": min([int(float(r["available_physical_bytes"])) for r in resources if r.get("available_physical_bytes")], default=None),
        "resource_sample_count": len(resources), "monitor_disk_observations": disk_observations,
        "p99_gate": p99_status,
        "disk_space_amplification_observations": [r.get("amplification") for r in disk_observations if r.get("amplification") is not None],
        "process_io_semantics": "Process I/O counters; not physical device traffic.", "disk_amplification": None,
        "tracy": {"enabled": tracy_enabled, "trace_path": tracy_manifest.get("trace_path"),
                  "trace_bytes": tracy_manifest.get("trace_bytes"),
                  "connection_gap_seconds": tracy_manifest.get("connection_gap_seconds"),
                  "zone_rows_in_handoff": len(tracy_zones), "top_self_time_zones": top_self_zones,
                  "errors": tracy_manifest.get("errors", []) if tracy_enabled else []},
        "errors": errors,
    }
    # Startup remains unavailable in the legacy batch journal because its timer starts after initialization.
    (root / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    limitations = ["This short diagnostic prefix is not a 50K trend or qualification.",
                   "Existing journal durations are elapsed since the prior batch callback and can include checkpoint/callback time.",
                   "The existing binary does not report accepted/attempted/discarded counts per batch; totals come from report.json when available and otherwise remain unavailable.",
                   "No explicit batch-start event, exclusive phase partition, external checkpoint subphases, or monotonic clock anchor is available.",
                   "Process I/O counters do not measure physical disk traffic; no disk rate or write amplification is inferred.",
                   "Small sample percentiles are descriptive only, not a reliable population P99."]
    lines = ["# F1 measurement summary", "", f"- Run: `{manifest.get('run_id', root.name)}`",
             f"- Stop: {summary['stop_class'] or 'unknown'}: {summary['stop_reason'] or 'no end record'}",
             f"- Elapsed: {elapsed if elapsed is not None else 'unavailable'} s; completed batches: {len(complete)}; scheduled trajectories: {scheduled}; accepted: {accepted_total if accepted_total is not None else 'unavailable'}",
             f"- Accepted trajectories/s across invocation elapsed: {accepted_rate if accepted_rate is not None else 'unavailable'}",
             f"- Scheduled trajectories/s across invocation elapsed: {aggregate_rate if aggregate_rate is not None else 'unavailable'}",
             f"- Descriptive per-batch scheduled rate (n={len(complete)}): {summary['per_batch_scheduled_rate_statistics']}",
             f"- CPU core equivalents over sampled interval: {cpu_cores if cpu_cores is not None else 'unavailable'}",
             f"- Sampled peak working set: {summary['sampled_peak_working_set_bytes']}; OS lifetime peak max observed: {summary['os_process_lifetime_peak_working_set_bytes_max_sample']}",
             f"- Sampled peak private commit: {summary['sampled_peak_private_commit_bytes']}; minimum available memory: {summary['minimum_available_physical_bytes']}",
             f"- P99 gate: {summary['p99_gate']}",
             ]
    if tracy_enabled:
        gap = tracy_manifest.get("connection_gap_seconds")
        lines += ["", "## Tracy profile", "",
                  f"- Capture: {'connected after ' + format(float(gap), '.3f') + ' seconds' if isinstance(gap, (int, float)) else 'connection timing unavailable'}; trace retained locally at `{tracy_manifest.get('trace_path', 'unavailable')}`.",
                  f"- Tracy zones in the handoff: {len(tracy_zones)}; inclusive zone times overlap, so do not sum them."]
        if top_self_zones:
            lines.append("- Largest exclusive zones:")
            lines.extend(f"  - `{row['name']}`: {float(row['self_total_ns']) / 1e9:.3f} s total across {row.get('self_count', 'unknown')} calls ({row.get('self_total_pct', 'unknown')}% of trace)."
                         for row in top_self_zones)
        if tracy_manifest.get("errors"):
            lines.extend(["- Tracy collector/export issues:", *[f"  - {error}" for error in tracy_manifest["errors"]]])
    lines += ["", "## Limits", ""] + [f"- {item}" for item in limitations]
    if errors:
        lines += ["", "## Evidence issues", ""] + [f"- {item}" for item in errors]
    (root / "summary.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
    handoff = root / "handoff.zip"
    include = [manifest_path, root / "summary.md", root / "summary.json", root / "batches.csv", root / "resources.csv", root / "monitor.jsonl", root / "stdout.log", root / "stderr.log", root / "training.conf", root / "plan.json", root / "preparation_evidence.json", root / "report.json", root / "tracy_capture.stderr.log", root / "tracy_zones.csv", root / "tracy_collector_errors.log"] + journals
    with zipfile.ZipFile(handoff, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as archive:
        for path in include:
            if path.exists() and path.is_file():
                archive.write(path, path.name)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
