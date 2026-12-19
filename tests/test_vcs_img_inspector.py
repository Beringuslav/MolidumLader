"""Unit tests for the read-only VCS .DIR forensic inspector."""
from __future__ import annotations

import tempfile
import unittest
from pathlib import Path

from importlib.util import module_from_spec, spec_from_file_location

SCRIPT = Path(__file__).resolve().parents[1] / "tools" / "inspect-vcs-img.py"
SPEC = spec_from_file_location("inspect_vcs_img", SCRIPT)
assert SPEC and SPEC.loader
MODULE = module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)


class VcsImgInspectorTests(unittest.TestCase):
    def write_fixture(self, data: bytes) -> Path:
        temporary = tempfile.NamedTemporaryFile(delete=False)
        temporary.write(data)
        temporary.close()
        self.addCleanup(Path(temporary.name).unlink, missing_ok=True)
        return Path(temporary.name)

    def test_unknown_format_reports_raw_header_and_no_assumed_layout(self):
        path = self.write_fixture(b"VCS-DIR-UNKNOWN")
        report = MODULE.inspect_directory(path)
        self.assertIsNone(report["record_size_requested"])
        self.assertIsNone(report["record_count"])
        self.assertEqual(report["header_hex_first_16"], path.read_bytes().hex(" "))
        self.assertIn("actual .DIR payload", report["note"])

    def test_32_byte_layout_matches_executable_verified_offsets(self):
        record = struct_pack = (
            (7).to_bytes(4, "little")
            + (3).to_bytes(4, "little")
            + b"vehicle.dff\0".ljust(24, b"\0")
        )
        path = self.write_fixture(record)
        report = MODULE.inspect_directory(path, 32, True)
        fields = report["records"][0]["candidate_fields"]
        self.assertEqual(fields["offset_blocks_u32_at_0"], 7)
        self.assertEqual(fields["size_blocks_u16_at_4"], 3)
        self.assertEqual(fields["compressed_size_blocks_u16_at_6"], 0)
        self.assertEqual(fields["name_ascii_preview"], "vehicle.dff")
        self.assertEqual(report["record_count"], 1)
        self.assertIn("filename offset 0x08 are verified", report["note"])

    def test_header_is_reported_without_claiming_format_support(self):
        path = self.write_fixture(b"VER2" + bytes(60))
        report = MODULE.inspect_directory(path)
        self.assertEqual(report["known_version_prefix"], "VER2")
        self.assertIsNone(report["record_count"])

    def test_partial_record_is_reported(self):
        path = self.write_fixture(bytes(33))
        report = MODULE.inspect_directory(path, 32)
        self.assertEqual(report["record_count"], 1)
        self.assertEqual(report["trailing_bytes"], 1)

    def test_candidate_layout_rejects_wrong_record_size(self):
        path = self.write_fixture(bytes(36))
        with self.assertRaises(ValueError):
            MODULE.inspect_directory(path, 36, True)

    def test_invalid_record_size_is_rejected(self):
        path = self.write_fixture(bytes(32))
        with self.assertRaises(ValueError):
            MODULE.inspect_directory(path, 0)


if __name__ == "__main__":
    unittest.main()
