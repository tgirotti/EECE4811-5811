#!/usr/bin/env python3
"""Run the RAID performance suite and plot its stdout, or plot saved results.

Examples (run from HW6):
    python3 plot_performance.py
    python3 plot_performance.py --output-dir plots --format svg
    python3 plot_performance.py performance_output.txt
    ./main | python3 plot_performance.py -

Requires matplotlib. With no input, builds main with make and captures its stdout.
"""

import argparse
import csv
from dataclasses import dataclass
import math
from pathlib import Path
import subprocess
import sys
from typing import Dict, Iterable, Tuple


RAID_LEVELS = ("RAID0", "RAID1", "RAID4", "RAID5")
WORKLOADS = (
    ("mixed_25r_75w", "Mixed\n25% reads / 75% writes"),
    ("mixed_75r_25w", "Mixed\n75% reads / 25% writes"),
    ("sequential_50r_50w", "Sequential\n50% reads / 50% writes"),
    ("random_50r_50w", "Random\n50% reads / 50% writes"),
)
COLORS = ("#0072B2", "#E69F00", "#009E73", "#CC79A7")


@dataclass(frozen=True)
class Metric:
    column: str
    title: str
    unit: str
    direction: str = ""


METRICS = (
    Metric("reads", "Read operation count", "Operations"),
    Metric("writes", "Write operation count", "Operations"),
    Metric("elapsed_s", "Workload elapsed time", "Seconds", "Lower is better"),
    Metric("iops", "I/O throughput", "Logical operations / second", "Higher is better"),
    Metric("logical_mib_per_s", "Data throughput", "Logical MiB / second", "Higher is better"),
) + tuple(
    Metric(f"{prefix}_{stat}_us", f"{operation} latency: {label}", "Microseconds", "Lower is better")
    for prefix, operation in (
        ("latency", "Overall"),
        ("read", "Read"),
        ("write", "Write"),
    )
    for stat, label in (
        ("avg", "average"),
        ("p50", "50th percentile"),
        ("p95", "95th percentile"),
        ("p99", "99th percentile"),
        ("max", "maximum"),
    )
)

Results = Dict[Tuple[str, str], Dict[str, float]]


def run_benchmark() -> str:
    """Build and run beside the sources, regardless of the caller's directory."""
    directory = Path(__file__).resolve().parent
    print("Building RAID program...", flush=True)
    subprocess.run(["make", "main"], cwd=directory, check=True)
    print("Running correctness checks and performance suite...", flush=True)
    completed = subprocess.run(
        [str(directory / "main")],
        cwd=directory,
        stdout=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        check=True,
    )
    return completed.stdout


def read_results(lines: Iterable[str]) -> Results:
    """Ignore the console preamble and comments; validate all 16 result rows."""
    header = None
    results: Results = {}
    required = {"raid", "workload"} | {metric.column for metric in METRICS}
    workload_names = {name for name, _ in WORKLOADS}

    for line_number, line in enumerate(lines, start=1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("FAIL:"):
            raise ValueError(f"The test run reported a failure on line {line_number}: {line}")

        fields = [field.strip() for field in next(csv.reader([line]))]
        if fields[:2] == ["raid", "workload"]:
            if header is not None:
                raise ValueError("Multiple CSV headers found; supply output from one test run.")
            if len(fields) != len(set(fields)):
                raise ValueError("The CSV header contains duplicate column names.")
            missing = required - set(fields)
            if missing:
                raise ValueError("Missing CSV columns: " + ", ".join(sorted(missing)))
            header = fields
            continue

        if header is None:
            # Includes compiler/make messages and the existing correctness-test output.
            continue
        if len(fields) != len(header):
            raise ValueError(f"Line {line_number}: expected {len(header)} CSV fields.")

        row = dict(zip(header, fields))
        raid, workload = row["raid"], row["workload"]
        if raid not in RAID_LEVELS or workload not in workload_names:
            raise ValueError(f"Line {line_number}: unknown RAID/workload: {raid}, {workload}")
        key = (raid, workload)
        if key in results:
            raise ValueError(f"Line {line_number}: duplicate result for {raid}, {workload}.")

        values = {}
        for metric in METRICS:
            try:
                value = float(row[metric.column])
            except ValueError as error:
                raise ValueError(
                    f"Line {line_number}: {metric.column} must be numeric."
                ) from error
            if not math.isfinite(value) or value < 0:
                raise ValueError(
                    f"Line {line_number}: {metric.column} must be finite and nonnegative."
                )
            values[metric.column] = value
        results[key] = values

    if header is None:
        raise ValueError("No performance CSV header found in the input.")
    missing_cases = [
        f"{raid}/{workload}"
        for raid in RAID_LEVELS
        for workload, _ in WORKLOADS
        if (raid, workload) not in results
    ]
    if missing_cases:
        raise ValueError("Incomplete test output; missing cases: " + ", ".join(missing_cases))
    return results


def create_plots(results: Results, output_dir: Path, image_format: str) -> None:
    import matplotlib

    # Save files without requiring a desktop or opening windows.
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    from matplotlib.ticker import MaxNLocator

    output_dir.mkdir(parents=True, exist_ok=True)
    positions = list(range(len(WORKLOADS)))
    width = 0.8 / len(RAID_LEVELS)

    for metric in METRICS:
        figure, axis = plt.subplots(figsize=(12, 6))
        try:
            for index, (raid, color) in enumerate(zip(RAID_LEVELS, COLORS)):
                offset = (index - (len(RAID_LEVELS) - 1) / 2) * width
                axis.bar(
                    [position + offset for position in positions],
                    [results[(raid, name)][metric.column] for name, _ in WORKLOADS],
                    width=width,
                    label=raid,
                    color=color,
                    edgecolor="white",
                    linewidth=0.5,
                )

            title = metric.title
            if metric.direction:
                title += f" — {metric.direction}"
            axis.set_title(title, pad=16)
            axis.set_ylabel(metric.unit)
            axis.set_xlabel("Workload", labelpad=12)
            axis.set_xticks(positions)
            axis.set_xticklabels([label for _, label in WORKLOADS])
            axis.set_ylim(bottom=0)
            axis.set_axisbelow(True)
            axis.grid(axis="y", alpha=0.25)
            axis.spines["top"].set_visible(False)
            axis.spines["right"].set_visible(False)
            axis.legend(title="RAID level", ncol=len(RAID_LEVELS))
            axis.ticklabel_format(axis="y", style="sci", scilimits=(-3, 4), useOffset=False)
            if metric.column in ("reads", "writes"):
                axis.yaxis.set_major_locator(MaxNLocator(integer=True))
            figure.text(
                0.5,
                0.02,
                "Single-threaded buffered API I/O; warm cache; writes do not measure durability.",
                ha="center",
                fontsize=9,
                color="#555555",
            )
            figure.tight_layout(rect=(0, 0.06, 1, 1))
            figure.savefig(output_dir / f"{metric.column}.{image_format}", dpi=160)
        finally:
            plt.close(figure)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Run the RAID program and compare levels with one plot per statistic."
    )
    parser.add_argument(
        "input", nargs="?",
        help="Saved output or CSV; - for stdin. Omit to build and run the program.",
    )
    parser.add_argument(
        "--output-dir", type=Path, default=Path("raid_plots"), help="Destination (default: raid_plots)"
    )
    parser.add_argument("--format", choices=("png", "svg", "pdf"), default="png")
    args = parser.parse_args()

    try:
        if args.input is None:
            results = read_results(run_benchmark().splitlines())
        elif args.input == "-":
            results = read_results(sys.stdin)
        else:
            with Path(args.input).open(encoding="utf-8-sig") as source:
                results = read_results(source)
        create_plots(results, args.output_dir, args.format)
    except ImportError:
        parser.exit(1, "Plotting requires matplotlib. Install it with: python3 -m pip install matplotlib\n")
    except subprocess.CalledProcessError as error:
        parser.exit(1, f"Error: {error.cmd[0]} exited with status {error.returncode}; no plots generated.\n")
    except (OSError, UnicodeError, ValueError, csv.Error) as error:
        parser.exit(1, f"Error: {error}\n")

    print(f"Saved {len(METRICS)} comparison plots to {args.output_dir.resolve()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
