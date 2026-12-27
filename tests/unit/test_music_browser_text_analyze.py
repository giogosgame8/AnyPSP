import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from music_browser_text_analyze import HEADER, MAGIC, analyze, matching_exports, read_capture, walk


class BrowserTextTest(unittest.TestCase):
    def test_capture_and_matching_log(self):
        with tempfile.TemporaryDirectory() as directory:
            capture = Path(directory) / "capture.bin"
            log = Path(directory) / "capture.log"
            code = struct.pack("<4I", 0x03E00008, 0, 0x03E00008, 0)
            capture.write_bytes(HEADER.pack(MAGIC, 1, 0x06060010, 0x08800000, len(code), 12, 0x100, 0) + code)
            log.write_text(
                "[MOD_LOAD] uid=0x0000000C name=music_browser_module text=0x08800000 size=0x00000010\n"
                "  [EXP_OFFSET] mod=music_browser_module lib=music_browser nid=0x12345678 offset=0x00000000\n"
                "  [EXP_OFFSET] mod=music_browser_module lib=music_browser nid=0xABCDEF01 offset=0x00000000\n",
                encoding="utf-8")
            report = analyze(capture, log)
            self.assertEqual(report["exports"][0]["nids"], ["12345678", "ABCDEF01"])
            self.assertEqual(report["exports"][0]["instruction_count"], 2)
            header, _ = read_capture(capture)
            with self.assertRaises(ValueError):
                matching_exports([], header)
            capture.write_bytes(capture.read_bytes()[:-1])
            with self.assertRaises(ValueError):
                read_capture(capture)

    def test_calls_branches_and_delay_slots(self):
        base = 0x08800000
        jal = (3 << 26) | (((base + 24) >> 2) & 0x03FFFFFF)
        # jal + delay, beq + delay, jr + delay, jr + delay
        code = struct.pack("<8I", jal, 0, 0x10000002, 0, 0x03E00008, 0, 0x03E00008, 0)
        result = walk(code, base, 0)
        self.assertEqual(result["direct_calls"], ["0x00000018"])
        self.assertEqual(result["instruction_count"], 8)
        self.assertFalse(result["truncated"])
        self.assertTrue(walk(code, base, 0, limit=1)["truncated"])

    def test_rejects_bad_offsets(self):
        header = {"uid": 1, "base": 0x08800000, "size": 16}
        lines = ["[MOD_LOAD] uid=0x1 name=music_browser text=0x08800000 size=0x10",
                 "[EXP_OFFSET] mod=music_browser lib=music_browser nid=0x12345678 offset=0x00000003"]
        with self.assertRaises(ValueError):
            matching_exports(lines, header)


if __name__ == "__main__":
    unittest.main()
