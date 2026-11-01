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
    diagnostic_overrides = manifest.get("diagnostic_overrides", {})
    if not isinstance(diagnostic_overrides, dict):
        diagnostic_overrides = {}
    lookup_profile_enabled = diagnostic_overrides.get("profile_external_row_lookups",
                                                       manifest.get("profile_external_row_lookups"))
    lookup_profile_scope = diagnostic_overrides.get("external_row_lookup_profile_scope",
                                                    manifest.get("external_row_lookup_profile_scope"))
    lookup_profile_overhead = diagnostic_overrides.get("external_row_lookup_profile_overhead",
                                                       manifest.get("external_row_lookup_profile_overhead"))
    lookup_detail_enabled = diagnostic_overrides.get("profile_external_row_lookup_detail",
                                                    manifest.get("profile_external_row_lookup_detail"))
    lookup_detail_scope = diagnostic_overrides.get("external_row_lookup_detail_profile_scope",
                                                   manifest.get("external_row_lookup_detail_profile_scope"))
    lookup_detail_overhead = diagnostic_overrides.get("external_row_lookup_detail_profile_overhead",
                                                      manifest.get("external_row_lookup_detail_profile_overhead"))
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
        def batch_count(name: str) -> Any:
            value = row.get(name)
            return value if value is not None else row.get(f"last_batch_{name}")

        scheduled_value = batch_count("scheduled_trajectories")
        scheduled = scheduled_value if isinstance(scheduled_value, int) and scheduled_value >= 0 else 1000
        profiled_lookups = bool(row.get("profile_external_row_lookups", lookup_profile_enabled or False))
        profiled_lookup_detail = bool(row.get("row_lookup_detail_profiled", lookup_detail_enabled or False))
        elapsed_ns = row.get("elapsed_since_previous_batch_ns")
        duration = float(elapsed_ns) / 1e9 if isinstance(elapsed_ns, (int, float)) else None
        if duration is None or duration <= 0:
            errors.append(f"batch {row.get('workflow_batch')} has no valid duration")
            continue
        complete.append({"workflow_batch": row.get("workflow_batch"), "invocation_batch": row.get("invocation_batch"),
                         "storage_generation": row.get("storage_generation"), "store_committed_batch": row.get("store_committed_batch"),
                         "scheduled_trajectories": scheduled,
                         "attempted_trajectories": batch_count("attempted_trajectories"),
                         "accepted_trajectories": batch_count("accepted_trajectories"),
                         "discarded_trajectories": batch_count("discarded_trajectories"),
                         "duration_seconds": duration, "scheduled_per_second": scheduled / duration,
                         "worker_active_ns": row.get("worker_active_ns"), "admission_ns": row.get("admission_ns"),
                         "merge_ns": row.get("merge_ns"), "aggregate_commit_ns": row.get("aggregate_commit_ns"),
                         "catalog_read_ns": (row.get("catalog") or {}).get("read_ns"),
                         "rows_read_ns": (row.get("rows") or {}).get("read_ns"), "pages_read_ns": (row.get("pages") or {}).get("read_ns"),
                         "checkpoint_ns": None,
                         "checkpoint_previous_batch_ns": row.get("checkpoint_previous_batch_ns",
                                                                  row.get("checkpoint_ns")),
                         "row_lookup_profile_enabled": profiled_lookups,
                         "row_lookup_detail_profiled": profiled_lookup_detail,
                         "phase_schema": "batch-work-counts-v1" if all(isinstance(batch_count(key), int) for key in (
                             "attempted_trajectories", "accepted_trajectories", "discarded_trajectories")) else
                             "legacy journal; attempted/accepted/discarded counts unavailable"})
        extra = complete[-1]
        for key in ("batch_runner_ns", "stage_profile_enabled", "runner_prepare_ns",
                    "runner_dispatch_wait_ns", "runner_collect_ns", "runner_validation_ns",
                    "runner_admission_ns", "runner_merge_ns", "runner_finalize_ns"):
            extra[key] = row.get(key)
        for stage in ("bucket_lookup", "action_menu_generation", "public_graph_admission", "delta_merge"):
            for suffix in ("inclusive_ns", "calls"):
                key = f"{stage}_{suffix}"
                extra[key] = row.get(key) if row.get("stage_profile_enabled") else None
        for component in ("catalog", "rows", "pages"):
            component_row = row.get(component) or {}
            for key in ("runs", "lookups", "disk_reads", "cache_hits", "positive_cache_hits", "negative_cache_hits",
                        "cache_misses", "run_checks", "compactions", "compaction_ns",
                        "compaction_read_bytes", "compaction_written_bytes"):
                extra[f"{component}_{key}"] = component_row.get(key)
            extra[f"{component}_lookup_ns"] = ((row.get(component) or {}).get("lookup_ns")
                                                 if profiled_lookups and component == "rows" else None)
            extra[f"{component}_compaction_detail_event_count"] = (
                component_row.get("compaction_detail_event_count") if profiled_lookup_detail else None)
            extra[f"{component}_compaction_detail_event_history_missing"] = (
                component_row.get("compaction_detail_event_history_missing") if profiled_lookup_detail else None)
            events = component_row.get("compaction_detail_events")
            extra[f"{component}_compaction_detail_events"] = (
                json.dumps(events, separators=(",", ":")) if profiled_lookup_detail and events is not None else None)
            lookup_detail = component_row.get("lookup_detail") or {}
            for key in ("scalar_calls", "scalar_cache_hits", "scalar_positive_cache_hits",
                        "scalar_negative_cache_hits", "scalar_cache_misses", "scalar_search_hits",
                        "scalar_search_misses", "scalar_membership_misses", "bulk_calls", "bulk_keys",
                        "bulk_cache_hits", "bulk_positive_cache_hits", "bulk_negative_cache_hits",
                        "bulk_cache_misses", "bulk_search_hits", "bulk_search_misses",
                        "bulk_membership_misses", "bulk_run_checks", "bulk_range_skips",
                        "bulk_index_opens", "bulk_index_chunk_reads", "bulk_index_bytes",
                        "bulk_index_key_comparisons", "bulk_index_entries_advanced", "bulk_data_opens",
                        "bulk_data_reads", "bulk_requested_read_bytes"):
                extra[f"{component}_{key}"] = lookup_detail.get(key) if profiled_lookup_detail else None
            for scope in ("scalar", "bulk"):
                bins = lookup_detail.get(f"{scope}_size_bins", [])
                for index, bin_row in enumerate(bins if isinstance(bins, list) else []):
                    for key in ("min_records", "max_records", "run_searches", "index_opens", "index_reads", "range_skips",
                                "search_hits", "search_misses", "entries_advanced"):
                        extra[f"{component}_{scope}_size_bin_{index}_{key}"] = bin_row.get(key)
        for key in ("row_lookup_detail_calls", "external_row_index_opens", "external_row_index_reads",
                    "external_row_run_range_skips", "external_row_membership_misses",
                    "external_row_data_opens", "external_row_data_reads",
                    "external_row_requested_read_bytes", "external_row_index_open_nanoseconds",
                    "external_row_index_search_nanoseconds", "external_row_data_open_nanoseconds",
                    "external_row_data_read_nanoseconds"):
            extra[key] = row.get(key) if profiled_lookup_detail else None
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
        if batch is not None and cp.get("checkpoint_ns") is not None:
            batch["checkpoint_ns"] = cp["checkpoint_ns"]
    batch_fields = ["workflow_batch", "invocation_batch", "storage_generation", "store_committed_batch", "scheduled_trajectories", "attempted_trajectories", "accepted_trajectories", "discarded_trajectories", "duration_seconds", "scheduled_per_second", "worker_active_ns", "admission_ns", "merge_ns", "aggregate_commit_ns", "catalog_read_ns", "rows_read_ns", "pages_read_ns", "checkpoint_ns", "checkpoint_previous_batch_ns", "phase_schema", "row_lookup_profile_enabled", "row_lookup_detail_profiled"]
    batch_fields += ["batch_runner_ns", "stage_profile_enabled", "runner_prepare_ns", "runner_dispatch_wait_ns",
                     "runner_collect_ns", "runner_validation_ns", "runner_admission_ns", "runner_merge_ns",
                     "runner_finalize_ns"]
    batch_fields += [f"{stage}_{suffix}" for stage in ("bucket_lookup", "action_menu_generation", "public_graph_admission", "delta_merge") for suffix in ("inclusive_ns", "calls")]
    batch_fields += [f"{component}_{key}" for component in ("catalog", "rows", "pages") for key in (
        "runs", "lookups", "disk_reads", "cache_hits", "positive_cache_hits", "negative_cache_hits",
        "cache_misses", "run_checks", "compactions", "compaction_ns", "compaction_read_bytes",
        "compaction_written_bytes")]
    batch_fields += [f"{component}_lookup_ns" for component in ("catalog", "rows", "pages")]
    batch_fields += [f"{component}_compaction_detail_event_count" for component in ("catalog", "rows", "pages")]
    batch_fields += [f"{component}_compaction_detail_event_history_missing" for component in ("catalog", "rows", "pages")]
    batch_fields += [f"{component}_compaction_detail_events" for component in ("catalog", "rows", "pages")]
    detail_fields = ("scalar_calls", "scalar_cache_hits", "scalar_positive_cache_hits",
                     "scalar_negative_cache_hits", "scalar_cache_misses", "scalar_search_hits",
                     "scalar_search_misses", "scalar_membership_misses", "bulk_calls", "bulk_keys",
                     "bulk_cache_hits", "bulk_positive_cache_hits", "bulk_negative_cache_hits",
                     "bulk_cache_misses", "bulk_search_hits", "bulk_search_misses",
                     "bulk_membership_misses", "bulk_run_checks", "bulk_range_skips", "bulk_index_opens",
                     "bulk_index_chunk_reads", "bulk_index_bytes", "bulk_index_key_comparisons",
                     "bulk_index_entries_advanced", "bulk_data_opens", "bulk_data_reads",
                     "bulk_requested_read_bytes")
    batch_fields += [f"{component}_{key}" for component in ("catalog", "rows", "pages")
                     for key in detail_fields]
    batch_fields += [f"{component}_{scope}_size_bin_{index}_{key}"
                     for component in ("catalog", "rows", "pages")
                     for scope in ("scalar", "bulk") for index in range(4)
                     for key in ("min_records", "max_records", "run_searches", "index_opens", "index_reads", "range_skips",
                                 "search_hits", "search_misses", "entries_advanced")]
    batch_fields += ["row_lookup_detail_calls", "external_row_index_opens", "external_row_index_reads",
                     "external_row_run_range_skips", "external_row_membership_misses",
                     "external_row_data_opens", "external_row_data_reads",
                     "external_row_requested_read_bytes", "external_row_index_open_nanoseconds",
                     "external_row_index_search_nanoseconds", "external_row_data_open_nanoseconds",
                     "external_row_data_read_nanoseconds"]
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
    scheduled = sum(int(row["scheduled_trajectories"]) for row in complete)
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
    per_batch_accepted = [r.get("accepted_trajectories") for r in complete]
    accepted_total = (sum(per_batch_accepted) if complete and all(isinstance(v, int) for v in per_batch_accepted)
                      else report.get("accepted_trajectories") if isinstance(report.get("accepted_trajectories"), int) else None)
    per_batch_discarded = [r.get("discarded_trajectories") for r in complete]
    discarded_total = (sum(per_batch_discarded) if complete and all(isinstance(v, int) for v in per_batch_discarded)
                       else report.get("discarded_trajectories") if isinstance(report.get("discarded_trajectories"), int) else None)
    attempted_values = [r.get("attempted_trajectories") for r in complete]
    attempted_total = sum(attempted_values) if complete and all(isinstance(v, int) for v in attempted_values) else None
    compaction_detail_events: list[dict[str, Any]] = []
    compaction_event_history_missing = 0
    for row in complete:
        for component in ("catalog", "rows", "pages"):
            compaction_event_history_missing += int(row.get(
                f"{component}_compaction_detail_event_history_missing") or 0)
            encoded_events = row.get(f"{component}_compaction_detail_events")
            if not encoded_events:
                continue
            try:
                events = json.loads(encoded_events) if isinstance(encoded_events, str) else encoded_events
            except json.JSONDecodeError:
                errors.append(f"batch {row.get('workflow_batch')} has invalid {component} compaction detail JSON")
                continue
            if isinstance(events, list):
                compaction_detail_events.extend({"workflow_batch": row.get("workflow_batch"),
                                                 "component": component, **event}
                                                for event in events if isinstance(event, dict))
    compaction_phase_names = ("select_inputs_ns", "preflight_ns", "merge_write_ns", "publish_reclaim_ns")
    compaction_phase_nanoseconds = {
        key: quantiles([float(event[key]) for event in compaction_detail_events
                        if isinstance(event.get(key), (int, float))])
        for key in compaction_phase_names}
    row_lookup_detail_metrics = {}
    for key in ("rows_scalar_calls", "rows_scalar_cache_hits", "rows_scalar_positive_cache_hits",
                "rows_scalar_negative_cache_hits", "rows_scalar_cache_misses", "rows_scalar_search_hits",
                "rows_scalar_search_misses", "rows_bulk_calls", "rows_bulk_keys", "rows_bulk_cache_hits",
                "rows_bulk_cache_misses", "rows_bulk_search_hits", "rows_bulk_search_misses",
                "rows_bulk_run_checks", "rows_bulk_range_skips", "rows_bulk_index_chunk_reads",
                "rows_bulk_index_bytes", "rows_bulk_index_key_comparisons",
                "rows_bulk_index_entries_advanced", "rows_bulk_data_reads"):
        row_lookup_detail_metrics[key] = quantiles([float(row[key]) for row in complete
                                                    if isinstance(row.get(key), (int, float))])
    stop_reason = ended.get("stop_reason", ended.get("reason"))
    stop_class = ended.get("stop_class")
    if not stop_class:
        stop_class = "deadline" if deadline_hit else ("hard_gate" if any(r.get("event") in ("p99_stop", "memory_stop", "manifest_stop", "disk_monitor_stop") for r in monitor) or stop_reason else ("diagnostic_completion" if ended.get("exit_code") == 0 else "failure"))
    accepted_rate = accepted_total / elapsed if accepted_total is not None and elapsed and elapsed > 0 else None
    summary = {
        "run_id": manifest.get("run_id"), "stop_reason": stop_reason, "stop_class": stop_class,
        "exit_code": ended.get("exit_code"), "elapsed_seconds": elapsed, "startup_seconds": None,
        "completed_batches": len(complete), "scheduled_trajectories_completed": scheduled,
        "attempted_trajectories_completed": attempted_total,
        "accepted_trajectories_completed": accepted_total,
        "discarded_trajectories_completed": discarded_total,
        "aggregate_accepted_per_second_over_invocation_elapsed": accepted_rate,
        "aggregate_scheduled_per_second_over_invocation_elapsed": aggregate_rate,
        "checkpoint_inclusive_scheduled_per_second": checkpoint_inclusive_rate,
        "per_batch_scheduled_rate_statistics": quantiles([float(r["scheduled_per_second"]) for r in complete]),
        "phase_nanoseconds": {key: quantiles([float(r[key]) for r in complete if isinstance(r.get(key), (int, float))]) for key in ("worker_active_ns", "admission_ns", "merge_ns", "aggregate_commit_ns")},
        "coordinator_phase_nanoseconds": {key: quantiles([float(r[key]) for r in complete if isinstance(r.get(key), (int, float))]) for key in (
            "runner_prepare_ns", "runner_dispatch_wait_ns", "runner_collect_ns", "runner_validation_ns",
            "runner_admission_ns", "runner_merge_ns", "runner_finalize_ns")},
        "checkpoint_write_nanoseconds": quantiles([float(r.get("checkpoint_ns")) for r in complete if isinstance(r.get("checkpoint_ns"), (int, float))]),
        "previous_batch_checkpoint_nanoseconds": quantiles([float(r.get("checkpoint_previous_batch_ns")) for r in complete if isinstance(r.get("checkpoint_previous_batch_ns"), (int, float))]),
        "final_report_checkpoint_wall_nanoseconds": report.get("checkpoint_wall_nanoseconds"),
        "external_row_lookup_profile": {"enabled": lookup_profile_enabled,
                                         "scope": lookup_profile_scope,
                                         "overhead": lookup_profile_overhead},
        "external_row_lookup_detail_profile": {"enabled": lookup_detail_enabled,
                                                "scope": lookup_detail_scope,
                                                "overhead": lookup_detail_overhead,
                                                "scalar_bulk_metrics": row_lookup_detail_metrics,
                                                "metrics": {key: quantiles([float(r[key]) for r in complete
                                                                            if isinstance(r.get(key), (int, float))])
                                                            for key in (
                                                                "row_lookup_detail_calls", "external_row_index_opens",
                                                                "external_row_index_reads", "external_row_run_range_skips",
                                                                "external_row_membership_misses", "external_row_data_opens",
                                                                "external_row_data_reads", "external_row_requested_read_bytes",
                                                                "external_row_index_open_nanoseconds",
                                                                "external_row_index_search_nanoseconds",
                                                                "external_row_data_open_nanoseconds",
                                                                "external_row_data_read_nanoseconds")}},
        "external_compaction_detail_profile": {"enabled": lookup_detail_enabled,
                                               "event_count": len(compaction_detail_events),
                                               "event_history_missing": compaction_event_history_missing,
                                               "phase_nanoseconds": compaction_phase_nanoseconds,
                                               "events": compaction_detail_events},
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
                  "capture_ended_before_trainer": bool(tracy_manifest.get("capture_ended_before_trainer")),
                  "connection_gap_seconds": tracy_manifest.get("connection_gap_seconds"),
                  "zone_rows_in_handoff": len(tracy_zones), "top_self_time_zones": top_self_zones,
                  "errors": tracy_manifest.get("errors", []) if tracy_enabled else []},
        "errors": errors,
    }
    # Startup remains unavailable in the legacy batch journal because its timer starts after initialization.
    (root / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    limitations = ["This short diagnostic prefix is not a 50K trend or qualification.",
                   "Existing journal durations are elapsed since the prior batch callback and can include checkpoint/callback time.",
                   "Legacy journals lack per-batch work counts. External row lookup timers are opt-in, inclusive under the row-store lock, and overlap read/index/data timers; detailed index/data timings are separately opt-in and overlap the inclusive lookup and storage timers.",
                   "Worker, admission, merge, commit, compaction, checkpoint, and lookup timings have distinct scopes and may overlap; they do not form an exclusive wall-time partition.",
                   "Process I/O counters do not measure physical disk traffic; no disk rate or write amplification is inferred.",
                   "Small sample percentiles are descriptive only, not a reliable population P99."]
    lines = ["# F1 measurement summary", "", f"- Run: `{manifest.get('run_id', root.name)}`",
             f"- Stop: {summary['stop_class'] or 'unknown'}: {summary['stop_reason'] or 'no end record'}",
             f"- Elapsed: {elapsed if elapsed is not None else 'unavailable'} s; completed batches: {len(complete)}; scheduled: {scheduled}; attempted: {attempted_total if attempted_total is not None else 'unavailable'}; accepted: {accepted_total if accepted_total is not None else 'unavailable'}; discarded: {discarded_total if discarded_total is not None else 'unavailable'}",
             f"- Accepted trajectories/s across invocation elapsed: {accepted_rate if accepted_rate is not None else 'unavailable'}",
             f"- Scheduled trajectories/s across invocation elapsed: {aggregate_rate if aggregate_rate is not None else 'unavailable'}",
             f"- Descriptive per-batch scheduled rate (n={len(complete)}): {summary['per_batch_scheduled_rate_statistics']}",
             f"- CPU core equivalents over sampled interval: {cpu_cores if cpu_cores is not None else 'unavailable'}",
             f"- Sampled peak working set: {summary['sampled_peak_working_set_bytes']}; OS lifetime peak max observed: {summary['os_process_lifetime_peak_working_set_bytes_max_sample']}",
             f"- Sampled peak private commit: {summary['sampled_peak_private_commit_bytes']}; minimum available memory: {summary['minimum_available_physical_bytes']}",
             f"- P99 gate: {summary['p99_gate']}",
             ]
    if isinstance(summary["final_report_checkpoint_wall_nanoseconds"], (int, float)):
        lines.append(f"- Final report cumulative checkpoint API time: {summary['final_report_checkpoint_wall_nanoseconds']} ns.")
    coordinator_means = [f"{name.removeprefix('runner_').removesuffix('_ns')}={stats['mean'] / 1e6:.3f} ms"
                         for name, stats in summary["coordinator_phase_nanoseconds"].items()
                         if isinstance(stats.get("mean"), (int, float))]
    if coordinator_means:
        lines.append("- Mean coordinator phases per completed batch: " + ", ".join(coordinator_means)
                     + ". Dispatch/wait overlaps worker activity.")
    if lookup_profile_enabled is not None:
        lines += ["", "## External row lookup timing", "",
                  f"- Enabled: {lookup_profile_enabled}; scope: {lookup_profile_scope or 'unavailable'}; overhead: {lookup_profile_overhead or 'unavailable'}.",
                  "- Row-store lookup times are inclusive and overlap lower-level read/index timers; catalog and page lookup times are not measured by this option."]
    if lookup_detail_enabled is not None:
        lines += ["", "## External row lookup detail", "",
                  f"- Enabled: {lookup_detail_enabled}; scope: {lookup_detail_scope or 'unavailable'}; overhead: {lookup_detail_overhead or 'unavailable'}.",
                  "- Scalar and bulk lookup counters are separate. Run-size bins use the fixed record-count bounds recorded in the journal.",
                  f"- Compaction events captured: {len(compaction_detail_events)}; event histories missing from bounded rings: {compaction_event_history_missing}; phase timing summaries: {compaction_phase_nanoseconds}.",
                  "- Index/data stage timings overlap inclusive row lookup, disk-read, and storage totals. Compaction stages are diagnostic scopes; do not add them to overlapping wall timers."]
    if tracy_enabled:
        gap = tracy_manifest.get("connection_gap_seconds")
        lines += ["", "## Tracy profile", "",
                  f"- Capture: {'partial; collector ended before trainer' if tracy_manifest.get('capture_ended_before_trainer') else 'complete with trainer'}; {'connected after ' + format(float(gap), '.3f') + ' seconds' if isinstance(gap, (int, float)) else 'connection timing unavailable'}; trace retained locally at `{tracy_manifest.get('trace_path', 'unavailable')}`.",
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
