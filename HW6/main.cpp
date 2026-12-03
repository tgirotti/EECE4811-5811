// OS HW6

#include <array>
#include <cstddef>
#include <exception>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "performance_tests.hpp"
#include "raid.hpp"

int main() {
    const auto require = [](bool passed, const char* message) {
        if (!passed) {
            throw std::runtime_error{message};
        }
    };
    const auto requireOutOfRange = [](auto operation, const char* message) {
        try {
            operation();
        } catch (const std::out_of_range&) {
            return;
        }
        throw std::runtime_error{message};
    };

    try {
        std::vector<std::string> filenames;
        for (std::size_t i = 0; i < NUM_DISKS; ++i) {
            filenames.push_back("test" + std::to_string(i) + ".dat");
        }

        RaidArray raid{RaidLevel::RAID0, filenames};

        raid.write(0, 'A');
        raid.write(1, 'B');
        raid.write(NUM_DISKS, 'C');

        require(raid.read(0) == std::vector<char>(BLOCK_SIZE, 'A'), "Read back block 0");
        require(raid.read(1) == std::vector<char>(BLOCK_SIZE, 'B'), "Read back block 1");
        require(raid.read(NUM_DISKS) == std::vector<char>(BLOCK_SIZE, 'C'),
                "Read back the first block of the second stripe");

        raid.write(0, 'D');
        require(raid.read(0) == std::vector<char>(BLOCK_SIZE, 'D'), "Overwrite block 0");
        require(raid.read(NUM_DISKS) == std::vector<char>(BLOCK_SIZE, 'C'),
                "Overwriting block 0 leaves the next block on that disk intact");

        std::array<std::byte, BLOCK_SIZE> data{};
        data.back() = std::byte{0x7f};
        raid.write(NUM_DISKS + 1, data);

        std::vector<char> expected(BLOCK_SIZE, '\0');
        expected.back() = '\x7f';
        require(raid.read(NUM_DISKS + 1) == expected, "The span overload preserves zero bytes");

        constexpr auto firstInvalidRawLba = (DISK_SIZE / BLOCK_SIZE) * NUM_DISKS;
        constexpr auto lastRawLba = firstInvalidRawLba - 1;
        raid.write(lastRawLba, 'Z');
        require(raid.read(lastRawLba) == std::vector<char>(BLOCK_SIZE, 'Z'),
            "The last block fits exactly within the disk capacity");
        requireOutOfRange([&] { raid.write(firstInvalidRawLba, 'X'); },
                  "Reject logical write beyond capacity");
        requireOutOfRange([&] { raid.read(firstInvalidRawLba); },
                  "Reject logical read beyond capacity");
        requireOutOfRange([&] { raid.writeRaw(firstInvalidRawLba, 'X'); },
                  "Reject raw write beyond capacity");
        requireOutOfRange([&] { raid.readRaw(firstInvalidRawLba); },
                  "Reject raw read beyond capacity");

        std::cout << "All RAID0 tests passed.\n";

        std::vector<std::string> raid5Filenames;
        for (const auto& filename : filenames) {
            raid5Filenames.push_back("raid5-" + filename);
        }

        {
            RaidArray raid5{RaidLevel::RAID5, raid5Filenames};
            constexpr auto firstInvalidRaid5Lba = (DISK_SIZE / BLOCK_SIZE) * (NUM_DISKS - 1);
            requireOutOfRange([&] { raid5.write(firstInvalidRaid5Lba, 'X'); },
                              "Reject RAID5 write beyond data capacity");
            requireOutOfRange([&] { raid5.read(firstInvalidRaid5Lba); },
                              "Reject RAID5 read beyond data capacity");

            raid5.writeRaw(4, 'P');   // Stripe 0 parity: disk 4.
            raid5.writeRaw(5, 'A');   // Stripe 1 data: disk 0.
            raid5.writeRaw(11, 'B');  // Stripe 2 data: disk 1.
            raid5.writeRaw(12, 'Q');  // Stripe 2 parity: disk 2.

            require(raid5.readRaw(4) == std::vector<char>(BLOCK_SIZE, 'P'), "Read raw parity LBA 4");
            require(raid5.readRaw(5) == std::vector<char>(BLOCK_SIZE, 'A'), "Read raw data LBA 5");
            require(raid5.readRaw(11) == std::vector<char>(BLOCK_SIZE, 'B'), "Read raw data LBA 11");
            require(raid5.readRaw(12) == std::vector<char>(BLOCK_SIZE, 'Q'), "Read raw parity LBA 12");

            // Stripe 3 has parity on disk 1. Logical LBAs 12 and 13 use disks 0 and 2.
            raid5.write(12, 'A');
            raid5.write(13, 'B');
            require(raid5.read(13) == std::vector<char>(BLOCK_SIZE, 'B'), "Logical read skips parity");
            require(raid5.readRaw(17) == std::vector<char>(BLOCK_SIZE, 'B'),
                "Logical write skips the parity slot");
            require(raid5.readRaw(16) == std::vector<char>(BLOCK_SIZE, static_cast<char>('A' ^ 'B')),
                "Parity equals the XOR of both data blocks");

            raid5.write(13, 'C');
            require(raid5.readRaw(16) == std::vector<char>(BLOCK_SIZE, static_cast<char>('A' ^ 'C')),
                "Overwriting a data block updates parity");
        }

        const auto checkDisk = [&](std::size_t disk, std::streamoff blockOffset, char value) {
            std::ifstream file{raid5Filenames[disk], std::ios::binary};
            std::vector<char> block(BLOCK_SIZE);
            require(static_cast<bool>(file.seekg(blockOffset * static_cast<std::streamoff>(BLOCK_SIZE)) &&
                                      file.read(block.data(), static_cast<std::streamsize>(block.size()))),
                    "Read physical RAID5 block");
            require(block == std::vector<char>(BLOCK_SIZE, value), "Check physical RAID5 block");
        };
        checkDisk(4, 0, 'P');
        checkDisk(0, 1, 'A');
        checkDisk(1, 2, 'B');
        checkDisk(2, 2, 'Q');
        std::cout << "All RAID5 tests passed.\n";
        runPerformanceTests(std::cout);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
