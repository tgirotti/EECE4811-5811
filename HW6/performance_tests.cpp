#include "performance_tests.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <exception>
#include <filesystem>
#include <iomanip>
#include <numeric>
#include <ostream>
#include <random>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

#include "raid.hpp"

namespace {

using Clock = std::chrono::steady_clock;

struct Workload {
    const char* name;
    std::size_t readPercent;
    bool sequential;
};

struct Operation {
    std::uint64_t block;
    bool read;
    char value;
};

struct LatencySummary {
    double average;
    double p50;
    double p95;
    double p99;
    double maximum;
};

// Each repetition owns fresh disk files. Never truncate the existing correctness-test files.
class TemporaryDisks {
 public:
    TemporaryDisks() {
        const auto base = std::filesystem::temp_directory_path();
        std::random_device random;
        for (unsigned int attempt = 0; attempt < 100; ++attempt) {
            const auto candidate = base / ("hw6-raid-performance-" + std::to_string(random()));
            if (std::filesystem::create_directory(candidate)) {
                m_directory = candidate;
                return;
            }
        }
        throw std::runtime_error{"Could not create a unique performance-test directory"};
    }

    TemporaryDisks(const TemporaryDisks&) = delete;
    TemporaryDisks& operator=(const TemporaryDisks&) = delete;

    ~TemporaryDisks() {
        std::error_code ignored;
        std::filesystem::remove_all(m_directory, ignored);
    }

    std::vector<std::string> filenames() const {
        std::vector<std::string> files;
        files.reserve(NUM_DISKS);
        for (std::size_t disk = 0; disk < NUM_DISKS; ++disk) {
            files.push_back((m_directory / ("disk-" + std::to_string(disk) + ".dat")).string());
        }
        return files;
    }

 private:
    std::filesystem::path m_directory;
};

std::vector<Operation> makeOperations(const Workload& workload,
                                    const PerformanceTestConfig& config,
                                    std::uint32_t seed) {
    std::mt19937 random{seed};
    std::uniform_int_distribution<std::uint64_t> blockDistribution{
        0, static_cast<std::uint64_t>(config.workingSetBlocks - 1)};
    const auto readCount = (config.operationsPerTest / 100) * workload.readPercent;
    std::vector<Operation> operations;
    operations.reserve(config.operationsPerTest);
    for (std::size_t i = 0; i < config.operationsPerTest; ++i) {
        // The sequential case alternates reads/writes while advancing one LBA at a time.
        operations.push_back({0, workload.sequential ? i % 2 == 0 : i < readCount,
                              static_cast<char>('A' + i % 26)});
    }
    if (!workload.sequential) {
        // Shuffle a fixed number of reads/writes instead of approximating the requested ratio.
        std::shuffle(operations.begin(), operations.end(), random);
    }
    for (std::size_t i = 0; i < operations.size(); ++i) {
        operations[i].block = workload.sequential
                                  ? static_cast<std::uint64_t>(i % config.workingSetBlocks)
                                  : blockDistribution(random);
    }
    return operations;
}

LatencySummary summarize(std::vector<double> samples) {
    if (samples.empty()) {
        throw std::logic_error{"A performance workload must contain both reads and writes"};
    }
    std::sort(samples.begin(), samples.end());
    // Nearest-rank percentiles, with ranks numbered from one.
    const auto percentile = [&](std::size_t percent) {
        const auto rank = (samples.size() / 100) * percent +
                          ((samples.size() % 100) * percent + 99) / 100;
        return samples[rank - 1];
    };
    return {std::accumulate(samples.begin(), samples.end(), 0.0) /
                static_cast<double>(samples.size()),
            percentile(50), percentile(95), percentile(99), samples.back()};
}

void printLatency(std::ostream& output, const LatencySummary& summary) {
    output << ',' << summary.average << ',' << summary.p50 << ',' << summary.p95 << ','
           << summary.p99 << ',' << summary.maximum;
}

void runCase(std::ostream& output, RaidLevel level, const Workload& workload,
             const PerformanceTestConfig& config, const std::vector<Operation>& operations) {
    std::vector<double> readLatencies;
    std::vector<double> writeLatencies;
    if (config.repetitions > readLatencies.max_size() / operations.size()) {
        throw std::length_error{"Too many performance-test samples"};
    }
    const auto sampleCount = operations.size() * config.repetitions;
    readLatencies.reserve(sampleCount);
    writeLatencies.reserve(sampleCount);
    std::uint64_t readChecksum = 0;
    double seconds = 0.0;

    for (std::size_t repetition = 0; repetition < config.repetitions; ++repetition) {
        TemporaryDisks files;
        // Construct after files so all streams close before the temporary directory is removed.
        RaidArray raid{level, files.filenames()};
        std::vector<char> expected(config.workingSetBlocks);
        for (std::size_t block = 0; block < expected.size(); ++block) {
            expected[block] = static_cast<char>('0' + block % 10);
            raid.write(static_cast<std::uint64_t>(block), expected[block]);
        }
        // Untimed read pass ensures every logical block exists and warms the read path.
        for (std::size_t block = 0; block < expected.size(); ++block) {
            const auto data = raid.read(static_cast<std::uint64_t>(block));
            if (!std::all_of(data.begin(), data.end(),
                             [&](char value) { return value == expected[block]; })) {
                throw std::runtime_error{"Performance-test initialization mismatch"};
            }
        }

        const auto start = Clock::now();
        for (const auto& operation : operations) {
            if (operation.read) {
                const auto operationStart = Clock::now();
                const auto data = raid.read(operation.block);
                const auto operationEnd = Clock::now();
                readLatencies.push_back(
                    std::chrono::duration<double, std::micro>(operationEnd - operationStart).count());
                // Sample validation/checksum happens outside the individual operation timer.
                const auto value = expected[static_cast<std::size_t>(operation.block)];
                if (data.front() != value || data.back() != value) {
                    throw std::runtime_error{"Performance-test read mismatch"};
                }
                readChecksum += static_cast<unsigned char>(data.front());
            } else {
                const auto operationStart = Clock::now();
                raid.write(operation.block, operation.value);
                const auto operationEnd = Clock::now();
                writeLatencies.push_back(
                    std::chrono::duration<double, std::micro>(operationEnd - operationStart).count());
                expected[static_cast<std::size_t>(operation.block)] = operation.value;
            }
        }
        const double runSeconds = std::chrono::duration<double>(Clock::now() - start).count();
        if (runSeconds <= 0.0) {
            throw std::runtime_error{"Performance-test duration was below clock resolution"};
        }
        seconds += runSeconds;

        // Validate every byte of the final logical data without including this pass in the metrics.
        for (std::size_t block = 0; block < expected.size(); ++block) {
            const auto data = raid.read(static_cast<std::uint64_t>(block));
            if (!std::all_of(data.begin(), data.end(),
                             [&](char value) { return value == expected[block]; })) {
                throw std::runtime_error{"Performance-test final data mismatch"};
            }
        }
    }

    std::vector<double> allLatencies = readLatencies;
    allLatencies.insert(allLatencies.end(), writeLatencies.begin(), writeLatencies.end());
    const double count = static_cast<double>(allLatencies.size());
    constexpr double bytesPerMiB = 1024.0 * 1024.0;
    output << "RAID" << static_cast<int>(level) << ',' << workload.name << ','
           << readLatencies.size() << ',' << writeLatencies.size() << ',' << seconds << ','
           << count / seconds << ',' << count * static_cast<double>(BLOCK_SIZE) / bytesPerMiB / seconds;
    printLatency(output, summarize(allLatencies));
    printLatency(output, summarize(readLatencies));
    printLatency(output, summarize(writeLatencies));
    output << ',' << readChecksum << '\n';
}

}  // namespace

void runPerformanceTests(std::ostream& output, const PerformanceTestConfig& config) {
    if (config.workingSetBlocks == 0 || config.workingSetBlocks > DISK_SIZE / BLOCK_SIZE) {
        throw std::invalid_argument{"workingSetBlocks must fit within RAID1's logical capacity"};
    }
    if (config.operationsPerTest == 0 || config.operationsPerTest % 100 != 0) {
        throw std::invalid_argument{"operationsPerTest must be a positive multiple of 100"};
    }
    if (config.repetitions == 0) {
        throw std::invalid_argument{"repetitions must be positive"};
    }

    constexpr std::array levels{RaidLevel::RAID0, RaidLevel::RAID1, RaidLevel::RAID4,
                                RaidLevel::RAID5};
    constexpr std::array workloads{Workload{"mixed_25r_75w", 25, false},
                                   Workload{"mixed_75r_25w", 75, false},
                                   Workload{"sequential_50r_50w", 50, true},
                                   Workload{"random_50r_50w", 50, false}};
    // Generate once so every RAID level receives exactly the same trace per workload.
    std::array<std::vector<Operation>, workloads.size()> traces;
    for (std::size_t i = 0; i < workloads.size(); ++i) {
        traces[i] = makeOperations(workloads[i], config, config.seed + static_cast<std::uint32_t>(i));
    }

    const auto originalFlags = output.flags();
    const auto originalPrecision = output.precision();
    output << std::fixed << std::setprecision(6)
           << "\n# RAID performance: " << config.repetitions << " repetitions/case, "
           << config.operationsPerTest << " operations/repetition, "
           << config.workingSetBlocks << " logical blocks, " << BLOCK_SIZE << " bytes/block, seed="
           << config.seed << '\n'
           << "# Single-threaded buffered API I/O; warm cache; no fsync/durability measurement.\n"
           << "# Counts, elapsed time, and checksum are totals; latency samples are pooled "
              "across repetitions.\n"
           << "# Setup, warm-up, final validation, and cleanup excluded; throughput includes "
              "timing and lightweight validation overhead.\n"
           << "raid,workload,reads,writes,elapsed_s,iops,logical_mib_per_s,"
              "latency_avg_us,latency_p50_us,latency_p95_us,latency_p99_us,latency_max_us,"
              "read_avg_us,read_p50_us,read_p95_us,read_p99_us,read_max_us,"
              "write_avg_us,write_p50_us,write_p95_us,write_p99_us,write_max_us,read_checksum\n";
    try {
        for (const auto level : levels) {
            for (std::size_t i = 0; i < workloads.size(); ++i) {
                try {
                    runCase(output, level, workloads[i], config, traces[i]);
                } catch (const std::exception& error) {
                    throw std::runtime_error{"RAID" + std::to_string(static_cast<int>(level)) +
                                             " " + workloads[i].name + ": " + error.what()};
                }
            }
        }
    } catch (...) {
        output.flags(originalFlags);
        output.precision(originalPrecision);
        throw;
    }
    output.flags(originalFlags);
    output.precision(originalPrecision);
}
