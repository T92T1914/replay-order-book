"""Checks the stored figures and packs the raw stamps that a release may hold.

    python scripts/pack_samples.py --results results --samples data/samples --out data/release

The stamps of every open and every saturated run go into <out>/<machine>/<run>.bin.xz. The
stamps of a paced run stay out, because they repeat the spacing of the Nasdaq timestamps and
no terms that allow republishing those were found. Lists of its service and response times
stay out as well, because the spacing can be worked out from them where the book is busy.
docs/timing-method.md gives the reason.

Nothing is packed when the check fails. Afterward the check runs again on the packed files.
"""

import argparse
import concurrent.futures
import lzma
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_results  # noqa: E402

PACKED = ("open", "saturated")


def pack_run(samples, record, out):
    name = record["samples_file"]
    (out / f"{name}.xz").write_bytes(lzma.compress(check_results.read_file(samples / name)))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--results", type=pathlib.Path, required=True)
    parser.add_argument("--samples", type=pathlib.Path, required=True)
    parser.add_argument("--out", type=pathlib.Path, required=True)
    parser.add_argument("--readme", type=pathlib.Path, default=check_results.ROOT / "README.md")
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args(argv)
    if args.out.exists():
        parser.error(f"{args.out} exists already, and nothing in it is overwritten")

    def check(samples, *more):
        return check_results.main(["--check", str(args.results), "--samples", str(samples),
                                   "--readme", str(args.readme), "--jobs", str(args.jobs), *more])

    if check(args.samples):
        return 1
    with concurrent.futures.ProcessPoolExecutor(args.jobs) as pool:
        packed = []
        for machine in sorted(p for p in args.results.iterdir() if p.is_dir()):
            out = args.out / machine.name
            out.mkdir(parents=True)
            samples = check_results.samples_of(machine, args.samples)
            packed += [pool.submit(pack_run, samples, record, out)
                       for record in check_results.read_records(machine) if record["mode"] in PACKED]
        for run in packed:
            run.result()
    return check(args.out, "--allow-missing-paced")


if __name__ == "__main__":
    sys.exit(main())
