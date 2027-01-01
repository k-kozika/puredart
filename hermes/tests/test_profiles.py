import json
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from generate_profiles import generate
from profile_fields import PROFILE_FIELDS, validate_profile


class ProfileTests(unittest.TestCase):
    def setUp(self):
        self.profile = json.loads((ROOT / "profiles/hbc96.json").read_text())

    def test_bundled_profiles(self):
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / "profiles.inc"
            generate(ROOT / "profiles", output)
            generated = output.read_text()
            for path in (ROOT / "profiles").glob("*.json"):
                self.assertEqual(generated.count(json.loads(path.read_text())["build_id"]), 1)

    def test_missing_fields_reported_together(self):
        with self.assertRaises(ValueError) as error:
            validate_profile({})
        for key in PROFILE_FIELDS:
            self.assertIn(f"{key}: missing", str(error.exception))

    def test_invalid_fields(self):
        for key, value in [
            ("build_id", ""), ("build_id", "abc"), ("build_id", "gg"),
            ("hbc_version", 100), ("factory_sret", 1), ("lazy_has_runtime", None),
            ("factory_rva", True), ("factory_rva", 0), ("map_string_rva", 3),
            ("dispatch_table_rva", 2**64), ("ip_register", -1),
            ("frame_register", 31), ("closure_offset", -(2**31) - 1),
            ("module_runtime_offset", -1), ("map_instruction", 2**32),
            ("factory_instruction", 0),
        ]:
            with self.subTest(key=key, value=value), self.assertRaisesRegex(ValueError, key):
                validate_profile({**self.profile, key: value})

    def test_optional_argument_layout(self):
        profile = {**self.profile, "arguments": {"count_offset": -48, "this_offset": -72}}
        validate_profile(profile)
        for invalid in (None, {"count_offset": -48}, {"count_offset": -48, "this_offset": 8}):
            with self.subTest(invalid=invalid), self.assertRaisesRegex(ValueError, "arguments"):
                validate_profile({**self.profile, "arguments": invalid})

    def test_invalid_second_file_preserves_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            output = directory / "out.inc"
            output.write_text("previous")
            data = json.dumps(self.profile)
            (directory / "a.json").write_text(data)
            for invalid, reason in [
                (data, "duplicate build_id"),
                ('{"build_id":"00",' + data[1:], "duplicate field build_id"),
                ("{}", "missing"), ("null", "expected a profile object"),
            ]:
                (directory / "b.json").write_text(invalid)
                with self.subTest(reason=reason), self.assertRaises(ValueError) as error:
                    generate(directory, output)
                self.assertIn("b.json", str(error.exception))
                self.assertIn(reason, str(error.exception))
                self.assertEqual(output.read_text(), "previous")


if __name__ == "__main__":
    unittest.main()
