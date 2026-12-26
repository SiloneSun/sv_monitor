import importlib.util
from pathlib import Path
import tempfile
import unittest

SPEC = importlib.util.spec_from_file_location("analyze", Path(__file__).resolve().parents[1] / "tools/analyze.py")
analyze = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(analyze)


class AnalyzeTest(unittest.TestCase):
    def load(self, texts):
        with tempfile.TemporaryDirectory() as directory:
            paths = []
            for index, text in enumerate(texts):
                path = Path(directory) / str(index)
                path.write_text(text, encoding="utf-8")
                paths.append(path)
            return analyze.load_files(paths)

    def test_na_and_weighted_mean(self):
        first = "S,a,1,1000,10000,2," + ",".join(["2:50.0:40.0:60.0"] * 8 + ["0:NA:NA:NA"])
        second = "S,a,2,11000,10000,1," + ",".join(["1:80.0:80.0:80.0"] * 8 + ["0:NA:NA:NA"])
        rows, errors, _, _ = self.load(["#MONITOR,1,session=a\n" + first + "\n" + second + "\n"])
        self.assertFalse(errors)
        summary = analyze.summarize(rows)["sessions"]["a"]
        self.assertEqual(summary["metrics"]["cpu_pct"]["mean"], 60)
        self.assertIsNone(summary["metrics"]["self_rss_kib"]["mean"])

    def test_rotation_order_duplicates_and_orphans(self):
        header = "#MONITOR,1,session=a\n"
        event = "E,a,3,3000,HIGH,cpu,99,95,0,99\n"
        rows, errors, duplicates, _ = self.load([header + event, header + "P,a,2,2000,0,42,1,0:NA:NA:NA,1:2:2:2,1\n" + event])
        self.assertFalse(errors)
        self.assertEqual([row["seq"] for row in rows], [2, 3])
        self.assertEqual(duplicates, 1)
        self.assertEqual(analyze.summarize(rows)["orphan_group_records"], 1)

    def test_corruption_is_visible(self):
        _, errors, _, _ = self.load(["E,a,1,0,START\n#MONITOR,2,session=a\nE,a,2,0,START\n#MONITOR,1,session=a\nS,a,3,0,bad\n"])
        self.assertEqual(len(errors), 3)

    def test_statistic_validation(self):
        for invalid in ("0:0:0:0", "1:nan:0:1", "1:3:0:2", "-1:1:1:1"):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                analyze.statistic(invalid)

    def test_conflicting_sequence(self):
        _, errors, _, _ = self.load(["#MONITOR,1,session=a\nE,a,1,0,START\nE,a,1,1,STOP\n"])
        self.assertEqual(len(errors), 1)

    def test_pools_and_sessions(self):
        rows, errors, _, _ = self.load(["#MONITOR,1,session=a\nM,a,3,1000,0,1:90:90:90,1:10:10:10,1:100:100:100,1\nE,b,1,1000,READY\n"])
        self.assertFalse(errors)
        self.assertEqual(rows[0]["metrics"]["used_pct"]["max"], 90)
        self.assertEqual(set(analyze.summarize(rows)["sessions"]), {"a", "b"})


if __name__ == "__main__":
    unittest.main()
