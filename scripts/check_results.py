"""Computes every latency figure from the raw stamps, and checks the stored ones.

    python scripts/check_results.py --write results
    python scripts/check_results.py --check results

--write reads the run records in each machine folder, computes the figures from the stamps
the records name, and writes <machine>/summary.json. It also fills the results table of the
README between its two marker comments. --check computes everything again and exits 1 when
a stored figure, a record or a file of stamps does not agree. A missing file of stamps
fails the check. So does a time with a unit from ns to seconds anywhere else in the README
or in a Markdown file of the results folder, because nothing would recompute it. The search
finds digits before a usual form of a unit, such as us, usec or microseconds. It does not
find a number written as a word or without a unit.

A release leaves out the stamps of the paced runs, because they hold the schedule of the
recorded day. With --allow-missing-paced the check takes the figures of such a run from
summary.json, computes everything else, and prints how many runs it did not recompute.

A percentile p of n values is the value of rank ceil(n * p) in sorted order. Its 95 percent
interval runs between two ranks taken from the binomial distribution with n and p, so it
assumes nothing about the shape of the distribution. It does assume independent values, and
messages that wait behind each other are not independent. The range over the repeated runs
stands beside it for that reason. If the runs are independent and alike, the range over k
of them holds the median over all possible runs with a probability of 1 - 2 ** (1 - k),
which is 93.8 percent for five and 96.9 percent for six. The maximum is one observation and
gets no interval.

A pause is a wait of more than PAUSE_NS nanoseconds in which a message was due, the one
before it was done and the book thread had not taken it. For the response time without
pauses each such wait is set to the median wait of its run, and Lindley's recursion then
gives the times of all messages again. A pause inside a book update counts as service time
and stays. The limit was chosen after the runs of the recorded day were seen.
"""

import argparse
import array
import concurrent.futures
import functools
import hashlib
import json
import lzma
import math
import pathlib
import re
import statistics
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from predict_response import predict_response, waits_for_the_book  # noqa: E402
from run_latency import FIELDS, publishable, refusal_of  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parent.parent
PERCENTILES = {"p50": (1, 2), "p99": (99, 100), "p99.9": (999, 1000)}
BEGIN, END = "<!-- results table begin -->", "<!-- results table end -->"
MODES = ("open", "paced", "saturated")
LEVEL = 0.95
FEWEST_RUNS = 5
PAUSE_NS = 10_000
# A time in prose, such as 80 ns, **80** ns or 1.5 microseconds.
TIME_IN_PROSE = re.compile(r"\d[\s*_`-]*(?:[nu\u00b5\u03bcm]|nano|micro|milli)?s(?:ecs?|econds?)?\b", re.IGNORECASE)
# What may differ between the repeated runs of one setting. Everything else in a record
# has to be equal, or the runs did not repeat the same thing.
VARIES = {"run", "started_utc", "samples_file", "samples_md5", "pushes_blocked", "ticks_per_ns",
          "schedule_ticks_per_ns", "clock_step_ticks", "clock_rounding_ticks", "timer_overhead_min_ticks",
          "timer_overhead_median_ticks", "clock_offset_low_ticks", "clock_offset_high_ticks", "others_busy_fraction",
          "handler_on_cpu_fraction", "book_on_cpu_fraction"}
# What all runs in the folder of one machine have in common, or one table would mix builds,
# slices or states of the machine.
SHARED = ("git_revision", "compiler", "build_type", "build_flags", "cpu", "operating_system", "power_state",
          "isolated_cpus", "process_priority", "allocator", "source_file", "source_date", "slice", "slice_md5",
          "stock_locate")
# What names the messages a run timed.
NAMING = ("source_file", "source_date", "slice", "slice_md5", "stock_locate", "first_message", "last_message")
KINDS = ("service", "response", "response_without_pauses", "predicted_response")


class Disagreement(Exception):
    """A stored figure, a record or a file of stamps does not agree with the others."""


@functools.lru_cache(maxsize=None)
def interval_ranks(n, numerator, denominator):
    """The ranks (from 1) of the interval of a percentile, or None where none exists.

    With B binomial(n, p), the interval from rank low to rank high holds the percentile
    with probability P(low <= B < high). Each tail gets at most half of what the level
    leaves.
    """
    p = numerator / denominator
    tail = (1 - LEVEL) / 2
    mode = min(n, int((n + 1) * p))
    at_mode = math.exp(math.lgamma(n + 1) - math.lgamma(mode + 1) - math.lgamma(n - mode + 1)
                       + mode * math.log(p) + (n - mode) * math.log1p(-p))
    reach = int(12 * math.sqrt(n * p * (1 - p))) + 12
    first, last = max(0, mode - reach), min(n, mode + reach)
    mass = {mode: at_mode}
    for k in range(mode, first, -1):
        mass[k - 1] = mass[k] * k / (n - k + 1) * (1 - p) / p
    for k in range(mode, last):
        mass[k + 1] = mass[k] * (n - k) / (k + 1) * p / (1 - p)

    low, below = None, 0.0  # below is P(B < low)
    for k in range(first, last + 1):
        below += mass[k]
        if below > tail:
            low = k  # P(B < k) is still within the tail, P(B < k + 1) is not
            break
    high, above = None, 0.0
    for k in range(last, first - 1, -1):
        above += mass[k]
        if above > tail:
            high = k + 1
            break
    return (low if low >= 1 else None), (high if high <= n else None)


def describe(values, ticks_per_ns):
    """The figures of one list of times in ticks, in nanoseconds."""
    ordered = sorted(values)
    n = len(ordered)

    def ns(ticks):
        return round(ticks / ticks_per_ns, 1)

    figures = {}
    for name, (numerator, denominator) in PERCENTILES.items():
        rank = -(-n * numerator // denominator)
        low, high = interval_ranks(n, numerator, denominator)
        figures[name] = {
            "ns": ns(ordered[rank - 1]),
            "low_ns": None if low is None else ns(ordered[low - 1]),
            "high_ns": None if high is None else ns(ordered[high - 1]),
        }
    figures["max"] = {"ns": ns(ordered[-1])}
    figures["sum_ticks"] = sum(ordered)
    return figures


def read_file(path):
    """The bytes of a file of stamps, plain or compressed, or None when neither form exists."""
    if path.exists():
        return path.read_bytes()
    packed = path.with_name(path.name + ".xz")
    if not packed.exists():
        return None
    try:
        return lzma.decompress(packed.read_bytes())
    except lzma.LZMAError as error:
        raise Disagreement(f"{packed} cannot be unpacked, {error}") from error


def read_stamps(folder, record):
    """Reads the stamps a record names and checks them against the record."""
    path = folder / record["samples_file"]
    data = read_file(path)
    if data is None:
        raise Disagreement(f"{record['run']}: the stamps {path} are missing")
    if hashlib.md5(data).hexdigest() != record["samples_md5"]:
        raise Disagreement(f"{record['run']}: the stamps do not have the recorded md5")
    if len(data) != 32 * record["messages"]:
        raise Disagreement(f"{record['run']}: the stamps do not hold {record['messages']} messages")
    words = array.array("Q")
    words.frombytes(data)
    if sys.byteorder == "big":
        words.byteswap()
    index, intended, dequeued, updated = (words[k::4] for k in range(4))
    if index != array.array("Q", range(len(index))):
        raise Disagreement(f"{record['run']}: a message is missing or out of order")
    return intended, dequeued, updated


def summarize_run(folder, record):
    """Every figure of one run."""
    intended, dequeued, updated = read_stamps(folder, record)
    rate = record["ticks_per_ns"]
    service = [u - d for d, u in zip(dequeued, updated)]
    figures = {"run": record["run"], "record_md5": md5_of_record(record), "messages": record["messages"],
               "service": describe(service, rate)}
    if record["mode"] == "saturated":
        if any(intended):
            raise Disagreement(f"{record['run']}: a saturated run holds an intended time")
        seconds = (updated[-1] - dequeued[0]) / rate * 1e-9
        figures["messages_per_second"] = round(record["messages"] / seconds)
    else:
        # An even schedule has gaps that differ by the rounding to whole ticks and no more.
        gaps = [b - a for a, b in zip(intended, intended[1:])]
        if record["mode"] == "open" and max(gaps) - min(gaps) > 2:
            raise Disagreement(f"{record['run']}: an open run holds a schedule that is not even")
        figures["response"] = describe([u - i for i, u in zip(intended, updated)], rate)
        waits = waits_for_the_book(intended, dequeued, updated)
        limit, usual = PAUSE_NS * rate, statistics.median_low(waits)
        figures["pauses"] = sum(wait > limit for wait in waits)
        without = [(usual if wait > limit else wait) + s for wait, s in zip(waits, service)]
        figures["response_without_pauses"] = describe(predict_response(intended, without), rate)
        figures["predicted_response"] = describe(predict_response(intended, service), rate)
        figures["prediction_against_interval"] = compare_prediction(figures)
    if record["mode"] == "paced":
        # The sum of the service times can give back the time between the first and the last
        # message of the schedule. docs/timing-method.md says when. No figure uses the sums.
        for kind in KINDS:
            del figures[kind]["sum_ticks"]
    return figures


def paced_form(figures):
    """Whether an entry holds the figures of a paced run and nothing else, such as a list of times."""
    fields = {**{name: {"ns", "low_ns", "high_ns"} for name in PERCENTILES}, "max": {"ns"}}
    return (figures.keys() == {"run", "record_md5", "messages", *KINDS, "pauses", "prediction_against_interval"}
            and isinstance(figures["pauses"], int)
            and all(figures[kind].keys() == fields.keys() for kind in KINDS)
            and all(figures[kind][name].keys() == fields[name] for kind in KINDS for name in fields)
            and all(value is None or isinstance(value, (int, float))
                    for kind in KINDS for name in fields for value in figures[kind][name].values()))


def stored_figures(folder, record):
    """The figures summary.json holds for a run whose stamps are not here."""
    try:
        runs = json.loads((folder / "summary.json").read_text(encoding="utf-8"))["runs"]
        figures, = (run for run in runs if run["run"] == record["run"])
        fits = (paced_form(figures)
                and figures["record_md5"] == md5_of_record(record) and figures["messages"] == record["messages"]
                and figures["prediction_against_interval"] == compare_prediction(figures)
                and all(figures[kind][name]["ns"] >= 0 for kind in KINDS for name in (*PERCENTILES, "max")))
    except (OSError, ValueError, KeyError, TypeError, AttributeError):
        fits = False
    if not fits:
        raise Disagreement(f"{record['run']}: summary.json holds no figures that fit its record")
    return figures


def md5_of_record(record):
    """Ties the summary to every field of a record, also those no figure depends on."""
    return hashlib.md5(json.dumps(record, sort_keys=True).encode()).hexdigest()


def against(predicted, measured):
    """Where a predicted percentile lies against the 95 percent interval of the measured one."""
    if measured["low_ns"] is not None and predicted < measured["low_ns"]:
        return "below"
    if measured["high_ns"] is not None and predicted > measured["high_ns"]:
        return "above"
    return "inside"


def compare_prediction(figures):
    return {name: against(figures["predicted_response"][name]["ns"], figures["response"][name])
            for name in PERCENTILES}


def group_by_setting(records):
    """Groups the records by setting and refuses a group that does not repeat one thing."""
    groups = {}
    for record in records:
        match = re.fullmatch(r"(.+)-r(\d+)", record["run"])
        if not match:
            raise Disagreement(f"the run name {record['run']!r} does not end in its repeat")
        # The mode decides whether the stamps of a run may leave the machine, so it is
        # held against the name the driver gave the run.
        if record["mode"] not in MODES or match[1].split("-")[0] != record["mode"]:
            raise Disagreement(f"{record['run']} has the mode {record['mode']!r}, which does not fit its name")
        if record["samples_file"] != f"{record['run']}.bin":
            raise Disagreement(f"{record['run']} names the stamps {record['samples_file']!r} of another run")
        unknown = sorted(record.keys() - FIELDS)
        if unknown:
            raise Disagreement(f"{record['run']} holds {' and '.join(unknown)}, which no record may hold")
        long = sorted(field for field, value in publishable(record).items() if value != record[field])
        if long:
            raise Disagreement(f"{record['run']} holds more digits of {' and '.join(long)} than may be published")
        missing = [field for field in NAMING if record.get(field) is None]
        if missing:
            raise Disagreement(f"{record['run']} does not hold {' and '.join(missing)}")
        if record["last_message"] - record["first_message"] + 1 != record["messages"]:
            raise Disagreement(f"{record['run']} does not hold as many messages as it names")
        refusal = refusal_of(record)
        if refusal:
            raise Disagreement(f"{record['run']} may not be reported, {refusal}")
        groups.setdefault(match[1], {})[int(match[2])] = record
    for name, group in groups.items():
        if sorted(group) != list(range(1, len(group) + 1)):
            raise Disagreement(f"{name} lacks one of its repeats")
        if len(group) < FEWEST_RUNS:
            raise Disagreement(f"{name} has {len(group)} runs and needs {FEWEST_RUNS}")
        if len({r["samples_md5"] for r in group.values()}) != len(group):
            raise Disagreement(f"two runs of {name} hold the same stamps")
        fixed = [{k: v for k, v in r.items() if k not in VARIES} for r in group.values()]
        for other in fixed[1:]:
            different = sorted(k for k in fixed[0].keys() | other.keys() if fixed[0].get(k) != other.get(k))
            if different:
                raise Disagreement(f"the runs of {name} differ in {', '.join(different)}")
    return {name: [group[k]["run"] for k in sorted(group)] for name, group in groups.items()}


def span(values):
    """The lowest and the highest value, or None when a record lacks it."""
    return None if None in values else {"lowest": min(values), "highest": max(values)}


def clock_offset(records):
    """How far the clocks of the two processors may lie apart, in ns, over all runs with a response time."""
    scheduled = [r for r in records if r["mode"] != "saturated"]
    if not scheduled or any(f"clock_offset_{end}_ticks" not in r for r in scheduled for end in ("low", "high")):
        return None
    return {"lowest": round(min(r["clock_offset_low_ticks"] / r["ticks_per_ns"] for r in scheduled), 1),
            "highest": round(max(r["clock_offset_high_ticks"] / r["ticks_per_ns"] for r in scheduled), 1)}


def timer(records):
    """What an empty timed block takes at the median and how far the clock advances at a time, in ns.

    A step of one tick can also mean that the steps differ in length, so it is left out.
    """
    if any(field not in r for r in records for field in ("timer_overhead_median_ticks", "clock_step_ticks")):
        return None
    block, step = ([round(r[field] / r["ticks_per_ns"], 1) for r in records]
                   for field in ("timer_overhead_median_ticks", "clock_step_ticks"))
    return {"empty_block": span(block), "step": span(step) if all(r["clock_step_ticks"] > 1 for r in records) else None}


def combine(runs):
    """The middle and the range of each figure over the repeated runs of one setting.

    The middle is taken for each figure on its own, so two figures can come from different
    runs. With an even number of runs it is the lower of the two in the middle.
    """
    def spread(values):
        return {"middle": statistics.median_low(values), "lowest": min(values), "highest": max(values)}

    combined = {"runs": len(runs)}
    for kind in KINDS:
        if kind in runs[0]:
            combined[kind] = {name: spread([r[kind][name]["ns"] for r in runs]) for name in (*PERCENTILES, "max")}
    if "response" in combined:
        combined["runs_with_prediction_inside_interval"] = {
            name: sum(r["prediction_against_interval"][name] == "inside" for r in runs) for name in PERCENTILES}
        combined["pauses"] = spread([r["pauses"] for r in runs])
    if "messages_per_second" in runs[0]:
        combined["messages_per_second"] = spread([r["messages_per_second"] for r in runs])
    return combined


def samples_of(folder, samples):
    """The folder that holds the stamps of one machine.

    The driver keeps the stamps of each machine apart. The small sample of the tests holds
    one machine and has no folder for it.
    """
    return samples / folder.name if (samples / folder.name).is_dir() else samples


def read_records(folder):
    records = []
    for path in sorted(folder.iterdir()):
        if path.name == "summary.json":
            continue
        if path.suffix != ".json":
            raise Disagreement(f"{path} is no record of a run")
        record = json.loads(path.read_text(encoding="utf-8"))
        if record["run"] != path.stem:
            raise Disagreement(f"{path} holds the record of {record['run']}")
        records.append(record)
    if not records:
        raise Disagreement(f"{folder} holds no run")
    return records


def summarize_machine(folder, samples, jobs, allow_missing_paced=False):
    """The summary of one machine, and the runs whose figures were not computed again."""
    samples = samples_of(folder, samples)
    records = read_records(folder)
    for field in SHARED:
        if len({json.dumps(record.get(field)) for record in records}) != 1:
            raise Disagreement(f"the runs in {folder} differ in {field}")
    groups = group_by_setting(records)
    stored = [record for record in records if allow_missing_paced and record["mode"] == "paced"
              and not any((samples / f"{record['samples_file']}{end}").exists() for end in ("", ".xz"))]
    present = [record for record in records if record not in stored]
    if jobs == 1:
        computed = [summarize_run(samples, record) for record in present]
    else:
        with concurrent.futures.ProcessPoolExecutor(jobs) as pool:
            computed = list(pool.map(summarize_run, [samples] * len(present), present))
    by_name = {run["run"]: run for run in computed + [stored_figures(folder, record) for record in stored]}
    runs = [by_name[record["run"]] for record in records]
    settings = {name: combine([by_name[run] for run in members]) for name, members in groups.items()}
    # Nothing keeps other programs off the machine, so the table says how busy they were
    # and how much of its processor each of the two threads got.
    by_run = {record["run"]: record for record in records}
    for name, members in groups.items():
        settings[name]["on_cpu_fraction"] = {
            thread: span([by_run[run].get(f"{thread}_on_cpu_fraction") for run in members])
            for thread in ("handler", "book")}
    summary = {"level": LEVEL, "pause_ns": PAUSE_NS,
               "others_busy_fraction": span([r.get("others_busy_fraction") for r in records]),
               "timer_ns": timer(records), "clock_offset_ns": clock_offset(records), "settings": settings, "runs": runs}
    return summary, [record["run"] for record in stored]


def percent(share):
    """A range of shares in percent, rounded down so that none reads as more than the record gives."""
    if share is None:
        return "not recorded"
    low, high = (math.floor(round(share[end] * 10000, 6)) / 100 for end in ("lowest", "highest"))
    return f"{low:.2f} to {high:.2f}"


def between(ends):
    """A range of times, or one time when both ends are equal."""
    low, high = f"{ends['lowest']:,.1f}", f"{ends['highest']:,.1f}"
    return low if low == high else f"{low} to {high}"


def results_table(summaries):
    """The results of the README. Every number in them comes from the summaries."""
    def cell(spread, digits=1):
        return f"{spread['middle']:,.{digits}f} ({spread['lowest']:,.{digits}f} to {spread['highest']:,.{digits}f})"

    names = (*PERCENTILES, "max")
    blocks = []
    for machine, summary in summaries.items():
        lines = [f"Times on `{machine}` in nanoseconds. Each cell holds the middle of the repeated runs, with the "
                 "lowest and the highest run in parentheses. For an even number of runs the middle is the lower "
                 "of two. The range is not the 95 percent interval of a percentile within a run, which "
                 f"`results/{machine}/summary.json` holds for every run.",
                 "", "| Setting | Runs | Time | p50 | p99 | p99.9 | max |",
                 "| --- | --- | --- | --- | --- | --- | --- |"]
        for setting, figures in summary["settings"].items():
            start = f"| `{setting}` | {figures['runs']} |"
            for kind in KINDS:
                if kind in figures:
                    cells = " | ".join(cell(figures[kind][name]) for name in names)
                    lines.append(f"{start} {kind.replace('_', ' ')} | {cells} |")
            if "response" in figures:
                inside = " | ".join(f"{figures['runs_with_prediction_inside_interval'][name]} of {figures['runs']}"
                                    for name in PERCENTILES)
                lines.append(f"{start} runs with the prediction inside the measured interval | {inside} | |")
        for setting, figures in summary["settings"].items():
            if "messages_per_second" in figures:
                lines += ["", f"`{setting}` took {cell(figures['messages_per_second'], 0)} messages a second."]
        busy = summary["others_busy_fraction"]
        lines += ["", "The records do not say how busy other programs kept the machine." if busy is None else
                  f"Other programs used {100 * busy['lowest']:.0f} to {100 * busy['highest']:.0f} percent of the "
                  "machine's processor time during a run."]
        cost = summary["timer_ns"]
        if cost is not None:
            step = f", and the clock advances in steps of {between(cost['step'])} nanoseconds" if cost["step"] else ""
            lines += ["", f"An empty timed block took {between(cost['empty_block'])} nanoseconds at the median of a "
                      f"run{step}. Every service time contains one reading of the clock, which is not subtracted."]
        offset = summary["clock_offset_ns"]
        if offset is not None:
            lines += ["", "The offset between the clocks of the two processors, book minus handler, lies between "
                      f"{offset['lowest']:,.1f} and {offset['highest']:,.1f} nanoseconds. Every response time contains "
                      "it, and it is not subtracted."]
        lines += ["", "While another program or an interrupt had the processor of a thread, messages waited. The next "
                  "table gives the percentage of a run in which each thread had its processor, for the lowest and the "
                  f"highest run. A pause is a wait of more than {PAUSE_NS / 1000:g} microseconds in which a message "
                  "was due, the one before it was done and the book thread had not taken it. The rows without pauses "
                  "set each of these waits to the median wait of the run and keep every other wait and every service "
                  "time as measured, so a pause inside a book update stays in them.",
                  "", "| Setting | Handler thread | Book thread | Pauses |",
                  "| --- | --- | --- | --- |"]
        for setting, figures in summary["settings"].items():
            shares = figures["on_cpu_fraction"]
            pauses = cell(figures["pauses"], 0) if "pauses" in figures else "not counted without a schedule"
            lines.append(f"| `{setting}` | {percent(shares['handler'])} | {percent(shares['book'])} | {pauses} |")
        blocks.append("\n".join(lines))
    return "\n\n".join(blocks)


def refuse_time(text, where):
    stray = TIME_IN_PROSE.search(text)
    if stray:
        raise Disagreement(f"{where} states a time outside the results table: {stray[0]!r}")


def with_table(text, table):
    """The README text with the table between its markers."""
    if text.count(BEGIN) != 1 or text.count(END) != 1:
        raise Disagreement("the README does not hold the two markers of the results table once each")
    before, rest = text.split(BEGIN)
    after = rest.split(END)[1]
    refuse_time(before, "the README")
    refuse_time(after, "the README")
    return f"{before}{BEGIN}\n{table}\n{END}{after}"


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--check", type=pathlib.Path, metavar="RESULTS")
    action.add_argument("--write", type=pathlib.Path, metavar="RESULTS")
    parser.add_argument("--samples", type=pathlib.Path, default=ROOT / "data" / "samples")
    parser.add_argument("--readme", type=pathlib.Path, default=ROOT / "README.md")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--allow-missing-paced", action="store_true",
                        help="with --check, take the figures of paced runs without stamps from summary.json")
    args = parser.parse_args(argv)
    if args.write and args.allow_missing_paced:
        parser.error("--write needs the stamps of every run")
    results = args.check or args.write
    machines = sorted(p for p in results.iterdir() if p.is_dir()) if results.is_dir() else []
    try:
        if not machines:
            raise Disagreement(f"{results} holds no machine folder")
        for path in sorted(results.rglob("*.md")):
            refuse_time(path.read_text(encoding="utf-8"), path)
        summaries, not_computed = {}, []
        for machine in machines:
            summaries[machine.name], stored = summarize_machine(machine, args.samples, args.jobs,
                                                                args.allow_missing_paced)
            not_computed += stored
        readme = args.readme.read_text(encoding="utf-8")
        expected_readme = with_table(readme, results_table(summaries))
        for machine in machines:
            path = machine / "summary.json"
            text = json.dumps(summaries[machine.name], indent=2) + "\n"
            if args.write:
                path.write_text(text, encoding="utf-8", newline="\n")
            elif not path.exists() or path.read_text(encoding="utf-8") != text:
                raise Disagreement(f"{path} does not hold the figures the stamps give")
        if args.write:
            args.readme.write_text(expected_readme, encoding="utf-8", newline="\n")
        elif readme != expected_readme:
            raise Disagreement(f"the table in {args.readme} does not hold the figures the stamps give")
    except Disagreement as problem:
        print(f"check_results: {problem}", file=sys.stderr)
        return 1
    count = sum(len(s["runs"]) for s in summaries.values()) - len(not_computed)
    print(f"{'wrote' if args.write else 'checked'} the figures of {count} runs on {len(machines)} machines")
    if not_computed:
        print(f"did not recompute {len(not_computed)} paced runs, whose stamps are not here")
    return 0


if __name__ == "__main__":
    sys.exit(main())
