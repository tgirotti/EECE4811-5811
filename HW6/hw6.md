# HW6

`main()` runs the existing correctness checks, followed by `runPerformanceTests()` from
`performance_tests.cpp`. The suite contains 16 cases: four workloads for each of RAID 0, 1, 4,
and 5. Each case runs 100 times by default (1,600 workload runs total) and produces one
aggregated CSV row.

| Workload | Reads / writes | Logical block access |
| --- | --- | --- |
| Write-heavy mixed | 25% / 75% | Uniform random |
| Read-heavy mixed | 75% / 25% | Uniform random |
| Sequential | 50% / 50% | Alternating reads/writes, ascending LBAs with wraparound |
| Random | 50% / 50% | Shuffled operations, uniform random LBAs with replacement |

Each repetition defaults to 10,000 operations on a 4,096-block (16 MiB) logical working set. The
read/write counts are exact. Traces use a fixed seed and are reused across RAID levels for
comparison. Change `PerformanceTestConfig` in `performance_tests.hpp`, or pass a configuration
as the second argument to `runPerformanceTests()`, to adjust the workload size, seed, or
`repetitions`. Operation counts must be positive multiples of 100; repetitions must be positive;
the working set must fit RAID1's capacity. Each repetition replays the same trace.

Each repetition uses fresh temporary disk files, initializes its working set, and performs an untimed
read warm-up. Files are closed and removed afterward. Existing `test*.dat` and `raid5-test*.dat`
files are not used by the performance suite.

CSV output reports the operation counts, elapsed seconds, IOPS, logical MiB/s, and average,
p50, p95, p99, and maximum latency in microseconds for all operations and separately for reads
and writes. Counts, elapsed seconds, and checksums are summed across repetitions. Latency
statistics use pooled operation samples, with nearest-rank percentiles; throughput divides total
operations or bytes by total timed seconds. Throughput counts logical 4 KiB requests;
mirroring and parity traffic are internal costs, not additional logical bytes transferred.

Timing uses `std::chrono::steady_clock`. Per-operation latency measures the public RAID API
call, including allocation and block filling performed by that API. Overall throughput includes
the loop's timing, sample collection, and lightweight read validation. Setup, warm-up, full
final-data verification, output, and cleanup are outside the timed region. These are
single-threaded, buffered file-I/O measurements with a warmed working set; writes do not use
`fsync`, so results measure API completion rather than durable physical-disk completion.

To run the program and plot the results directly, install Matplotlib and run `plot_performance.py`.
For example, from `HW6`:

```sh
python3 -m pip install matplotlib
python3 plot_performance.py --output-dir raid_plots
```

With no input argument, the script runs `make main` in the `HW6` directory, launches the program,
captures its stdout, and plots the results. Build and program failures stop plotting, and stderr
remains visible. The program also runs its correctness checks and creates their disk files in `HW6`.

To plot an earlier run, pass a saved output file: `python3 plot_performance.py performance_output.txt`.
The script accepts the full console output (including correctness-test messages and comments)
or just the performance CSV. Use `-` as the input to read from standard input. File and stdin modes
skip building and running the program.

It saves 20 separate plots: read/write counts, elapsed time, IOPS, logical MiB/s, and all 15
overall/read/write latency statistics. Each chart groups bars by workload and uses consistent
colors for RAID 0, 1, 4, and 5. The integrity checksum is not a performance statistic and is
not plotted. Charts use a linear scale starting at zero and display the measurement units.
PNG is the default; use `--format svg` or `--format pdf` for vector output.

Provide one complete suite per input file. Missing cases, duplicate results, invalid values,
and reported test failures produce an error instead of generating an incomplete comparison.

