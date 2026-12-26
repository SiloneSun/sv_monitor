import importlib.util
import math
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import plot_monitor as plot

HEADER = ("#MONITOR,1,session=demo,boot=boot-a,epoch_s=1,mono_ms=1000\n"
          "#target,0,prog_camera\n#pool,0,mma_heap_name0\n"
          "#thresholds=95:94:93:92:91;order=cpu:core:memory:mma:bandwidth\n")


def system(seq, stamp, count=10):
    stats = ["{}:44.5:42.0:47.1".format(count)] * 3 + ["0:NA:NA:NA"]
    stats += ["{}:208950:208000:209000".format(count), "10:0:0:0", "10:0:0:0",
              "10:0.2:0:1", "10:2200:2200:2200"]
    return "S,demo,{},{},10000,{},{}\n".format(seq, stamp, count, ",".join(stats))


class PlotTest(unittest.TestCase):
    def test_input_and_session_scoped_names(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path = root / "monitor_routine.log"
            path.write_text(HEADER + "#MONITOR,1,session=other,boot=boot-b\n#target,0,other_app\n")
            (root / "unrelated.log").write_text("ignored")
            self.assertEqual(plot.input_files(root), [path])
            metadata = plot.session_metadata([path])
            self.assertEqual(metadata["demo"]["targets"][0], "prog_camera")
            self.assertEqual(metadata["other"]["targets"][0], "other_app")
            self.assertEqual(metadata["demo"]["thresholds"]["bw"], 91)

    def test_gaps_and_na(self):
        def row(stamp, valid):
            return {"mono_ms": stamp, "seq": stamp, "window_ms": 10000,
                    "metrics": {"cpu": {"mean": valid, "min": valid, "max": valid}}}
        x, mean, _, _ = plot.summary_series([row(10000, 30), row(20000, None), row(50000, 40)], "cpu", 0)
        self.assertTrue(math.isnan(mean[1]))
        self.assertTrue(math.isnan(x[2]))
        self.assertEqual(mean[-1], 40)

    @unittest.skipUnless(importlib.util.find_spec("matplotlib"), "matplotlib not installed")
    def test_render_routine_warning_and_combined(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            routine = root / "monitor_routine.log"
            routine.write_text(HEADER + system(1, 11000) + system(4, 21000) +
                               "P,demo,2,11000,0,2530,123,10:40:39:41,10:4116:4116:4116,1\n" +
                               "M,demo,3,11000,0,10:60:59:61,10:1000:900:1100,10:2500:2500:2500,1\n")
            warning = root / "monitor_warning.log"
            warning.write_text(HEADER + "E,demo,5,22000,HIGH,cpu,99,95,0,99\n"
                               "E,demo,6,22000,CONTEXT,99,100,80,NA,20000,0,0,0.2,2200\n"
                               "E,demo,7,22000,TARGET_CONTEXT,0,2530,123,4116\n"
                               "E,demo,8,23000,TARGET_LOST,1\n"
                               "E,demo,9,25000,RECOVER,cpu,80,95,3000,99\n")
            for index, source in enumerate((routine, warning, root)):
                destination = root / ("charts" + str(index))
                run = subprocess.run([sys.executable, "-B", str(ROOT / "tools/plot_monitor.py"), str(source),
                                      "-o", str(destination)], capture_output=True, text=True)
                self.assertEqual(run.returncode, 0, run.stderr)
                pngs = list(destination.glob("*.png"))
                self.assertEqual(len(pngs), 1)
                self.assertGreater(pngs[0].stat().st_size, 10000)
                self.assertEqual(pngs[0].read_bytes()[:8], b"\x89PNG\r\n\x1a\n")
            self.assertIn("routine + warning", run.stdout)


if __name__ == "__main__":
    unittest.main()
