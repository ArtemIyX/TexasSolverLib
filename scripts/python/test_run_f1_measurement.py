from __future__ import annotations

from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import unittest


MODULE_PATH = Path(__file__).with_name("run_f1_measurement.py")
SPEC = spec_from_file_location("run_f1_measurement", MODULE_PATH)
assert SPEC is not None and SPEC.loader is not None
run_f1_measurement = module_from_spec(SPEC)
SPEC.loader.exec_module(run_f1_measurement)


class F1MeasurementConfigTests(unittest.TestCase):
    def test_external_lookup_profile_defaults_off_and_can_be_enabled(self) -> None:
        template = "storage_directory=old\noutput_path=old\nreport_path=old\ncheckpoint_dir=old\nlog_path=old\n"
        replacements = {key: Path(key) for key in (
            "storage_directory", "output_path", "report_path", "checkpoint_dir", "log_path")}

        ordinary = run_f1_measurement.training_config_lines(
            template, replacements, profile_search_stages=False,
            negative_row_cache=True, profile_external_row_lookups=False,
            profile_external_row_lookup_detail=False)
        diagnostic = run_f1_measurement.training_config_lines(
            template, replacements, profile_search_stages=False,
            negative_row_cache=True, profile_external_row_lookups=False,
            profile_external_row_lookup_detail=True)

        self.assertIn("profile_external_row_lookups=false", ordinary)
        self.assertIn("profile_external_row_lookups=false", diagnostic)
        self.assertIn("profile_external_row_lookup_detail=false", ordinary)
        self.assertIn("profile_external_row_lookup_detail=true", diagnostic)
        self.assertEqual(sum(line.startswith("profile_external_row_lookups=") for line in ordinary), 1)
        self.assertEqual(sum(line.startswith("profile_external_row_lookup_detail=") for line in ordinary), 1)

    def test_template_cannot_override_instrumentation_selection(self) -> None:
        with self.assertRaisesRegex(RuntimeError, "must not set profile_external_row_lookup_detail"):
            run_f1_measurement.training_config_lines(
                "profile_external_row_lookup_detail=true\n", {},
                profile_search_stages=False, negative_row_cache=True,
                profile_external_row_lookups=False,
                profile_external_row_lookup_detail=False)


if __name__ == "__main__":
    unittest.main()
