"""Tests for check_results.py and predict_response.py.

tests/data/latency holds a small sample in the shape run_latency.py writes. It was
simulated with a fixed seed by `python scripts/test_check_results.py --make` and times
nothing. The tests plant changes in copies of it and expect the check to fail.
"""

import array
import contextlib
import hashlib
import io
import json
import lzma
import pathlib
import random
import shutil
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_results  # noqa: E402
import pack_samples  # noqa: E402
from predict_response import predict_response, waits_for_the_book  # noqa: E402

SAMPLE = pathlib.Path(__file__).resolve().parent.parent / "tests" / "data" / "latency"
MACHINE = "simulated"
MESSAGES = 400
BUSY = {"open": 0.031, "saturated": 0.058}
SHARES = {"clock_offset_low_ticks": -9, "clock_offset_high_ticks": 14, "handler_on_cpu_fraction": 1.0}
BUILD = {"git_revision": "0" * 40, "uncommitted_changes": False, "build_type": "Release"}
SOURCE = {"source_file": "simulated", "source_date": "simulated", "slice": "simulated", "slice_md5": "0" * 32,
          "stock_locate": 1, "first_message": 1, "last_message": MESSAGES}


def write_run(folder, run, record, stamps):
    data = array.array("Q", stamps)
    if sys.byteorder == "big":
        data.byteswap()
    (folder / "samples").mkdir(parents=True, exist_ok=True)
    (folder / "results" / MACHINE).mkdir(parents=True, exist_ok=True)
    (folder / "samples" / f"{run}.bin").write_bytes(data.tobytes())
    record = {"run": run, **record, **SOURCE, "messages": len(stamps) // 4, "ticks_per_ns": 2.0,
              "samples_file": f"{run}.bin", "samples_md5": hashlib.md5(data.tobytes()).hexdigest()}
    (folder / "results" / MACHINE / f"{run}.json").write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8",
                                                             newline="\n")


def make_sample(folder):
    rng = random.Random(1)
    for repeat in range(1, 6):
        for mode in ("open", "saturated"):
            stamps, free = [], 0
            for i in range(MESSAGES):
                due = 1000 + 300 * i if mode == "open" else 0
                taken = max(due, free) + 40
                free = taken + 100 + int(rng.random() ** 8 * 2000)
                stamps += [i, due, taken, free]
            write_run(folder, f"{mode}-r{repeat}", {"mode": mode, **BUILD, "others_busy_fraction": BUSY[mode], **SHARES,
                                                    "book_on_cpu_fraction": round(0.99996 - 0.002 * repeat, 5)}, stamps)
    (folder / "README.md").write_text(f"The numbers below are simulated. Nothing was timed.\n\n{check_results.BEGIN}\n"
                                      f"{check_results.END}\n", encoding="utf-8", newline="\n")
    run_check("--write", folder)


def run_check(action, folder, *more, jobs=1, samples="samples"):
    with contextlib.redirect_stderr(io.StringIO()) as problems, contextlib.redirect_stdout(io.StringIO()):
        code = check_results.main([action, str(folder / "results"), "--samples", str(folder / samples),
                                   "--readme", str(folder / "README.md"), "--jobs", str(jobs), *more])
    return code, problems.getvalue()


def add_paced_runs(folder):
    """Adds five simulated paced runs with an uneven schedule."""
    rng = random.Random(4)
    for repeat in range(1, 6):
        stamps, due, free = [], 1000, 0
        for i in range(MESSAGES):
            due += int(rng.expovariate(1 / 300))
            taken = max(due, free) + 40
            free = taken + 100 + int(rng.random() ** 8 * 2000)
            stamps += [i, due, taken, free]
        write_run(folder, f"paced-r{repeat}", {"mode": "paced", **BUILD, "others_busy_fraction": 0.04}, stamps)


class CheckTest(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.folder = pathlib.Path(scratch.name) / "copy"
        shutil.copytree(SAMPLE, self.folder)

    def edit_record(self, run, **changes):
        path = self.folder / "results" / MACHINE / f"{run}.json"
        path.write_text(json.dumps({**json.loads(path.read_text(encoding="utf-8")), **changes}), encoding="utf-8")

    def edit_every_record(self, **changes):
        for path in (self.folder / "results" / MACHINE).glob("*-r*.json"):
            self.edit_record(path.stem, **changes)

    def assert_refused(self, reason):
        code, problems = run_check("--check", self.folder)
        self.assertEqual(code, 1)
        self.assertIn(reason, problems)

    def test_the_committed_sample_agrees(self):
        self.assertEqual(run_check("--check", SAMPLE), (0, ""))

    def test_several_processes_agree_with_one(self):
        self.assertEqual(run_check("--check", SAMPLE, jobs=2), (0, ""))

    def test_one_changed_stamp(self):
        """Every word of a message counts, also when the record gets the new md5."""
        reasons = {"open-r2": ["out of order", "does not hold the figures", "does not hold the figures",
                               "does not hold the figures"],
                   "saturated-r1": ["out of order", "holds an intended time", "does not hold the figures",
                                    "does not hold the figures"]}
        for run, by_word in reasons.items():
            for word, reason in enumerate(by_word):
                with self.subTest(run=run, word=word):
                    shutil.rmtree(self.folder)
                    shutil.copytree(SAMPLE, self.folder)
                    path = self.folder / "samples" / f"{run}.bin"
                    data = bytearray(path.read_bytes())
                    data[32 * 123 + 8 * word] ^= 1
                    path.write_bytes(data)
                    self.assert_refused("do not have the recorded md5")
                    self.edit_record(run, samples_md5=hashlib.md5(data).hexdigest())
                    self.assert_refused(reason)

    def test_a_changed_stamp_changes_a_figure(self):
        # Without the md5 of the stamps and of the record, the sums still notice.
        path = self.folder / "samples" / "open-r2.bin"
        record = json.loads((self.folder / "results" / MACHINE / "open-r2.json").read_text(encoding="utf-8"))
        before = check_results.summarize_run(self.folder / "samples", record)
        original = path.read_bytes()
        for word, service, response in ((1, 0, 1), (2, 1, 0), (3, 1, 1)):
            with self.subTest(word=word):
                data = bytearray(original)
                data[32 * 123 + 8 * word] ^= 1
                path.write_bytes(data)
                record["samples_md5"] = hashlib.md5(data).hexdigest()
                after = check_results.summarize_run(self.folder / "samples", record)
                for kind, change in (("service", service), ("response", response)):
                    self.assertEqual(abs(before[kind]["sum_ticks"] - after[kind]["sum_ticks"]), change)

    def test_a_planted_pause(self):
        """A pause raises the response time and leaves the time without pauses as it was."""
        def run(name, late):
            rng, stamps, free = random.Random(5), [], 0
            for i in range(MESSAGES):
                due = 1000 + 300 * i
                taken = max(due, free) + (late if i == 200 else 40)
                free = taken + 100 + int(rng.random() ** 8 * 200)
                stamps += [i, due, taken, free]
            write_run(self.folder, name, {"mode": "open", **BUILD}, stamps)
            record = json.loads((self.folder / "results" / MACHINE / f"{name}.json").read_text(encoding="utf-8"))
            return check_results.summarize_run(self.folder / "samples", record)

        # Two ticks are a nanosecond, so the limit lies at 20,000 ticks.
        calm, at_limit, paused = run("open-r6", 40), run("open-r7", 20_000), run("open-r8", 20_001)
        self.assertEqual([r["pauses"] for r in (calm, at_limit, paused)], [0, 0, 1])
        self.assertEqual(calm["response_without_pauses"], calm["response"])
        self.assertEqual(at_limit["response_without_pauses"], at_limit["response"])
        self.assertGreater(paused["response"]["p99"]["ns"], 9000)
        self.assertEqual(paused["response_without_pauses"], calm["response"])
        # The model never sees the pause, since it knows the service times and the schedule alone.
        self.assertEqual(paused["predicted_response"], calm["predicted_response"])

    def test_pauses_are_reported(self):
        text = (SAMPLE / "README.md").read_text(encoding="utf-8")
        self.assertIn("| `open` | 100.00 to 100.00 | 98.99 to 99.79 | 0 (0 to 0) |", text)
        self.assertIn("| not counted without a schedule |", text)
        # Run k of this setting has k pauses. All its other waits are 40 ticks and all its updates 100.
        for repeat in range(1, 6):
            stamps, free = [], 0
            for i in range(MESSAGES):
                due = 1000 + 300 * i
                taken = max(due, free) + (30_000 if i % 60 == 59 and i < 60 * repeat else 40)
                free = taken + 100
                stamps += [i, due, taken, free]
            write_run(self.folder, f"open-late-r{repeat}", {"mode": "open", **BUILD, **SHARES}, stamps)
        self.assertEqual(run_check("--write", self.folder), (0, ""))
        text = (self.folder / "README.md").read_text(encoding="utf-8")
        self.assertIn("| `open-late` | 100.00 to 100.00 | not recorded | 3 (1 to 5) |", text)
        same = "70.0 (70.0 to 70.0)"
        self.assertIn(f"| `open-late` | 5 | response without pauses | {same} | {same} | {same} | {same} |", text)
        self.assertNotIn(f"| `open-late` | 5 | response | {same}", text)

    def test_the_cost_of_the_clock_is_reported(self):
        self.assertNotIn("An empty timed block", (SAMPLE / "README.md").read_text(encoding="utf-8"))
        self.edit_every_record(timer_overhead_median_ticks=84, clock_step_ticks=42)
        self.edit_record("open-r1", timer_overhead_median_ticks=126)
        self.assertEqual(run_check("--write", self.folder), (0, ""))
        text = (self.folder / "README.md").read_text(encoding="utf-8")
        self.assertIn("An empty timed block took 42.0 to 63.0 nanoseconds at the median of a run, and the clock "
                      "advances in steps of 21.0 nanoseconds.", text)

        self.edit_every_record(clock_step_ticks=1)
        self.assertEqual(run_check("--write", self.folder), (0, ""))
        text = (self.folder / "README.md").read_text(encoding="utf-8")
        self.assertIn("An empty timed block took 42.0 to 63.0 nanoseconds at the median of a run. Every", text)

    def test_digits_that_narrow_down_the_length_of_a_run(self):
        for field, value in (("others_busy_fraction", 0.123456789012), ("handler_on_cpu_fraction", 0.987654),
                             ("book_on_cpu_fraction", 0.876543210987), ("ticks_per_ns", 2.0000000001)):
            self.edit_record("open-r3", **{field: value})
            self.assert_refused(f"open-r3 holds more digits of {field} than may be published")
            self.assertEqual(run_check("--write", self.folder)[0], 1)
            shutil.copy(SAMPLE / "results" / MACHINE / "open-r3.json", self.folder / "results" / MACHINE)
        self.assertEqual(run_check("--check", self.folder), (0, ""))

    def test_a_share_of_four_digits_keeps_them(self):
        # 0.0029 times 10,000 is a little less than 29 in floating point.
        self.assertLess(0.0029 * 10000, 29)
        self.assertEqual(check_results.percent({"lowest": 0.0029, "highest": 1.0}), "0.29 to 100.00")

    def test_a_changed_record(self):
        # No figure depends on the field, and all runs agree on it.
        self.edit_every_record(cpu="another")
        self.assert_refused("summary.json does not hold the figures")

    def test_runs_that_do_not_repeat_one_setting(self):
        self.edit_record("open-r4", queue_capacity=2)
        self.assert_refused("the runs of open differ in queue_capacity")

    def test_a_build_that_may_not_be_reported(self):
        for change, reason in (({"build_type": "Debug"}, "is a Debug build"),
                               ({"uncommitted_changes": True}, "uncommitted changes"),
                               ({"git_revision": "unknown"}, "does not know the commit")):
            self.edit_every_record(**{**BUILD, **change})
            self.assert_refused(reason)

    def test_a_time_in_a_document_of_the_results(self):
        path = self.folder / "results" / "notes.md"
        path.write_text("Two books agreed on 2,008,973 messages.\n", encoding="utf-8")
        self.assertEqual(run_check("--check", self.folder), (0, ""))
        path.write_text("At p99 a message takes 80 ns.\n", encoding="utf-8")
        self.assert_refused("notes.md states a time outside the results table")

    def test_settings_of_different_builds(self):
        # Each setting agrees with itself, but the two would stand in one table.
        for repeat in range(1, 6):
            self.edit_record(f"open-r{repeat}", git_revision="1" * 40)
        self.assert_refused("differ in git_revision")

    def test_a_field_that_no_record_may_hold(self):
        for field in ("first_timestamp_ns", "note"):
            self.edit_record("open-r3", **{field: 34200000000677})
            self.assert_refused(f"open-r3 holds {field}, which no record may hold")
            shutil.copy(SAMPLE / "results" / MACHINE / "open-r3.json", self.folder / "results" / MACHINE)
        self.assertEqual(run_check("--check", self.folder), (0, ""))

    def test_a_record_that_does_not_name_its_messages(self):
        for field in SOURCE:
            self.edit_every_record(**SOURCE)
            self.edit_every_record(**{field: None})
            self.assert_refused(f"does not hold {field}")
        self.edit_every_record(**{**SOURCE, "last_message": MESSAGES + 1})
        self.assert_refused("does not hold as many messages as it names")

    def test_settings_of_different_days(self):
        for repeat in range(1, 6):
            self.edit_record(f"open-r{repeat}", source_date="2019-12-30")
        self.assert_refused("differ in source_date")

    def test_busy_programs_are_reported(self):
        self.assertIn("Other programs used 3 to 6 percent", (SAMPLE / "README.md").read_text(encoding="utf-8"))
        self.edit_record("open-r1", others_busy_fraction=None)
        self.assertEqual(run_check("--write", self.folder)[0], 0)
        self.assertIn("do not say how busy", (self.folder / "README.md").read_text(encoding="utf-8"))

    def test_what_a_reader_has_to_know_of_the_threads(self):
        text = (SAMPLE / "README.md").read_text(encoding="utf-8")
        self.assertIn("book minus handler, lies between -4.5 and 7.0 nanoseconds.", text)
        # The share is rounded down, so 99.796 percent never reads as more than it is.
        self.assertIn("| `open` | 100.00 to 100.00 | 98.99 to 99.79 |", text)
        self.edit_record("open-r1", book_on_cpu_fraction=0.5)
        self.assert_refused("summary.json does not hold the figures")
        self.assertEqual(run_check("--write", self.folder)[0], 0)
        self.assertIn("| `open` | 100.00 to 100.00 | 50.00 to 99.59 |",
                      (self.folder / "README.md").read_text(encoding="utf-8"))
        self.edit_record("open-r1", book_on_cpu_fraction=None)
        self.assertEqual(run_check("--write", self.folder)[0], 0)
        self.assertIn("| `open` | 100.00 to 100.00 | not recorded |",
                      (self.folder / "README.md").read_text(encoding="utf-8"))

    def test_stamps_in_a_folder_of_the_machine(self):
        (self.folder / "samples").rename(self.folder / MACHINE)
        (self.folder / "samples").mkdir()
        self.assert_refused("are missing")
        (self.folder / MACHINE).rename(self.folder / "samples" / MACHINE)
        self.assertEqual(run_check("--check", self.folder), (0, ""))

    def test_a_refusal_in_another_process(self):
        (self.folder / "samples" / "open-r1.bin").write_bytes(b"")
        code, problems = run_check("--check", self.folder, jobs=2)
        self.assertEqual(code, 1)
        self.assertIn("do not have the recorded md5", problems)

    def test_a_copied_run(self):
        shutil.copy(self.folder / "samples" / "open-r1.bin", self.folder / "samples" / "open-r2.bin")
        first = json.loads((self.folder / "results" / MACHINE / "open-r1.json").read_text(encoding="utf-8"))
        self.edit_record("open-r2", samples_md5=first["samples_md5"])
        self.assert_refused("two runs of open hold the same stamps")

    def test_a_file_that_is_no_record(self):
        (self.folder / "results" / MACHINE / "notes.txt").write_text("x", encoding="utf-8")
        self.assert_refused("is no record of a run")

    def test_a_time_in_prose(self):
        path = self.folder / "README.md"
        text = path.read_text(encoding="utf-8")
        for time in ("80 ns", "1.5 microseconds", "3\u00b5s", "**80** ns", "80-ns", "80 usec", "80 NS", "0.08 seconds",
                     "0.5 s", "3 sec", "80 nanosec"):
            path.write_text(f"The book takes {time}.\n{text}", encoding="utf-8")
            self.assert_refused("states a time outside the results table")
        path.write_text(f"The ring has 1,024 slots and 10 million elements pass.\n{text}", encoding="utf-8")
        self.assertEqual(run_check("--check", self.folder), (0, ""))

    def test_a_changed_figure(self):
        path = self.folder / "results" / MACHINE / "summary.json"
        summary = json.loads(path.read_text(encoding="utf-8"))
        summary["runs"][0]["service"]["p99"]["ns"] += 0.1
        path.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
        self.assert_refused("summary.json does not hold the figures")

    def test_a_changed_readme(self):
        path = self.folder / "README.md"
        text = path.read_text(encoding="utf-8")
        digit = text.index("(") + 1
        path.write_text(f"{text[:digit]}9{text[digit:]}", encoding="utf-8")
        self.assert_refused("does not hold the figures")

    def test_missing_files(self):
        (self.folder / "samples" / "open-r3.bin").unlink()
        self.assert_refused("are missing")
        (self.folder / "results" / MACHINE / "open-r3.json").unlink()
        self.assert_refused("open lacks one of its repeats")
        for run in ("open-r4", "open-r5"):
            (self.folder / "results" / MACHINE / f"{run}.json").unlink()
        self.assert_refused("open has 2 runs and needs 5")

    def test_compressed_stamps(self):
        path = self.folder / "samples" / "open-r1.bin"
        path.with_name("open-r1.bin.xz").write_bytes(lzma.compress(path.read_bytes()))
        path.unlink()
        self.assertEqual(run_check("--check", self.folder), (0, ""))


class PackTest(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.folder = pathlib.Path(scratch.name) / "copy"
        shutil.copytree(SAMPLE, self.folder)
        add_paced_runs(self.folder)
        self.assertEqual(run_check("--write", self.folder), (0, ""))
        self.summary = self.folder / "results" / MACHINE / "summary.json"

    def pack(self):
        with contextlib.redirect_stderr(io.StringIO()) as problems, contextlib.redirect_stdout(io.StringIO()) as said:
            code = pack_samples.main(["--results", str(self.folder / "results"), "--samples",
                                      str(self.folder / "samples"), "--out", str(self.folder / "release"),
                                      "--readme", str(self.folder / "README.md"), "--jobs", "1"])
        return code, problems.getvalue(), said.getvalue()

    def assert_release_refused(self, reason, *more):
        code, problems = run_check("--check", self.folder, *more, samples="release")
        self.assertEqual(code, 1)
        self.assertIn(reason, problems)

    def test_a_release_holds_the_stamps_of_open_and_saturated_runs(self):
        code, problems, said = self.pack()
        self.assertEqual((code, problems), (0, ""))
        self.assertIn("checked the figures of 10 runs", said)
        self.assertIn("did not recompute 5 paced runs", said)
        packed = {p.relative_to(self.folder / "release").as_posix(): lzma.decompress(p.read_bytes())
                  for p in (self.folder / "release").rglob("*") if p.is_file()}
        self.assertEqual(packed, {f"{MACHINE}/{mode}-r{k}.bin.xz":
                                  (self.folder / "samples" / f"{mode}-r{k}.bin").read_bytes()
                                  for mode in ("open", "saturated") for k in range(1, 6)})

    def test_the_summary_holds_no_sum_of_a_paced_run(self):
        runs = json.loads(self.summary.read_text(encoding="utf-8"))["runs"]
        with_sums = {run["run"].split("-")[0] for run in runs for kind in check_results.KINDS
                     if "sum_ticks" in run.get(kind, {})}
        self.assertEqual(with_sums, {"open", "saturated"})

    def test_missing_paced_stamps_need_the_option(self):
        self.assertEqual(self.pack()[0], 0)
        self.assert_release_refused("are missing")
        # The option covers no other mode.
        (self.folder / "release" / MACHINE / "open-r1.bin.xz").unlink()
        self.assert_release_refused("are missing", "--allow-missing-paced")

    def test_the_option_recomputes_paced_runs_that_are_here(self):
        path = self.folder / "samples" / "paced-r1.bin"
        path.write_bytes(path.read_bytes()[:-1] + b"\1")
        code, problems = run_check("--check", self.folder, "--allow-missing-paced")
        self.assertEqual(code, 1)
        self.assertIn("do not have the recorded md5", problems)

    def test_figures_need_every_stamp(self):
        with self.assertRaises(SystemExit):
            run_check("--write", self.folder, "--allow-missing-paced")

    def test_stored_figures_that_do_not_fit(self):
        self.assertEqual(self.pack()[0], 0)
        good = json.loads(self.summary.read_text(encoding="utf-8"))
        run = next(k for k, r in enumerate(good["runs"]) if r["run"] == "paced-r3")
        no_fit, no_figure = "no figures that fit its record", "does not hold the figures"
        for change, reason in ((lambda s: s["runs"].pop(run), no_fit),
                               (lambda s: s["runs"][run].update(record_md5="0" * 32), no_fit),
                               (lambda s: s["runs"][run]["prediction_against_interval"].update(p50="none"), no_fit),
                               (lambda s: s["runs"][run].update(messages=MESSAGES + 1), no_fit),
                               (lambda s: s["runs"][run].pop("service"), no_fit),
                               (lambda s: s["runs"][run].update(first_timestamp_ns=1), no_fit),
                               (lambda s: s["runs"][run]["service"].update(sum_ticks=1), no_fit),
                               (lambda s: s["runs"][run]["service"]["p50"].update(times=[1, 2]), no_fit),
                               (lambda s: s["runs"][run]["service"]["p50"].update(low_ns=[1, 2]), no_fit),
                               (lambda s: s["runs"][run]["service"].update(p50=[1, 2]), no_fit),
                               (lambda s: s["runs"][run].update(pauses=[1, 2]), no_fit),
                               (lambda s: s["runs"][run].pop("response_without_pauses"), no_fit),
                               (lambda s: s["runs"][run]["response_without_pauses"].update(sum_ticks=1), no_fit),
                               (lambda s: s["runs"][run]["response"]["max"].update(ns=1e9), no_figure),
                               (lambda s: s["settings"]["paced"]["service"]["p50"].update(middle=1.0), no_figure)):
            summary = json.loads(json.dumps(good))
            change(summary)
            self.summary.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8", newline="\n")
            self.assert_release_refused(reason, "--allow-missing-paced")
        self.summary.unlink()
        self.assert_release_refused(no_fit, "--allow-missing-paced")

    def test_a_mode_that_does_not_fit_the_name(self):
        # Under another mode the stamps of a paced run would go into a release.
        for mode in ("Paced", "open"):
            for repeat in range(1, 6):
                path = self.folder / "results" / MACHINE / f"paced-r{repeat}.json"
                record = {**json.loads(path.read_text(encoding="utf-8")), "mode": mode}
                path.write_text(json.dumps(record), encoding="utf-8")
            code, problems = run_check("--write", self.folder)
            self.assertEqual(code, 1)
            self.assertIn("does not fit its name", problems)
            self.assertEqual(self.pack()[0], 1)
            self.assertFalse((self.folder / "release").exists())

    def test_paced_stamps_under_the_name_of_an_open_run(self):
        path = self.folder / "results" / MACHINE / "open-r1.json"
        stamps = (self.folder / "samples" / "paced-r1.bin").read_bytes()
        record = {**json.loads(path.read_text(encoding="utf-8")), "samples_md5": hashlib.md5(stamps).hexdigest()}
        path.write_text(json.dumps({**record, "samples_file": "paced-r1.bin"}), encoding="utf-8")
        code, problems = run_check("--write", self.folder)
        self.assertEqual(code, 1)
        self.assertIn("names the stamps 'paced-r1.bin' of another run", problems)
        path.write_text(json.dumps(record), encoding="utf-8")
        (self.folder / "samples" / "open-r1.bin").write_bytes(stamps)
        code, problems = run_check("--write", self.folder)
        self.assertEqual(code, 1)
        self.assertIn("a schedule that is not even", problems)
        self.assertEqual(self.pack()[0], 1)
        self.assertFalse((self.folder / "release").exists())

    def test_nothing_is_packed_when_the_check_fails(self):
        (self.folder / "samples" / "paced-r1.bin").unlink()
        code, problems, _ = self.pack()
        self.assertEqual(code, 1)
        self.assertIn("are missing", problems)
        self.assertFalse((self.folder / "release").exists())

    def test_a_broken_packed_file(self):
        self.assertEqual(self.pack()[0], 0)
        path = self.folder / "release" / MACHINE / "open-r1.bin.xz"
        path.write_bytes(path.read_bytes()[:-20])
        self.assert_release_refused("cannot be unpacked", "--allow-missing-paced")


class StatisticsTest(unittest.TestCase):
    def test_ranks_of_a_known_case(self):
        # The usual table for the median of 100 values gives ranks 40 and 61.
        self.assertEqual(check_results.interval_ranks(100, 1, 2), (40, 61))
        # With 100 values no interval for p99 has an upper end.
        self.assertIsNone(check_results.interval_ranks(100, 99, 100)[1])

    def test_ranks_against_exact_sums(self):
        for n, a, b in ((10, 1, 2), (57, 1, 2), (1000, 99, 100), (3000, 999, 1000), (5000, 999, 1000)):
            with self.subTest(n=n, a=a, b=b):
                # below[k] is P(B < k) times b ** n, an exact integer.
                below, mass = [0], (b - a) ** n
                for i in range(n + 1):
                    below.append(below[-1] + mass)
                    mass = mass * (n - i) * a // ((i + 1) * (b - a))
                whole = b**n
                self.assertEqual(below[n + 1], whole)
                low, high = check_results.interval_ranks(n, a, b)
                # A tail holds at most 1 / 40 of the mass, and one rank further in holds more.
                self.assertLessEqual(40 * below[low], whole)
                self.assertGreater(40 * below[low + 1], whole)
                if high is None:
                    self.assertGreater(40 * (whole - below[n]), whole)
                else:
                    self.assertLessEqual(40 * (whole - below[high]), whole)
                    self.assertGreater(40 * (whole - below[high - 1]), whole)

    def test_ranks_of_a_long_run(self):
        # With two million values the normal approximation is good to a rank or two.
        n = 2_000_000
        for a, b in ((1, 2), (99, 100), (999, 1000)):
            p = a / b
            half = 1.959964 * (n * p * (1 - p)) ** 0.5
            low, high = check_results.interval_ranks(n, a, b)
            self.assertAlmostEqual(low, n * p - half, delta=3)
            self.assertAlmostEqual(high, n * p + half, delta=3)

    def test_prediction_against_an_interval(self):
        measured = {"ns": 5.0, "low_ns": 4.0, "high_ns": 6.0}
        self.assertEqual([check_results.against(x, measured) for x in (2.5, 4.0, 6.0, 6.1)],
                         ["below", "inside", "inside", "above"])
        self.assertEqual(check_results.against(100.0, {"ns": 5.0, "low_ns": 4.0, "high_ns": None}), "inside")

    def test_percentiles(self):
        values = list(range(1, 1001))
        random.Random(2).shuffle(values)
        figures = check_results.describe(values, 1.0)
        self.assertEqual([figures[k]["ns"] for k in ("p50", "p99", "p99.9", "max")], [500, 990, 999, 1000])
        self.assertEqual(figures["sum_ticks"], 500500)

    def test_prediction_by_hand(self):
        # The second message waits 5 for the first. The third finds the server idle.
        self.assertEqual(predict_response([0, 5, 40], [10, 10, 3]), [10, 15, 3])
        with self.assertRaises(ValueError):
            predict_response([0, 1], [1])

    def test_waits_by_hand(self):
        # The first message is taken 2 after it was due, the second 5 after the first was done
        # and the third 1 after it was due.
        arrivals, taken, done = [0, 5, 40], [2, 15, 41], [10, 20, 44]
        waits = waits_for_the_book(arrivals, taken, done)
        self.assertEqual(waits, [2, 5, 1])
        self.assertEqual(waits_for_the_book([], [], []), [])
        # With the waits put back, the recursion gives the measured response times.
        services = [wait + d - t for wait, t, d in zip(waits, taken, done)]
        self.assertEqual(predict_response(arrivals, services), [10, 15, 4])

    def test_prediction_of_a_solved_queue(self):
        # A queue with random arrivals at half the rate it can serve has a mean response
        # time of two mean service times (M/M/1).
        rng = random.Random(3)
        now, arrivals = 0.0, []
        for _ in range(200000):
            now += rng.expovariate(0.5)
            arrivals.append(now)
        response = predict_response(arrivals, [rng.expovariate(1.0) for _ in arrivals])
        self.assertAlmostEqual(sum(response) / len(response), 2.0, delta=0.1)


if __name__ == "__main__":
    if sys.argv[1:] == ["--make"]:
        make_sample(SAMPLE)
    else:
        unittest.main()
