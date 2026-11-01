from __future__ import annotations

import csv
import json
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch


MODULE_PATH = Path(__file__).with_name("analyze_f1_measurements.py")
SPEC = spec_from_file_location("analyze_f1_measurements", MODULE_PATH)
assert SPEC is not None and SPEC.loader is not None
analyze_f1_measurements = module_from_spec(SPEC)
SPEC.loader.exec_module(analyze_f1_measurements)


class AnalyzeF1MeasurementsTests(unittest.TestCase):
    def test_batch_export_preserves_stage_and_split_cache_counters(self) -> None:
        with tempfile.TemporaryDirectory() as temporary_directory:
            root = Path(temporary_directory)
            (root / "measurement_manifest.json").write_text(
                json.dumps({"run_id": "f1_measurement_test", "tracy": {"enabled": False}}),
                encoding="utf-8",
            )
            (root / "monitor.jsonl").write_text(
                json.dumps({"event": "resources"}) + "\n"
                + json.dumps({"event": "end", "elapsed_seconds": 2.0, "exit_code": 0}) + "\n",
                encoding="utf-8",
            )
            journal = {
                "event": "batch",
                "workflow_batch": 1,
                "invocation_batch": 1,
                "elapsed_since_previous_batch_ns": 1_000_000_000,
                "batch_runner_ns": 900_000_000,
                "stage_profile_enabled": True,
                "bucket_lookup_inclusive_ns": 300,
                "bucket_lookup_calls": 4,
                "action_menu_generation_inclusive_ns": 200,
                "action_menu_generation_calls": 3,
                "public_graph_admission_inclusive_ns": 100,
                "public_graph_admission_calls": 2,
                "delta_merge_inclusive_ns": 50,
                "delta_merge_calls": 1,
                "rows": {
                    "cache_hits": 7,
                    "positive_cache_hits": 5,
                    "negative_cache_hits": 2,
                },
            }
            (root / "training.log.diagnostics.test.jsonl").write_text(
                json.dumps(journal) + "\n", encoding="utf-8"
            )

            with patch.object(
                sys, "argv", ["analyze_f1_measurements.py", "--run-dir", str(root)]
            ):
                self.assertEqual(analyze_f1_measurements.main(), 0)

            with (root / "batches.csv").open(newline="", encoding="utf-8") as stream:
                batch = next(csv.DictReader(stream))
            self.assertEqual(batch["batch_runner_ns"], "900000000")
            self.assertEqual(batch["bucket_lookup_inclusive_ns"], "300")
            self.assertEqual(batch["bucket_lookup_calls"], "4")
            self.assertEqual(batch["rows_positive_cache_hits"], "5")
            self.assertEqual(batch["rows_negative_cache_hits"], "2")

    def test_exports_work_counts_and_profiled_external_lookup_metrics(self) -> None:
        with tempfile.TemporaryDirectory() as temporary_directory:
            root = Path(temporary_directory)
            (root / "measurement_manifest.json").write_text(json.dumps({
                "run_id": "f1_measurement_instrumented",
                "tracy": {"enabled": False},
                "diagnostic_overrides": {
                    "profile_external_row_lookups": True,
                    "external_row_lookup_profile_scope": "store lookup; includes lower-level reads",
                    "external_row_lookup_profile_overhead": "per lookup steady_clock reads",
                    "profile_external_row_lookup_detail": True,
                    "external_row_lookup_detail_profile_scope": "per-run index/data operation counters and stage timings",
                    "external_row_lookup_detail_profile_overhead": "opt-in stage clocks around run operations",
                },
            }), encoding="utf-8")
            (root / "monitor.jsonl").write_text(
                json.dumps({"event": "resources"}) + "\n"
                + json.dumps({"event": "end", "elapsed_seconds": 3.0, "exit_code": 0}) + "\n",
                encoding="utf-8",
            )
            (root / "report.json").write_text(json.dumps({"checkpoint_wall_nanoseconds": 777}),
                                               encoding="utf-8")
            (root / "training.log.diagnostics.test.jsonl").write_text(json.dumps({
                "event": "batch", "workflow_batch": 1, "invocation_batch": 1,
                "elapsed_since_previous_batch_ns": 1_000_000_000,
                "runner_prepare_ns": 100,
                "runner_dispatch_wait_ns": 200,
                "runner_collect_ns": 300,
                "runner_validation_ns": 400,
                "runner_admission_ns": 500,
                "runner_merge_ns": 600,
                "runner_finalize_ns": 700,
                "scheduled_trajectories": 1000, "attempted_trajectories": 900,
                "accepted_trajectories": 700, "discarded_trajectories": 200,
                "profile_external_row_lookups": True,
                "row_lookup_detail_profiled": True,
                "row_lookup_detail_calls": 12,
                "external_row_index_opens": 5,
                "external_row_index_reads": 5,
                "external_row_run_range_skips": 2,
                "external_row_membership_misses": 3,
                "external_row_data_opens": 3,
                "external_row_data_reads": 3,
                "external_row_requested_read_bytes": 240,
                "external_row_index_open_nanoseconds": 100,
                "external_row_index_search_nanoseconds": 200,
                "external_row_data_open_nanoseconds": 300,
                "external_row_data_read_nanoseconds": 400,
                "checkpoint_previous_batch_ns": 333,
                "catalog": {"runs": 3, "lookups": 2, "lookup_ns": 222, "compactions": 1,
                            "compaction_ns": 500, "compaction_read_bytes": 600,
                            "compaction_written_bytes": 700,
                            "compaction_detail_event_count": 1,
                            "compaction_detail_event_history_missing": 0,
                            "compaction_detail_events": [{"input_generations": [4, 5], "input_record_count": 30,
                                                          "output_record_count": 25, "accounted_read_bytes": 300,
                                                          "merge_write_ns": 45}]},
                "rows": {"runs": 4, "lookups": 12, "disk_reads": 5, "lookup_ns": 3456, "cache_hits": 4,
                         "cache_misses": 8, "run_checks": 3,
                         "lookup_detail": {"scalar_calls": 12, "scalar_cache_hits": 4,
                                           "bulk_calls": 2, "bulk_keys": 80,
                                           "bulk_index_key_comparisons": 200,
                                           "scalar_size_bins": [{"max_records": 1024, "index_reads": 17}],
                                           "bulk_size_bins": [{"max_records": 1024, "entries_advanced": 40}]}},
                "pages": {"lookups": 1, "lookup_ns": 111},
            }) + "\n" + json.dumps({"event": "checkpoint", "workflow_batch": 1,
                                      "checkpoint_ns": 444}) + "\n", encoding="utf-8")

            with patch.object(sys, "argv", ["analyze_f1_measurements.py", "--run-dir", str(root)]):
                self.assertEqual(analyze_f1_measurements.main(), 0)

            with (root / "batches.csv").open(newline="", encoding="utf-8") as stream:
                batch = next(csv.DictReader(stream))
            self.assertEqual(batch["attempted_trajectories"], "900")
            self.assertEqual(batch["accepted_trajectories"], "700")
            self.assertEqual(batch["discarded_trajectories"], "200")
            self.assertEqual(batch["checkpoint_ns"], "444")
            self.assertEqual(batch["checkpoint_previous_batch_ns"], "333")
            self.assertEqual(batch["rows_lookups"], "12")
            self.assertEqual(batch["rows_disk_reads"], "5")
            self.assertEqual(batch["rows_lookup_ns"], "3456")
            self.assertEqual(batch["row_lookup_detail_profiled"], "True")
            self.assertEqual(batch["row_lookup_detail_calls"], "12")
            self.assertEqual(batch["external_row_index_opens"], "5")
            self.assertEqual(batch["external_row_run_range_skips"], "2")
            self.assertEqual(batch["external_row_requested_read_bytes"], "240")
            self.assertEqual(batch["external_row_index_search_nanoseconds"], "200")
            self.assertEqual(batch["catalog_lookups"], "2")
            self.assertEqual(batch["catalog_runs"], "3")
            self.assertEqual(batch["catalog_compactions"], "1")
            self.assertEqual(batch["catalog_compaction_ns"], "500")
            self.assertEqual(batch["catalog_compaction_read_bytes"], "600")
            self.assertEqual(batch["catalog_compaction_written_bytes"], "700")
            self.assertEqual(batch["catalog_compaction_detail_event_count"], "1")
            compaction_events = json.loads(batch["catalog_compaction_detail_events"])
            self.assertEqual(compaction_events[0]["input_generations"], [4, 5])
            self.assertEqual(batch["rows_scalar_calls"], "12")
            self.assertEqual(batch["rows_bulk_keys"], "80")
            self.assertEqual(batch["rows_bulk_index_key_comparisons"], "200")
            self.assertEqual(batch["rows_scalar_size_bin_0_index_reads"], "17")
            self.assertEqual(batch["rows_bulk_size_bin_0_entries_advanced"], "40")
            self.assertEqual(batch["rows_runs"], "4")
            self.assertEqual(batch["catalog_lookup_ns"], "")
            self.assertEqual(batch["pages_lookup_ns"], "")
            self.assertEqual(batch["runner_prepare_ns"], "100")
            summary = json.loads((root / "summary.json").read_text(encoding="utf-8"))
            self.assertEqual(summary["attempted_trajectories_completed"], 900)
            self.assertEqual(summary["accepted_trajectories_completed"], 700)
            self.assertEqual(summary["discarded_trajectories_completed"], 200)
            self.assertTrue(summary["external_row_lookup_profile"]["enabled"])
            self.assertEqual(summary["final_report_checkpoint_wall_nanoseconds"], 777)
            self.assertIn("includes lower-level reads", (root / "summary.md").read_text(encoding="utf-8"))
            self.assertIn("per-run index/data operation counters", (root / "summary.md").read_text(encoding="utf-8"))
            summary = json.loads((root / "summary.json").read_text(encoding="utf-8"))
            self.assertTrue(summary["external_row_lookup_detail_profile"]["enabled"])
            self.assertEqual(summary["external_compaction_detail_profile"]["event_count"], 1)
            self.assertEqual(summary["external_compaction_detail_profile"]["events"][0]["component"], "catalog")
            self.assertEqual(summary["external_row_lookup_detail_profile"]["scalar_bulk_metrics"][
                "rows_bulk_keys"]["mean"], 80)

    def test_unprofiled_lookup_timing_is_not_exported(self) -> None:
        with tempfile.TemporaryDirectory() as temporary_directory:
            root = Path(temporary_directory)
            (root / "measurement_manifest.json").write_text(json.dumps({
                "run_id": "f1_measurement_unprofiled", "tracy": {"enabled": False},
                "diagnostic_overrides": {"profile_external_row_lookups": False},
            }), encoding="utf-8")
            (root / "monitor.jsonl").write_text(json.dumps({"event": "end", "elapsed_seconds": 2.0}) + "\n",
                                               encoding="utf-8")
            (root / "training.log.diagnostics.test.jsonl").write_text(json.dumps({
                "event": "batch", "workflow_batch": 1, "elapsed_since_previous_batch_ns": 1_000_000_000,
                "scheduled_trajectories": 1000, "attempted_trajectories": 1,
                "accepted_trajectories": 1, "discarded_trajectories": 0,
                "profile_external_row_lookups": False,
                "row_lookup_detail_profiled": False,
                "external_row_index_opens": 7,
                "rows": {"lookups": 9, "lookup_ns": 999},
            }) + "\n", encoding="utf-8")
            with patch.object(sys, "argv", ["analyze_f1_measurements.py", "--run-dir", str(root)]):
                self.assertEqual(analyze_f1_measurements.main(), 0)
            with (root / "batches.csv").open(newline="", encoding="utf-8") as stream:
                batch = next(csv.DictReader(stream))
            self.assertEqual(batch["rows_lookups"], "9")
            self.assertEqual(batch["rows_lookup_ns"], "")
            self.assertEqual(batch["external_row_index_opens"], "")


if __name__ == "__main__":
    unittest.main()
