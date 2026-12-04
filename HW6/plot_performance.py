#!/usr/bin/env python3
"""Plot saved RAID benchmark results or explicitly run the benchmark.

Examples (run from HW6):
    python3 plot_performance.py
    python3 plot_performance.py --output-dir plots --format svg
    python3 plot_performance.py other_results.csv
    python3 plot_performance.py --resultsfile benchmark_results.csv
    python3 plot_performance.py --run
    python3 plot_performance.py --tables-only > results.md
    ./benchmark | python3 plot_performance.py -

Plotting requires matplotlib; --tables-only does not. By default, reads results.csv
from the current directory and prints Markdown comparison tables.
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
ACCESS_PATTERNS = ("random", "sequential")
OPERATION_TYPES = ("read", "write")
WORKLOADS = tuple(
    (f"{access}_{operation}", f"{access.capitalize()} {operation}")
    for access in ACCESS_PATTERNS
    for operation in OPERATION_TYPES
)
BLOCK_SIZES = (512, 1024, 4096)
VOLUMES_MIB = (25, 50, 100)
COLORS = ("#0072B2", "#E69F00", "#009E73", "#CC79A7")


@dataclass(frozen=True)
class Metric:
    column: str
    title: str
    unit: str
    direction: str = ""


METRICS = (
    Metric("total_io_seconds", "Total I/O time across repetitions", "Seconds", "Lower is better"),
    Metric("avg_run_seconds", "Average I/O time per run", "Seconds", "Lower is better"),
    Metric("avg_block_us", "Average time per request block", "Microseconds", "Lower is better"),
    Metric("throughput_avg_mib_per_s", "Average throughput", "Logical MiB / second", "Higher is better"),
)

Results = Dict[Tuple[str, str, int, int], Dict[str, float]]


def run_benchmark() -> str:
    """Build and run beside the sources, regardless of the caller's directory."""
    directory = Path(__file__).resolve().parent
    print("Building standalone RAID benchmark...", flush=True)
    subprocess.run(["make", "benchmark"], cwd=directory, check=True)
    print("Running RAID performance suite...", flush=True)
    completed = subprocess.run(
        [str(directory / "benchmark")],
        cwd=directory,
        stdout=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        check=True,
    )
    return completed.stdout


def read_results(lines: Iterable[str]) -> Results:
    """Ignore the console preamble and comments; validate the full benchmark matrix."""
    header = None
    results: Results = {}
    required = {"raid", "workload", "block_bytes", "volume_mib", "repetitions"} | {
        metric.column for metric in METRICS
    }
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
        try:
            block_bytes = int(row["block_bytes"])
            volume_mib = int(row["volume_mib"])
            repetitions = int(row["repetitions"])
        except ValueError as error:
            raise ValueError(
                f"Line {line_number}: block_bytes, volume_mib, and repetitions must be integers."
            ) from error
        if block_bytes not in BLOCK_SIZES or volume_mib not in VOLUMES_MIB:
            raise ValueError(
                f"Line {line_number}: unsupported benchmark size: {block_bytes} B, {volume_mib} MiB."
            )
        if repetitions <= 0:
            raise ValueError(f"Line {line_number}: repetitions must be positive.")
        key = (raid, workload, block_bytes, volume_mib)
        if key in results:
            raise ValueError(f"Line {line_number}: duplicate result for {key}.")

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
        f"{raid}/{workload}/{block_bytes} B/{volume_mib} MiB"
        for raid in RAID_LEVELS
        for workload, _ in WORKLOADS
        for block_bytes in BLOCK_SIZES
        for volume_mib in VOLUMES_MIB
        if (raid, workload, block_bytes, volume_mib) not in results
    ]
    if missing_cases:
        examples = ", ".join(missing_cases[:5])
        raise ValueError(f"Incomplete test output: {len(missing_cases)} missing cases ({examples}).")
    return results


def format_tables(results: Results) -> str:
    """Group RAID comparisons by access pattern, operation type, and block size."""
    lines = []
    for access in ACCESS_PATTERNS:
        lines.extend([f"### {access.capitalize()} workloads", ""])
        for operation in OPERATION_TYPES:
            workload = f"{access}_{operation}"
            lines.extend([f"#### {operation.capitalize()}", ""])
            for metric in METRICS:
                lines.extend([
                    f"##### {metric.title}",
                    "",
                    f"Unit: {metric.unit}. {metric.direction}. Values rounded to four significant figures.",
                    "",
                    "| Block size (B) | Transfer volume (MiB) | " + " | ".join(RAID_LEVELS) + " |",
                    "| --- | --- | " + " | ".join("---:" for _ in RAID_LEVELS) + " |",
                ])
                for block_bytes in BLOCK_SIZES:
                    for volume_mib in VOLUMES_MIB:
                        values = [
                            f"{results[(raid, workload, block_bytes, volume_mib)][metric.column]:#.4g}"
                            for raid in RAID_LEVELS
                        ]
                        lines.append(
                            f"| {block_bytes} | {volume_mib} | " + " | ".join(values) + " |"
                        )
                lines.append("")
    return "\n".join(lines)


def create_plots(results: Results, output_dir: Path, image_format: str) -> None:
    import matplotlib

    # Save files without requiring a desktop or opening windows.
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    output_dir.mkdir(parents=True, exist_ok=True)
    positions = list(range(len(WORKLOADS)))
    width = 0.8 / len(RAID_LEVELS)
    labels = [label.replace(" ", "\n") for _, label in WORKLOADS]

    for metric in METRICS:
        figure, axes = plt.subplots(
            len(BLOCK_SIZES), len(VOLUMES_MIB), figsize=(15, 10), sharex=True, sharey=False
        )
        try:
            for row, block_bytes in enumerate(BLOCK_SIZES):
                for column, volume_mib in enumerate(VOLUMES_MIB):
                    axis = axes[row, column]
                    for index, (raid, color) in enumerate(zip(RAID_LEVELS, COLORS)):
                        offset = (index - (len(RAID_LEVELS) - 1) / 2) * width
                        bars = axis.bar(
                            [position + offset for position in positions],
                            [
                                results[(raid, name, block_bytes, volume_mib)][metric.column]
                                for name, _ in WORKLOADS
                            ],
                            width=width,
                            label=raid,
                            color=color,
                            edgecolor="white",
                            linewidth=0.5,
                        )
                        axis.bar_label(
                            bars,
                            labels=[f"{bar.get_height():#.4g}" for bar in bars],
                            padding=3,
                            rotation=90,
                            fontsize=7,
                        )

                    axis.set_title(f"{block_bytes} B blocks · {volume_mib} MiB transferred")
                    axis.set_xticks(positions, labels)
                    maximum = max(
                        results[(raid, name, block_bytes, volume_mib)][metric.column]
                        for raid in RAID_LEVELS
                        for name, _ in WORKLOADS
                    )
                    # Leave room for value labels; keep all-zero categories visible.
                    axis.set_ylim(0, maximum * 1.4 if maximum > 0 else 1)
                    axis.set_axisbelow(True)
                    axis.grid(axis="y", alpha=0.25)
                    axis.spines["top"].set_visible(False)
                    axis.spines["right"].set_visible(False)
                    axis.ticklabel_format(axis="y", style="plain", useOffset=False)
                    if column == 0:
                        axis.set_ylabel(metric.unit)

            title = metric.title
            if metric.direction:
                title += f" — {metric.direction}"
            figure.suptitle(title)
            handles, level_labels = axes[0, 0].get_legend_handles_labels()
            figure.legend(
                handles, level_labels, loc="upper center", bbox_to_anchor=(0.5, 0.95),
                ncol=len(RAID_LEVELS),
            )
            figure.text(
                0.5,
                0.02,
                "RAID block size matches the benchmark request size. "
                "200 MiB runs make two passes over 100 MiB.",
                ha="center",
                fontsize=9,
                color="#555555",
            )
            figure.tight_layout(rect=(0, 0.05, 1, 0.90))
            figure.savefig(output_dir / f"{metric.column}.{image_format}", dpi=160)
        finally:
            plt.close(figure)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Plot RAID benchmark metrics by workload, block size, and transfer volume."
    )
    parser.add_argument(
        "input", nargs="?",
        help="Saved output or CSV (default: ./results.csv); use - for stdin.",
    )
    parser.add_argument(
        "--run", action="store_true", help="Build and run the benchmark instead of reading a file.",
    )
    parser.add_argument(
        "--resultsfile", "--resultfile", type=Path,
        help="Read and validate a .csv results file (default: ./results.csv).",
    )
    parser.add_argument(
        "--output-dir", type=Path, default=Path("raid_plots"), help="Destination (default: raid_plots)"
    )
    parser.add_argument("--format", choices=("png", "svg", "pdf"), default="png")
    parser.add_argument(
        "--tables-only", action="store_true",
        help="Print Markdown comparison tables without creating plots (no matplotlib required).",
    )
    args = parser.parse_args()
    if args.run and (args.input is not None or args.resultsfile is not None):
        parser.error("--run cannot be combined with an input file or stdin.")
    if args.resultsfile is not None:
        if args.input is not None:
            parser.error("--resultsfile cannot be combined with a positional input or stdin.")
        if args.resultsfile.suffix.lower() != ".csv":
            parser.error("--resultsfile requires a .csv file.")
        if not args.resultsfile.is_file():
            parser.error(f"Results file does not exist or is not a regular file: {args.resultsfile}")

    try:
        if args.run:
            results = read_results(run_benchmark().splitlines())
        elif args.input == "-":
            results = read_results(sys.stdin)
        else:
            input_path = args.resultsfile or Path(args.input if args.input is not None else "results.csv")
            with input_path.open(encoding="utf-8-sig") as source:
                results = read_results(source)
        print(format_tables(results))
        if not args.tables_only:
            create_plots(results, args.output_dir, args.format)
    except ImportError:
        parser.exit(1, "Plotting requires matplotlib. Install it with: python3 -m pip install matplotlib\n")
    except subprocess.CalledProcessError as error:
        parser.exit(1, f"Error: {error.cmd[0]} exited with status {error.returncode}; no plots generated.\n")
    except (OSError, UnicodeError, ValueError, csv.Error) as error:
        parser.exit(1, f"Error: {error}\n")

    if not args.tables_only:
        print(f"Saved {len(METRICS)} comparison plots to {args.output_dir.resolve()}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
