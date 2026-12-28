"""Tests of scripts/draw_figure.py. They need the standard library only."""

import json
import pathlib
import shutil
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import draw_figure  # noqa: E402

ROOT = draw_figure.ROOT


class Marks(unittest.TestCase):
    def test_each_mark_is_a_stored_percentile_of_one_run(self):
        summary = json.loads((ROOT / draw_figure.SUMMARY).read_text(encoding="utf-8"))
        marks = draw_figure.points(summary)
        expected = sorted((run["run"].rsplit("-r", 1)[0], kind, name, run[kind][name]["ns"])
                          for run in summary["runs"] for kind in ("service", "response") if kind in run
                          for name in draw_figure.PERCENTILES)
        self.assertEqual(sorted((m[0], m[1], m[2], m[4]) for m in marks), expected)

    def test_a_missing_run_is_refused(self):
        summary = json.loads((ROOT / draw_figure.SUMMARY).read_text(encoding="utf-8"))
        del summary["runs"][0]
        with self.assertRaises(draw_figure.Disagreement):
            draw_figure.points(summary)


class Footer(unittest.TestCase):
    def test_it_states_the_machine_compiler_flag_and_timer(self):
        summary = json.loads((ROOT / draw_figure.SUMMARY).read_text(encoding="utf-8"))
        record = json.loads((ROOT / draw_figure.RECORD).read_text(encoding="utf-8"))
        text = draw_figure.footer(summary, record)
        for part in ("7800X3D", "MSVC 19.44", "/O2", "20 ns"):
            self.assertIn(part, text)
        record["build_flags"] = "/Od"
        with self.assertRaises(draw_figure.Disagreement):
            draw_figure.footer(summary, record)


class Check(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = pathlib.Path(folder.name)
        files = [draw_figure.SUMMARY, draw_figure.RECORD, "scripts/draw_figure.py"]
        files += [f"{draw_figure.FIGURES}/{name}" for name in (*draw_figure.OUTPUTS, draw_figure.RECEIPT)]
        for name in files:
            (self.root / name).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / name, self.root / name)

    def refused(self):
        with self.assertRaises(draw_figure.Disagreement):
            draw_figure.check(self.root)

    def test_the_stored_figure_passes(self):
        draw_figure.check(self.root)

    def test_line_endings_of_a_checkout_do_not_matter(self):
        for name in (draw_figure.SUMMARY, f"{draw_figure.FIGURES}/latency-wide.svg"):
            text = (self.root / name).read_bytes().replace(b"\r\n", b"\n")
            (self.root / name).write_bytes(text.replace(b"\n", b"\r\n"))
        draw_figure.check(self.root)

    def test_a_changed_figure_of_the_summary_fails(self):
        path = self.root / draw_figure.SUMMARY
        summary = json.loads(path.read_text(encoding="utf-8"))
        summary["runs"][0]["service"]["p50"]["ns"] += 10
        path.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
        self.refused()

    def test_a_changed_picture_fails(self):
        for name in draw_figure.OUTPUTS:
            path = self.root / draw_figure.FIGURES / name
            data = path.read_bytes()
            path.write_bytes(data + b" ")
            self.refused()
            path.write_bytes(data)

    def test_a_missing_picture_fails(self):
        (self.root / draw_figure.FIGURES / "latency-narrow.png").unlink()
        self.refused()


if __name__ == "__main__":
    unittest.main()
