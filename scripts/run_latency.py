"""Runs the latency harness and records each run with the machine it ran on.

Each run writes two files. The raw stamps go to <samples>/<machine>/<run>.bin and stay out of
the repository. The record goes to <results>/<machine>/<run>.json. It holds what the
harness reports, the state of the machine, the name and the date of the Nasdaq file, and the
md5 of the slice and of the stamps. It holds no percentile of service or response time and no
Nasdaq timestamp.

The name and the date come from the record scripts/fetch_itch.py writes beside a slice. A
slice without that record is refused.

    python scripts/run_latency.py --harness build/latency --slice data/AAPL.01302020.itch --locate 13
        --machine ryzen-7800x3d-windows --samples data/samples --handler-cpu 8 --book-cpu 12
        --plan open:100000 paced:1:09:30:00:09:31:00 saturated

A plan entry is open:<messages per second>, saturated, or
paced:<speed up>[:<from>:<to>] with both times as HH:MM:SS.
"""

import argparse
import ctypes
import datetime
import hashlib
import json
import os
import pathlib
import platform
import re
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
CLOCK = r"(\d\d):(\d\d):(\d\d)"
# Every field a record may hold. Records are published, so a harness that reports anything
# else is refused. Older builds report the Nasdaq timestamps of the first and last message.
FIELDS = frozenset("""
    run started_utc operating_system power_state isolated_cpus process_priority allocator
    source_file source_date slice slice_md5 stock_locate messages first_message last_message
    mode rate_per_second speedup queue_capacity element_bytes pushes_blocked
    applied ignored rejected final_book_hash one_thread_book_hash
    clock ticks_per_ns schedule_ticks_per_ns clock_step_ticks clock_rounding_ticks
    timer_overhead_min_ticks timer_overhead_median_ticks clock_offset_low_ticks clock_offset_high_ticks
    handler_cpu book_cpu handler_core_cpus book_core_cpus same_physical_core
    others_busy_fraction handler_on_cpu_fraction book_on_cpu_fraction
    cpu git_revision uncommitted_changes compiler build_type build_flags
    samples_file samples_md5
""".split())
# The decimals of the fields that are measured over the whole run. Each is a ratio of two
# counts of clock steps, and with more decimals only some lengths of the run fit it. The
# length of a paced run is close to the time between two Nasdaq timestamps.
DECIMALS = {"others_busy_fraction": 3, "handler_on_cpu_fraction": 5, "book_on_cpu_fraction": 5, "ticks_per_ns": 9}


def nanoseconds(hours, minutes, seconds):
    return (int(hours) * 3600 + int(minutes) * 60 + int(seconds)) * 10**9


def parse_entry(entry):
    """Turns one plan entry into a run name and the harness options for it."""
    if entry == "saturated":
        return "saturated", ["--mode", "saturated"]
    match = re.fullmatch(r"open:(\d+)", entry)
    if match and int(match[1]) > 0:
        return f"open-{match[1]}", ["--mode", "open", "--rate", match[1]]
    match = re.fullmatch(rf"paced:(\d+)(?::{CLOCK}:{CLOCK})?", entry)
    if match and int(match[1]) > 0:
        name, options = f"paced-{match[1]}x", ["--mode", "paced", "--speedup", match[1]]
        if match[2]:
            start, end = nanoseconds(*match.group(2, 3, 4)), nanoseconds(*match.group(5, 6, 7))
            if start >= end:
                raise ValueError(f"{entry!r} ends before it starts")
            name += "-" + "".join(match.group(2, 3, 4)) + "-" + "".join(match.group(5, 6, 7))
            options += ["--from-ns", str(start), "--to-ns", str(end)]
        return name, options
    raise ValueError(f"cannot read the plan entry {entry!r}")


def md5_of(path):
    digest = hashlib.md5()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def source_of(path, locate):
    """The Nasdaq file a slice was cut from and the day it holds.

    Both come from the record beside the slice. The Nasdaq directory names a file by its
    day, such as 01302020.NASDAQ_ITCH50.gz.
    """
    cut = json.loads(path.with_name(path.name + ".json").read_text(encoding="utf-8"))
    if cut["slice"] != path.name or cut["stock_locate"] != locate:
        raise ValueError(f"it describes {cut['slice']} with the stock locate code {cut['stock_locate']}")
    match = re.fullmatch(r"(\d\d)(\d\d)(\d{4})\..+", cut["file"])
    if not match:
        raise ValueError(f"the file name {cut['file']!r} does not begin with a day")
    day = datetime.date(int(match[3]), int(match[1]), int(match[2]))
    return {"source_file": cut["file"], "source_date": day.isoformat()}


def output_of(*command):
    try:
        done = subprocess.run(command, capture_output=True, text=True, check=True, timeout=30)
    except (OSError, subprocess.SubprocessError):
        return None
    return done.stdout.strip()


def power_state():
    if sys.platform == "win32":
        text = output_of("powercfg", "/getactivescheme")
        match = re.search(r"\(([^)]*)\)\s*$", text or "")
        return f"power plan {match[1]}" if match else None
    governors = set()
    for path in pathlib.Path("/sys/devices/system/cpu").glob("cpu[0-9]*/cpufreq/scaling_governor"):
        try:
            governors.add(path.read_text().strip())
        except OSError:
            return None
    return "governor " + " and ".join(sorted(governors)) if governors else None


def process_priority():
    """The priority the harness gets from this process.

    Windows hands only the two lowest classes on to a child. Under any other the harness
    runs at normal priority.
    """
    if sys.platform != "win32":
        return f"nice {os.nice(0)}"
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.GetCurrentProcess.restype = ctypes.c_void_p
    kernel.GetPriorityClass.argtypes = [ctypes.c_void_p]
    found = kernel.GetPriorityClass(kernel.GetCurrentProcess())
    return {0x40: "idle", 0x4000: "below normal"}.get(found, "normal") if found else None


def isolated_cpus():
    if sys.platform == "win32":
        return "none"
    try:
        return pathlib.Path("/sys/devices/system/cpu/isolated").read_text().strip() or "none"
    except OSError:
        return None


def refusal_of(build):
    """Why runs of this build should not be recorded, or None."""
    if build["git_revision"] == "unknown":
        return "the harness does not know the commit it was built from"
    if build["uncommitted_changes"]:
        return "the harness was built from files with uncommitted changes, so no commit names its source"
    if build["build_type"] != "Release":
        return f"the harness is a {build['build_type'] or 'plain'} build and not a Release build"
    return None


def build_of(harness):
    """What the harness says it was built from."""
    done = subprocess.run([str(harness), "--build"], capture_output=True, text=True, check=True, timeout=30)
    return json.loads(done.stdout)


def differences(path, now):
    """The fields in which a recorded run differs from the runs that would follow it."""
    record = json.loads(path.read_text(encoding="utf-8"))
    return sorted(key for key, value in now.items() if record.get(key) != value)


def run_one(harness, options, samples):
    """Runs the harness once and returns its record."""
    with tempfile.TemporaryDirectory() as scratch:
        record = pathlib.Path(scratch, "run.json")
        subprocess.run([str(harness), *options, "--samples", str(samples), "--json", str(record)], check=True)
        return json.loads(record.read_text(encoding="utf-8"))


def publishable(record):
    """The record with the fields rounded that would otherwise narrow down the length of the run."""
    return {field: round(value, DECIMALS[field]) if field in DECIMALS and value is not None else value
            for field, value in record.items()}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--harness", type=pathlib.Path, required=True)
    parser.add_argument("--slice", type=pathlib.Path, required=True)
    parser.add_argument("--locate", type=int, required=True)
    parser.add_argument("--machine", required=True, help="folder name for the results, such as ryzen-7800x3d-windows")
    parser.add_argument("--results", type=pathlib.Path, default=ROOT / "results")
    parser.add_argument("--samples", type=pathlib.Path, required=True)
    parser.add_argument("--plan", nargs="+", required=True)
    parser.add_argument("--repeat", type=int, default=6, help="how many times each plan entry runs")
    parser.add_argument("--resume", action="store_true", help="skip the runs of the plan that are recorded already")
    parser.add_argument("--capacity", type=int, default=1024)
    parser.add_argument("--handler-cpu", type=int, required=True)
    parser.add_argument("--book-cpu", type=int, required=True)
    parser.add_argument("--clock", choices=["tsc", "os"], default="tsc")
    parser.add_argument("--any-build", action="store_true",
                        help="accept a harness without a clean commit or without optimization, for tests")
    args = parser.parse_args(argv)
    if not re.fullmatch(r"[a-z0-9][a-z0-9.-]*", args.machine):
        parser.error("--machine may hold lower case letters, digits, dots and hyphens")
    if args.repeat < 1:
        parser.error("--repeat must be at least 1")
    try:
        plan = [parse_entry(entry) for entry in args.plan]
    except ValueError as error:
        parser.error(str(error))

    build = build_of(args.harness)
    refusal = refusal_of(build)
    if refusal and not args.any_build:
        parser.error(refusal)
    try:
        source = source_of(args.slice, args.locate)
    except (OSError, ValueError, KeyError, TypeError) as error:
        parser.error(f"the record beside the slice does not say which Nasdaq file it was cut from: {error}")
    setting = f"{args.clock}-q{args.capacity}-cpu{args.handler_cpu}-{args.book_cpu}"
    runs = [(f"{name}-{setting}-r{repeat}", options)
            for repeat in range(1, args.repeat + 1) for name, options in plan]
    if len({run for run, _ in runs}) != len(runs):
        parser.error("the plan names one setting twice")
    results = args.results / args.machine
    samples_folder = args.samples / args.machine
    results.mkdir(parents=True, exist_ok=True)
    samples_folder.mkdir(parents=True, exist_ok=True)
    common = {
        "operating_system": platform.platform(),
        "power_state": power_state(),
        "isolated_cpus": isolated_cpus(),
        "process_priority": process_priority(),
        "allocator": "default operator new of the C++ runtime",
        **source,
        "slice": args.slice.name,
        "slice_md5": md5_of(args.slice),
    }
    missing = []
    for run, options in runs:
        files = [path for path in (results / f"{run}.json", samples_folder / f"{run}.bin") if path.exists()]
        if len(files) == 1:
            parser.error(f"{run} stopped halfway and left only {files[0]}, which has to be moved away first")
        if files and not args.resume:
            parser.error(f"{run} was recorded before, and no run is overwritten. --resume goes on after it")
        if files:
            try:
                different = differences(files[0], {**common, **build, "stock_locate": args.locate})
            except ValueError:
                parser.error(f"the record {files[0]} cannot be read")
            if different:
                parser.error(f"{run} was recorded with another {' and '.join(different)}, so no run can join it")
        else:
            missing.append((run, options))
    if len(missing) < len(runs):
        print(f"{len(runs) - len(missing)} of {len(runs)} runs are recorded already", flush=True)
    fixed = ["--slice", str(args.slice), "--locate", str(args.locate), "--capacity", str(args.capacity),
             "--handler-cpu", str(args.handler_cpu), "--book-cpu", str(args.book_cpu), "--clock", args.clock]
    # The list goes through the whole plan once for each repeat, so a slow spell of the
    # machine does not fall on all runs of one setting.
    for run, options in missing:
        samples = samples_folder / f"{run}.bin"
        started = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
        record = {"run": run, "started_utc": started, **common,
                  **publishable(run_one(args.harness, fixed + options, samples))}
        unknown = sorted(record.keys() - FIELDS)
        if unknown:
            samples.unlink()
            sys.exit(f"{run} is not recorded, because this harness reports {' and '.join(unknown)}")
        record["samples_file"] = samples.name
        record["samples_md5"] = md5_of(samples)
        path = results / f"{run}.json"
        path.write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8", newline="\n")
        print(f"{run}: {record['messages']} messages, other processes used "
              f"{record['others_busy_fraction']} of the machine", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
