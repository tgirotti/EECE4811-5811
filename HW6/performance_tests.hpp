#pragma once

#include <cstddef>
#include <cstdint>
#include <iosfwd>

struct PerformanceTestConfig {
    // All levels use the same logical working set, within RAID1's capacity.
    std::size_t workingSetBlocks = 1024;
    std::size_t operationsPerTest = 1024;
    std::uint32_t seed = 2026;
    // Repeat each RAID/workload pair with fresh disks and aggregate its results.
    std::size_t repetitions = 100;
};

// Runs four workloads for each of RAID0, RAID1, RAID4, and RAID5, repeated per config.
// Throws on I/O errors, invalid configuration, or a data mismatch.
void runPerformanceTests(std::ostream& output, const PerformanceTestConfig& config = {});
