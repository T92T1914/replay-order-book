#!/usr/bin/env python3
"""Draw the percentile figure of the timing runs from summary.json, or check the drawn files.

  python scripts/draw_figure.py --fonts FOLDER   draw docs/figures (needs matplotlib and Inter)
  python scripts/draw_figure.py --check          compare the files with their receipt

The figure reads the stored percentiles, and from one run record the processor and the build,
which check_results.py requires to be the same in every record. So it holds nothing about the
times of single messages. --check needs the standard library only. It fails when the summary, this
script or a drawn file differs from what the receipt records.
"""

import argparse
import hashlib
import json
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SUMMARY = "results/ryzen-7800x3d-windows/summary.json"
RECORD = "results/ryzen-7800x3d-windows/open-100000-tsc-q1024-cpu8-12-r1.json"
FIGURES = "docs/figures"
RECEIPT = "latency.json"
OUTPUTS = ("latency-wide.png", "latency-wide.svg", "latency-narrow.png", "latency-narrow.svg")
PERCENTILES = ("p50", "p99", "p99.9")
# The panels in reading order, each with its title.
PANELS = (
    ("open-100000-tsc-q1024-cpu8-12", "100,000 messages a second"),
    ("open-600000-tsc-q1024-cpu8-12", "600,000 messages a second"),
    ("open-3000000-tsc-q1024-cpu8-12", "3,000,000 messages a second"),
    ("paced-1x-093000-093100-tsc-q1024-cpu8-12", "Recorded spacing, 09:30 to 09:31"),
    ("paced-100x-093000-103000-tsc-q1024-cpu8-12", "100 times faster, 09:30 to 10:30"),
    ("saturated-tsc-q1024-cpu8-12", "As fast as the queue takes them"),
)
# Inter 4.001, the static faces the figure is drawn with.
FONTS = {
    "Inter-Regular.ttf": "40d692fce188e4471e2b3cba937be967878f631ad3ebbbdcd587687c7ebe0c82",
    "Inter-SemiBold.ttf": "78a843fade9d4612a5567302fb595b56976eb5fcebf4fea5a5912d638bafcde3",
    "Inter-Bold.ttf": "288316099b1e0a47a4716d159098005eef7c0066921f34e3200393dbdb01947f",
}
# The Obscur tokens the figure uses.
CANVAS, TEXT, MUTED, DIVIDER, BORDER = "#000000", "#ffffff", "#cccccc", "#505050", "#999999"
DPI = 100
# Sizes in points at 100 dpi, and the layout in pixels.
EDITIONS = {
    "wide": {"width": 1800, "margin": 72, "columns": 2, "gap": 78, "plot": 420,
             "title": 40, "subtitle": 30, "panel": 32, "body": 30, "footer": 30},
    "narrow": {"width": 960, "margin": 48, "columns": 1, "gap": 0, "plot": 520,
               "title": 40, "subtitle": 33, "panel": 34, "body": 33, "footer": 33},
}
TITLE = "Latency of the AAPL replay on one PC"
SUBTITLE = "Each mark is one run. Circle: service time. Square: response time."
FOOTER = ("Messages of January 30, 2020, on an {cpu} under Windows 11 with other programs open, built "
          "with MSVC {compiler} at /O2. An empty timed block took {timer} ns at the median. Each bar "
          "is the 95 percent interval within a run, and most are smaller than their mark. Maximum not "
          "drawn.")
NO_RESPONSE = ("No schedule,", "so no response time")
LIMITS = (30.0, 30_000_000.0)
TICKS = ((100.0, "100 ns"), (1_000.0, "1 \u00b5s"), (10_000.0, "10 \u00b5s"), (100_000.0, "100 \u00b5s"),
         (1_000_000.0, "1 ms"), (10_000_000.0, "10 ms"))


class Disagreement(Exception):
    """The summary, the receipt or a drawn file does not agree with the others."""


def points(summary):
    """Every mark of the figure, taken from the summary as it stands."""
    wanted = {name for name, _ in PANELS}
    if set(summary["settings"]) != wanted:
        raise Disagreement("the summary does not hold the settings the figure draws")
    by_name = {run["run"]: run for run in summary["runs"]}
    marks = []
    for setting, _ in PANELS:
        runs = sorted(name for name in by_name if name.rsplit("-r", 1)[0] == setting)
        if len(runs) != summary["settings"][setting]["runs"]:
            raise Disagreement(f"the summary does not hold every run of {setting}")
        for index, name in enumerate(runs):
            for kind in ("service", "response"):
                if kind not in by_name[name]:
                    continue
                for percentile in PERCENTILES:
                    figure = by_name[name][kind][percentile]
                    low, value, high = figure["low_ns"], figure["ns"], figure["high_ns"]
                    if not LIMITS[0] <= low <= value <= high <= LIMITS[1]:
                        raise Disagreement(f"{name} {kind} {percentile} does not fit the axis")
                    marks.append((setting, kind, percentile, index, value, low, high))
    return marks


def footer(summary, record):
    """The footer, with the machine, the compiler, the flag and the cost of the timer."""
    block = summary["timer_ns"]["empty_block"]
    name, version = record["compiler"].split()
    if block["lowest"] != block["highest"] or name != "cl" or "/O2" not in record["build_flags"].split():
        raise Disagreement("the footer does not describe these runs")
    cpu = record["cpu"].removesuffix(" 8-Core Processor")
    return FOOTER.format(cpu=cpu, compiler=f"{version[:2]}.{version[2:4]}", timer=f"{block['lowest']:g}")


def digest(path):
    data = path.read_bytes()
    # A checkout may end the lines of a text file either way.
    if path.suffix != ".png":
        data = data.replace(b"\r\n", b"\n")
    return hashlib.sha256(data).hexdigest()


def receipt_of(root, versions):
    return {"source": {name: digest(root / name) for name in (SUMMARY, RECORD)},
            "renderer": {"scripts/draw_figure.py": digest(root / "scripts" / "draw_figure.py")},
            "fonts": FONTS, "versions": versions,
            "outputs": {name: digest(root / FIGURES / name) for name in OUTPUTS}}


def check(root):
    folder = root / FIGURES
    path = folder / RECEIPT
    if not path.exists():
        raise Disagreement(f"{path} is missing")
    stored = json.loads(path.read_text(encoding="utf-8"))
    for name in OUTPUTS:
        if not (folder / name).exists():
            raise Disagreement(f"{folder / name} is missing")
    expected = receipt_of(root, stored.get("versions"))
    for part, value in expected.items():
        if stored.get(part) != value:
            raise Disagreement(f"the {part} in {path} do not match the files, so draw the figure again")
    points(json.loads((root / SUMMARY).read_text(encoding="utf-8")))


def wrap(measure, text, limit):
    lines = [""]
    for word in text.split():
        longer = f"{lines[-1]} {word}".strip()
        if measure(longer) <= limit:
            lines[-1] = longer
        elif measure(word) <= limit:
            lines.append(word)
        else:
            raise Disagreement(f"{word!r} does not fit in {limit} pixels")
    return [line for line in lines if line]


def draw(marks, note, edition, fonts, targets):
    """Draw one edition and save it to the targets."""
    import matplotlib

    matplotlib.use("Agg")
    from matplotlib import pyplot
    from matplotlib.font_manager import FontProperties
    from matplotlib.textpath import TextPath

    style = EDITIONS[edition]
    width, margin, columns, gap = style["width"], style["margin"], style["columns"], style["gap"]
    faces = {face: FontProperties(fname=str(fonts / f"Inter-{face}.ttf")) for face in ("Regular", "SemiBold", "Bold")}

    def font(face, size):
        properties = faces[face].copy()
        properties.set_size(size)
        return properties

    def measure(face, size):
        return lambda text: TextPath((0, 0), text, prop=font(face, size)).get_extents().width * DPI / 72

    def line_height(size):
        return size * DPI / 72 * 1.3

    content = width - 2 * margin
    panel_width = (content - gap * (columns - 1)) / columns
    ticks_width = max(measure("Regular", style["body"])(label) for _, label in TICKS) + 16

    # The layout runs from the top down, and the canvas height follows from it.
    blocks, top = [], margin * 0.5

    def block(text, face, size, color, after):
        nonlocal top
        for line in wrap(measure(face, size), text, content):
            blocks.append((margin, top, line, face, size, color))
            top += line_height(size)
        top += after

    block(TITLE, "Bold", style["title"], TEXT, 8)
    block(SUBTITLE, "Regular", style["subtitle"], MUTED, 40)

    panels = []
    heading = line_height(style["panel"]) + 20
    below = line_height(style["body"]) + 36
    for start in range(0, len(PANELS), columns):
        for column, (setting, title) in enumerate(PANELS[start:start + columns]):
            left = margin + column * (panel_width + gap)
            if measure("SemiBold", style["panel"])(title) > panel_width:
                raise Disagreement(f"{title!r} does not fit its panel")
            blocks.append((left, top, title, "SemiBold", style["panel"], TEXT))
            panels.append((setting, left + ticks_width, top + heading, panel_width - ticks_width, style["plot"]))
        top += heading + style["plot"] + below
    block(note, "SemiBold", style["footer"], MUTED, 0)
    height = int(top + 49)

    pixels = 72 / DPI
    pyplot.rcParams.update({"svg.fonttype": "path", "svg.hashsalt": "replay-order-book", "figure.dpi": DPI,
                            "savefig.dpi": DPI})
    figure = pyplot.figure(figsize=(width / DPI, height / DPI), dpi=DPI, facecolor=CANVAS)
    for left, from_top, text, face, size, color in blocks:
        figure.text(left / width, 1 - from_top / height, text, fontproperties=font(face, size), color=color,
                    va="top", ha="left")

    for setting, left, from_top, plot_width, plot_height in panels:
        axes = figure.add_axes((left / width, 1 - (from_top + plot_height) / height, plot_width / width,
                                plot_height / height), facecolor=CANVAS)
        axes.set_yscale("log")
        axes.set_ylim(*LIMITS)
        axes.set_xlim(-0.5, len(PERCENTILES) - 0.5)
        axes.set_yticks([value for value, _ in TICKS], [label for _, label in TICKS])
        axes.set_xticks(range(len(PERCENTILES)), PERCENTILES)
        axes.minorticks_off()
        axes.tick_params(length=0, pad=8, colors=TEXT)
        for label in (*axes.get_xticklabels(), *axes.get_yticklabels()):
            label.set_fontproperties(font("Regular", style["body"]))
        axes.grid(axis="y", color=DIVIDER, linewidth=1 * pixels)
        axes.set_axisbelow(True)
        for side, spine in axes.spines.items():
            spine.set_visible(side in ("left", "bottom"))
            spine.set_color(BORDER)
            spine.set_linewidth(2 * pixels)
        kinds = set()
        for _, kind, percentile, run, value, low, high in (mark for mark in marks if mark[0] == setting):
            kinds.add(kind)
            centre = PERCENTILES.index(percentile) + (-0.2 if kind == "service" else 0.2)
            axes.errorbar(centre + (run - 2.5) * 0.05, value, yerr=[[value - low], [high - value]],
                          fmt="o" if kind == "service" else "s", markersize=11 * pixels,
                          markerfacecolor=CANVAS if kind == "service" else TEXT, markeredgecolor=TEXT,
                          markeredgewidth=2 * pixels, ecolor=TEXT, elinewidth=2 * pixels, capsize=5 * pixels,
                          capthick=2 * pixels)
        if "response" not in kinds:
            if max(map(measure("Regular", style["body"]), NO_RESPONSE)) > plot_width - 32:
                raise Disagreement(f"the note on {setting} does not fit its panel")
            axes.text(0.5, 0.93, "\n".join(NO_RESPONSE), transform=axes.transAxes, color=TEXT, ha="center",
                      va="top", linespacing=1.1, fontproperties=font("Regular", style["body"]))

    figure.canvas.draw()
    renderer = figure.canvas.get_renderer()
    for text in figure.findobj(matplotlib.text.Text):
        if text.get_visible() and text.get_text():
            box = text.get_window_extent(renderer)
            if box.x0 < 0 or box.y0 < 0 or box.x1 > width or box.y1 > height:
                raise Disagreement(f"{text.get_text()!r} leaves the {edition} canvas")
    for target in targets:
        metadata = {"Date": None, "Creator": None} if target.suffix == ".svg" else {"Software": None}
        figure.savefig(target, facecolor=CANVAS, metadata=metadata)
    pyplot.close(figure)


def write(root, fonts):
    import matplotlib

    for name, expected in FONTS.items():
        if hashlib.sha256((fonts / name).read_bytes()).hexdigest() != expected:
            raise Disagreement(f"{fonts / name} is not the expected face of Inter 4.001")
    summary = json.loads((root / SUMMARY).read_text(encoding="utf-8"))
    marks = points(summary)
    note = footer(summary, json.loads((root / RECORD).read_text(encoding="utf-8")))
    folder = root / FIGURES
    folder.mkdir(parents=True, exist_ok=True)
    for edition in EDITIONS:
        draw(marks, note, edition, fonts, [folder / f"latency-{edition}{end}" for end in (".png", ".svg")])
    receipt = receipt_of(root, {"matplotlib": matplotlib.__version__})
    (folder / RECEIPT).write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8", newline="\n")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--check", action="store_true")
    action.add_argument("--fonts", type=pathlib.Path, help="the folder with the three Inter faces")
    parser.add_argument("--root", type=pathlib.Path, default=ROOT)
    args = parser.parse_args(argv)
    try:
        if args.check:
            check(args.root)
        else:
            write(args.root, args.fonts)
    except Disagreement as problem:
        print(f"draw_figure: {problem}", file=sys.stderr)
        return 1
    print(f"{'checked' if args.check else 'drew'} {len(OUTPUTS)} figure files")
    return 0


if __name__ == "__main__":
    sys.exit(main())
