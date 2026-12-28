"""Tests for run_latency.py. With a harness and a slice as arguments they also run the
harness in its three modes and check the stamps it saves. Hosted runners give no useful
timing, so no test sets a limit on a service or response time."""

import json
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import run_latency  # noqa: E402

HARNESS = SLICE = None
LOCATE = 7
NO_COUNTER = 77


class PlanTest(unittest.TestCase):
    def test_entries(self):
        self.assertEqual(run_latency.parse_entry("open:250000"),
                         ("open-250000", ["--mode", "open", "--rate", "250000"]))
        self.assertEqual(run_latency.parse_entry("saturated"), ("saturated", ["--mode", "saturated"]))
        self.assertEqual(run_latency.parse_entry("paced:600"),
                         ("paced-600x", ["--mode", "paced", "--speedup", "600"]))
        self.assertEqual(run_latency.parse_entry("paced:1:09:30:00:09:31:00"),
                         ("paced-1x-093000-093100", ["--mode", "paced", "--speedup", "1", "--from-ns",
                                                     "34200000000000", "--to-ns", "34260000000000"]))

    def test_refused_entries(self):
        for entry in ("open", "open:0", "open:-5", "paced:0", "paced:1:09:30:00", "saturated:1", "",
                      "paced:1:09:31:00:09:30:00"):
            with self.assertRaises(ValueError, msg=entry):
                run_latency.parse_entry(entry)

    def test_what_narrows_down_the_length_of_a_run_is_rounded(self):
        long = {"run": "a", "others_busy_fraction": 0.123456789012, "handler_on_cpu_fraction": 0.987654321098,
                "book_on_cpu_fraction": 0.876543210987, "ticks_per_ns": 3.21098765432}
        self.assertEqual(run_latency.publishable(long),
                         {"run": "a", "others_busy_fraction": 0.123, "handler_on_cpu_fraction": 0.98765,
                          "book_on_cpu_fraction": 0.87654, "ticks_per_ns": 3.210987654})
        for record in ({"others_busy_fraction": None}, {"run": "a", "schedule_ticks_per_ns": 3.21098765432}):
            self.assertEqual(run_latency.publishable(record), record)

    def test_refused_builds(self):
        good = {"git_revision": "0" * 40, "uncommitted_changes": False, "build_type": "Release"}
        self.assertIsNone(run_latency.refusal_of(good))
        for change in ({"git_revision": "unknown"}, {"uncommitted_changes": True}, {"build_type": "Debug"},
                       {"build_type": ""}):
            self.assertIsNotNone(run_latency.refusal_of({**good, **change}), msg=change)


CUT = {"file": "12302019.NASDAQ_ITCH50.gz", "symbol": "AAPL", "slice": "AAPL.itch", "stock_locate": LOCATE}


class SourceTest(unittest.TestCase):
    """The driver takes the file and the date from the record fetch_itch.py writes beside a slice."""

    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.slice = pathlib.Path(scratch.name, "AAPL.itch")

    def cut(self, **changes):
        self.slice.with_name("AAPL.itch.json").write_text(json.dumps({**CUT, **changes}), encoding="utf-8")

    def test_source(self):
        self.cut()
        self.assertEqual(run_latency.source_of(self.slice, LOCATE),
                         {"source_file": "12302019.NASDAQ_ITCH50.gz", "source_date": "2019-12-30"})

    def test_refused_sources(self):
        with self.assertRaises(OSError):
            run_latency.source_of(self.slice, LOCATE)
        for changes in ({"slice": "MSFT.itch"}, {"stock_locate": LOCATE + 1}, {"file": "13302019.NASDAQ_ITCH50.gz"},
                        {"file": "130202.gz"}, {"file": "tape.gz"}):
            self.cut(**changes)
            with self.assertRaises(ValueError, msg=changes):
                run_latency.source_of(self.slice, LOCATE)


# Keeps one processor busy after it has said so.
COMPETITOR = """
import ctypes, os, sys
cpu = int(sys.argv[1])
if sys.platform == "win32":
    kernel = ctypes.WinDLL("kernel32")
    kernel.GetCurrentProcess.restype = ctypes.c_void_p
    kernel.SetProcessAffinityMask.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
    assert kernel.SetProcessAffinityMask(kernel.GetCurrentProcess(), 1 << cpu)
else:
    os.sched_setaffinity(0, {cpu})
print("ready", flush=True)
while True:
    pass
"""


class HarnessTest(unittest.TestCase):
    def setUp(self):
        if HARNESS is None:
            self.skipTest("no harness given")
        cpus = sorted(os.sched_getaffinity(0)) if hasattr(os, "sched_getaffinity") else range(os.cpu_count())
        if len(cpus) < 2:
            self.skipTest("the harness needs two processors")
        self.cpus = cpus[0], cpus[1]
        self.scratch = tempfile.TemporaryDirectory()
        self.addCleanup(self.scratch.cleanup)
        self.folder = pathlib.Path(self.scratch.name)
        # The slice lies outside the folder of the results, with the record of its source beside it.
        source = tempfile.TemporaryDirectory()
        self.addCleanup(source.cleanup)
        self.slice = pathlib.Path(source.name, CUT["slice"])
        shutil.copy(SLICE, self.slice)
        self.slice.with_name(self.slice.name + ".json").write_text(json.dumps(CUT), encoding="utf-8")
        self.stamps = []
        data, pos = SLICE.read_bytes(), 0
        while pos < len(data):
            length = int.from_bytes(data[pos:pos + 2], "big")
            self.stamps.append(int.from_bytes(data[pos + 7:pos + 13], "big"))
            pos += 2 + length

    def drive(self, *plan, repeat=1, clock="os", capacity=64, more=()):
        run_latency.main(["--harness", str(HARNESS), "--slice", str(self.slice), "--locate", str(LOCATE),
                          "--machine", "test", "--results", str(self.folder / "results"),
                          "--samples", str(self.folder / "samples"), "--plan", *plan, "--repeat", str(repeat),
                          "--capacity", str(capacity), "--handler-cpu", str(self.cpus[0]),
                          "--book-cpu", str(self.cpus[1]), "--clock", clock, "--any-build", *more])

    def run_plan(self, entry, clock="os", capacity=64):
        """Runs one plan entry through the script and returns its record and its samples."""
        try:
            self.drive(entry, clock=clock, capacity=capacity)
        except subprocess.CalledProcessError as error:
            if error.returncode == NO_COUNTER:
                self.skipTest("this processor has no invariant time stamp counter")
            raise
        path, = (self.folder / "results" / "test").glob("*.json")
        record = json.loads(path.read_text(encoding="utf-8"))
        self.assertEqual(path.stem, record["run"])
        samples = self.folder / "samples" / "test" / record["samples_file"]
        self.assertEqual(run_latency.md5_of(samples), record["samples_md5"])
        self.assertEqual(record["messages"], len(self.stamps))
        self.assertEqual(run_latency.publishable(record), record)
        self.assertEqual((record["first_message"], record["last_message"]), (1, len(self.stamps)))
        self.assertEqual((record["source_file"], record["source_date"]), (CUT["file"], "2019-12-30"))
        return record, self.read_samples(record, samples)

    def read_samples(self, record, path):
        """Reads the samples and checks what holds for every run."""
        samples = list(struct.iter_unpack("<4Q", path.read_bytes()))
        self.assertEqual(len(samples), record["messages"])
        self.assertEqual([s[0] for s in samples], list(range(len(samples))))
        self.assertEqual(record["applied"] + record["ignored"] + record["rejected"], len(samples))
        self.assertEqual(record["final_book_hash"], record["one_thread_book_hash"])
        self.assertLessEqual(record.keys(), run_latency.FIELDS)
        # The timestamps of the feed stay out of a record. They are far above every other number in it.
        numbers = [value for value in record.values() if isinstance(value, (int, float))]
        self.assertEqual([n for n in numbers if self.stamps[0] <= n <= self.stamps[-1]], [])
        self.assertGreater(record["clock_step_ticks"], 0)
        self.assertLess(record["clock_offset_low_ticks"], record["clock_offset_high_ticks"])
        for (_, _, taken, updated), (_, _, following, _) in zip(samples, samples[1:]):
            self.assertLessEqual(taken, updated)
            self.assertLessEqual(updated, following)
        return samples

    def check_schedule(self, record, samples, due_ns):
        """Every intended stamp sits where the schedule puts it, late or not."""
        start = samples[0][1]
        for sample, due in zip(samples, due_ns):
            expected = due * record["ticks_per_ns"]
            self.assertAlmostEqual(sample[1] - start, expected, delta=2 + expected * 1e-3)

    def test_priority_is_recorded(self):
        # Windows hands a lowered priority on to child processes, and Linux always does.
        code = ("import sys; sys.path.insert(0, sys.argv[1]); import run_latency; "
                "print(run_latency.process_priority())")
        command = [sys.executable, "-c", code, str(pathlib.Path(run_latency.__file__).parent)]
        if sys.platform == "win32":
            done = subprocess.run(command, capture_output=True, text=True, check=True,
                                  creationflags=subprocess.BELOW_NORMAL_PRIORITY_CLASS)
            self.assertEqual(done.stdout.strip(), "below normal")
        else:
            done = subprocess.run(["nice", "-n", "3", *command], capture_output=True, text=True, check=True)
            self.assertEqual(done.stdout.strip(), f"nice {os.nice(0) + 3}")

    def test_a_competitor_on_the_book_processor_is_recorded(self):
        # Two busy threads share one processor, so the book thread cannot have all of it.
        rival = subprocess.Popen([sys.executable, "-c", COMPETITOR, str(self.cpus[1])], stdout=subprocess.PIPE)
        self.addCleanup(rival.stdout.close)
        self.addCleanup(rival.wait)
        self.addCleanup(rival.kill)
        self.assertEqual(rival.stdout.readline().strip(), b"ready")
        record, _ = self.run_plan("open:10000")
        if record["book_on_cpu_fraction"] is None:
            self.skipTest("this system does not say how long a thread ran")
        self.assertGreater(record["book_on_cpu_fraction"], 0)
        self.assertLess(record["book_on_cpu_fraction"], 0.9)
        self.assertGreater(record["handler_on_cpu_fraction"], 0)
        self.assertLessEqual(record["handler_on_cpu_fraction"], 1)

    def test_open(self):
        record, samples = self.run_plan("open:200000")
        self.check_schedule(record, samples, [i * 5000 for i in range(len(samples))])

    def test_open_with_the_time_stamp_counter(self):
        record, samples = self.run_plan("open:200000", clock="tsc")
        self.assertEqual(record["clock"], "rdtscp then lfence")
        self.check_schedule(record, samples, [i * 5000 for i in range(len(samples))])

    def test_a_late_handler_keeps_the_schedule(self):
        # One message a nanosecond is more than the handler can send, so it falls behind.
        # The intended times must not move, and the last message must show the whole wait.
        record, samples = self.run_plan("open:1000000000", capacity=2)
        self.check_schedule(record, samples, range(len(samples)))
        _, intended, _, updated = samples[-1]
        lag = updated - intended
        self.assertGreater(lag, samples[-1][1] - samples[0][1])
        self.assertGreater(lag, samples[0][3] - samples[0][1])

    def test_paced(self):
        record, samples = self.run_plan("paced:2")
        self.check_schedule(record, samples, [(t - self.stamps[0]) / 2 for t in self.stamps])

    def test_window(self):
        # The plan takes whole seconds and the synthetic slice is shorter than one, so this
        # test gives the harness a window of its own from the middle of the slice.
        start, end = self.stamps[5000], self.stamps[15000]
        inside = [t for t in self.stamps if start <= t < end]
        path = self.folder / "window.bin"
        record = run_latency.run_one(HARNESS, [
            "--slice", str(SLICE), "--locate", str(LOCATE), "--mode", "paced", "--speedup", "1", "--clock", "os",
            "--from-ns", str(start), "--to-ns", str(end),
            "--handler-cpu", str(self.cpus[0]), "--book-cpu", str(self.cpus[1])], path)
        self.assertEqual(record["messages"], len(inside))
        before = sum(t < start for t in self.stamps)
        self.assertEqual((record["first_message"], record["last_message"]), (before + 1, before + len(inside)))
        self.check_schedule(record, self.read_samples(record, path), [t - start for t in inside])

    def test_a_slice_without_its_source(self):
        self.slice.with_name(self.slice.name + ".json").unlink()
        with self.assertRaises(SystemExit):
            self.drive("saturated")
        self.assertFalse((self.folder / "results").exists())

    def test_a_harness_that_reports_more(self):
        run_one = run_latency.run_one

        def older(*given):
            return {**run_one(*given), "first_timestamp_ns": self.stamps[0]}

        with mock.patch.object(run_latency, "run_one", older), self.assertRaises(SystemExit) as refused:
            self.drive("saturated")
        self.assertIn("reports first_timestamp_ns", str(refused.exception))
        self.assertEqual([path for path in self.folder.rglob("*") if path.is_file()], [])

    def test_no_run_is_overwritten(self):
        self.run_plan("saturated")
        with self.assertRaises(SystemExit):
            self.run_plan("saturated")

    def test_a_setting_named_twice(self):
        with self.assertRaises(SystemExit):
            self.drive("saturated", "saturated")
        with self.assertRaises(SystemExit):
            self.drive("saturated", repeat=0)
        self.assertFalse((self.folder / "results").exists())

    def test_resume(self):
        """A plan that stopped inside a repeat goes on with the runs that are missing."""
        def files():
            return {path.name: path.read_bytes() for path in self.folder.rglob("*") if path.is_file()}

        self.drive("saturated")
        before = files()
        self.assertEqual(len(before), 2)
        self.drive("saturated", "open:1000000", repeat=2, more=["--resume"])
        after = files()
        self.assertEqual(len(after), 8)
        self.assertEqual({name: after[name] for name in before}, before)

        # A run under other conditions or a broken record stops the plan before it starts.
        record = next(name for name in before if name.endswith(".json"))
        path = self.folder / "results" / "test" / record
        for text in (json.dumps({**json.loads(before[record]), "power_state": "another"}),
                     json.dumps({**json.loads(before[record]), "git_revision": "another"}),
                     json.dumps({**json.loads(before[record]), "stock_locate": LOCATE + 1}), "{"):
            path.write_text(text, encoding="utf-8")
            with self.assertRaises(SystemExit):
                self.drive("saturated", "open:1000000", repeat=3, more=["--resume"])
            self.assertEqual(files().keys(), after.keys())

        path.unlink()
        with self.assertRaises(SystemExit):
            self.drive("saturated", more=["--resume"])
        self.assertEqual(files(), {name: data for name, data in after.items() if name != record})

    def test_wrong_locate(self):
        # A book for another stock ignores every message, and its times would say nothing.
        # The slice also holds orders under the next code, so this takes the one after it.
        done = subprocess.run([str(HARNESS), "--slice", str(SLICE), "--locate", str(LOCATE + 2), "--mode", "saturated",
                               "--clock", "os", "--handler-cpu", str(self.cpus[0]), "--book-cpu", str(self.cpus[1]),
                               "--samples", str(self.folder / "x.bin"), "--json", str(self.folder / "x.json")],
                              capture_output=True, text=True)
        self.assertEqual(done.returncode, 2)
        self.assertIn("no message in the window changes the book", done.stderr)
        self.assertEqual(list(self.folder.iterdir()), [])

    def test_refused_capacity(self):
        with self.assertRaises(subprocess.CalledProcessError) as refused:
            self.run_plan("saturated", capacity=1000)
        self.assertEqual(refused.exception.returncode, 2)

    def test_saturated_has_no_intended_time(self):
        _, samples = self.run_plan("saturated")
        self.assertEqual({s[1] for s in samples}, {0})


if __name__ == "__main__":
    if len(sys.argv) >= 3:
        HARNESS, SLICE = (pathlib.Path(p).resolve() for p in sys.argv[1:3])
        del sys.argv[1:3]
    unittest.main()
