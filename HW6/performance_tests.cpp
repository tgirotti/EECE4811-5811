#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "raid.hpp"

namespace {

constexpr std::size_t MIB = 1024 * 1024;
constexpr std::uint32_t REPETITIONS = 3;
using Clock = std::chrono::steady_clock;

enum class Workload {
    RandomRead,
    RandomWrite,
    SequentialRead,
    SequentialWrite,
};

std::string_view workload_name(Workload workload) {
    switch (workload) {
        case Workload::RandomRead:
            return "random_read";
        case Workload::RandomWrite:
            return "random_write";
        case Workload::SequentialRead:
            return "sequential_read";
        case Workload::SequentialWrite:
            return "sequential_write";
    }
    throw std::logic_error{"Unknown workload"};
}

class BenchmarkDisks {
 public:
    BenchmarkDisks()
        : directory_{(std::filesystem::temp_directory_path() / "raid-bench-XXXXXX").string()} {
        if (::mkdtemp(directory_.data()) == nullptr) {
            throw std::system_error{errno, std::generic_category(),
                                    "Cannot create benchmark directory"};
        }
    }

    BenchmarkDisks(const BenchmarkDisks&) = delete;
    BenchmarkDisks& operator=(const BenchmarkDisks&) = delete;

    ~BenchmarkDisks() {
        std::error_code error;
        std::filesystem::remove_all(directory_, error);
    }

    std::vector<std::string> filenames() const {
        std::vector<std::string> names;
        for (std::size_t disk = 0; disk < NUM_DISKS; ++disk) {
            names.push_back(
                (std::filesystem::path{directory_} / ("disk-" + std::to_string(disk))).string());
        }
        return names;
    }

 private:
    std::string directory_;
};

// Pre-allocate space for each disk (zeros) so we aren't extending file as we write
// since RaidArray will truncate disk file when opened
void size_disks(const std::vector<std::string>& filenames) {
    static constexpr std::array<char, MIB> zeros{};
    for (const auto& filename : filenames) {
        // RaidArray creates and truncates the files before we size them.
        std::fstream disk{filename, std::ios::binary | std::ios::in | std::ios::out};
        for (std::size_t written = 0; written < DISK_SIZE;) {
            const auto count =
                std::min(zeros.size(), DISK_SIZE - written);  // Write in 1 MiB increments
            if (!disk.write(zeros.data(), static_cast<std::streamsize>(count))) {
                throw std::runtime_error{"Cannot initialize " + filename};
            }
            written += count;
        }
        disk.close();
        if (!disk) {
            throw std::runtime_error{"Cannot finish initializing " + filename};
        }
    }
}

// Create data payloads to write to RAID array
// Payload consists of '~' characters and a number at the boundaries of blocks
std::vector<char> make_payloads(std::size_t bytes, std::size_t block_bytes) {
    std::vector<char> data(bytes, '~');
    for (std::size_t offset = 0; offset < bytes; offset += block_bytes) {
        // Write the request number as text, e.g. "1~~~", "2~~~", "3~~~".
        // Unique numbers let verification detect a missed overwrite.
        const std::size_t request_number = offset / block_bytes + 1;
        const std::string marker = std::to_string(request_number);
        for (std::size_t i = 0; i < marker.size(); ++i) {
            data[offset + i] = marker[i];
        }
    }
    return data;
}

// Generate the request-block indices to access
// request_count: total number of requests in the trace.
// working_blocks: number of request-sized blocks in the working set; repeat after each pass.
// random: shuffle each pass when true; otherwise access blocks in ascending order.
// repetition: benchmark repetition index, added to the seed for a reproducible trace.
std::vector<std::size_t> make_block_access_list(std::size_t request_count,
                                                std::size_t working_blocks, bool random,
                                                std::uint32_t repetition) {
    std::vector<std::size_t> block_list(request_count);
    std::mt19937 generator{2026U + repetition};
    for (std::size_t first = 0; first < request_count; first += working_blocks) {
        //
        auto pass =
            std::span{block_list}.subspan(first, std::min(working_blocks, request_count - first));
        std::iota(pass.begin(), pass.end(),
                  std::size_t{0});  // Fill with sequential blocks to access
        if (random) {
            std::ranges::shuffle(pass, generator);
        }
    }
    return block_list;
}

double measure_reads(RaidArray& raid, std::size_t block_bytes, std::size_t working_bytes,
                     const std::vector<std::size_t>& block_list) {
    const auto expected = make_payloads(working_bytes, block_bytes);
    const std::span expected_view{expected};  // Convert the payload to a span
    // Write to disk first before measuring reads
    for (std::size_t offset = 0; offset < working_bytes; offset += block_bytes) {
        // RAID writes need a block number and one block of payload data expressed as bytes.
        const auto block_number = offset / block_bytes;
        const auto block_payload = expected_view.subspan(offset, block_bytes);
        const auto payload_bytes = std::as_bytes(block_payload);
        raid.write(block_number, payload_bytes);
    }
    std::vector<char> results(block_list.size() * block_bytes);

    const auto start = Clock::now();
    for (std::size_t i = 0; i < block_list.size(); ++i) {
        // Read the requested block and save it in request order for later verification.
        const auto block_number = block_list[i];
        const auto block = raid.read(block_number);
        const auto result_offset = i * block_bytes;
        auto* result_destination = results.data() + result_offset;
        std::ranges::copy(block, result_destination);
    }
    const std::chrono::duration<double> elapsed = Clock::now() - start;

    for (std::size_t i = 0; i < block_list.size(); ++i) {
        // Match each saved read with the expected payload for its requested block.
        const auto block_number = block_list[i];
        const auto result_offset = i * block_bytes;
        const auto expected_offset = block_number * block_bytes;
        const auto* actual_payload = results.data() + result_offset;
        const auto* expected_payload = expected.data() + expected_offset;
        const bool payloads_match = std::memcmp(actual_payload, expected_payload, block_bytes) == 0;
        if (!payloads_match) {
            throw std::runtime_error{"Read mismatch at logical request block " +
                                     std::to_string(block_number)};
        }
    }
    return elapsed.count();
}

double measure_writes(RaidArray& raid, std::size_t block_bytes, std::size_t working_bytes,
                      const std::vector<std::size_t>& block_list) {
    const auto payloads = make_payloads(block_list.size() * block_bytes, block_bytes);
    const std::span payload_view{
        payloads};  // Need to convert to span to get bytes to write to array

    const auto start = Clock::now();
    for (std::size_t i = 0; i < block_list.size(); ++i) {
        raid.write(block_list[i],
                   std::as_bytes(payload_view.subspan(i * block_bytes, block_bytes)));
    }
    const std::chrono::duration<double> elapsed = Clock::now() - start;

    std::vector<std::size_t> last_write(working_bytes / block_bytes);
    for (std::size_t i = 0; i < block_list.size(); ++i) {
        last_write[block_list[i]] = i;
    }
    for (std::size_t address = 0; address < last_write.size(); ++address) {
        const auto actual = raid.read(address);
        const auto expected = payloads.data() + last_write[address] * block_bytes;
        if (std::memcmp(actual.data(), expected, block_bytes) != 0) {
            throw std::runtime_error{"Write mismatch at logical request block " +
                                     std::to_string(address)};
        }
    }
    return elapsed.count();
}

void run_test(RaidLevel level, Workload workload, std::size_t block_bytes, std::size_t volume_mib) {
    const bool random = workload == Workload::RandomRead || workload == Workload::RandomWrite;
    const bool read = workload == Workload::RandomRead || workload == Workload::SequentialRead;
    const auto volume_bytes = volume_mib * MIB;

    // Underlying disks are still 100MiB, we just want to limit ourselves to a subset of that for testing
    const auto working_bytes = std::min(volume_bytes, DISK_SIZE);  // Clamp volume size to disk size
    const auto request_count = volume_bytes / block_bytes;
    double total_seconds = 0.0;
    double total_throughput = 0.0;

    for (std::uint32_t repetition = 0; repetition < REPETITIONS; ++repetition) {
        const auto block_list =
            make_block_access_list(request_count, working_bytes / block_bytes, random, repetition);
        const BenchmarkDisks disks;
        const auto filenames = disks.filenames();
        RaidArray raid{level, filenames, block_bytes};
        size_disks(filenames);
        const auto seconds = read ? measure_reads(raid, block_bytes, working_bytes, block_list)
                                  : measure_writes(raid, block_bytes, working_bytes, block_list);
        total_seconds += seconds;
        total_throughput += static_cast<double>(volume_mib) / seconds;
    }

    const auto avg_seconds = total_seconds / REPETITIONS;
    std::cout << "RAID" << static_cast<int>(level) << ',' << workload_name(workload) << ','
              << block_bytes << ',' << volume_mib << ',' << REPETITIONS << ',' << total_seconds
              << ',' << avg_seconds << ','
              << avg_seconds * 1'000'000.0 / static_cast<double>(request_count) << ','
              << total_throughput / REPETITIONS << '\n';
}

}  // namespace

int main() {
    constexpr std::array levels{RaidLevel::RAID0, RaidLevel::RAID1, RaidLevel::RAID4,
                                RaidLevel::RAID5};
    constexpr std::array workloads{Workload::RandomRead, Workload::RandomWrite,
                                   Workload::SequentialRead, Workload::SequentialWrite};
    constexpr std::array<std::size_t, 3> block_sizes{512, 1024, 4096};
    constexpr std::array<std::size_t, 3> volumes_mib{25, 50, 100}; // How many MiB to test with
    std::cout
        << std::fixed << std::setprecision(6)
        << "raid,workload,block_bytes,volume_mib,repetitions,total_io_seconds,avg_run_seconds,"
           "avg_block_us,throughput_avg_mib_per_s\n";

    // Run test scenarios
    try {
        for (const auto level : levels) {
            for (const auto workload : workloads) {
                for (const auto block_bytes : block_sizes) {
                    for (const auto volume_mib : volumes_mib) {
                        run_test(level, workload, block_bytes, volume_mib);
                    }
                }
            }
        }
    } catch (const std::exception& error) {
        std::cerr << "Benchmark failed: " << error.what() << '\n';
        return 1;
    }
}
