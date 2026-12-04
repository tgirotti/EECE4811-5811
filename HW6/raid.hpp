#pragma once

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>  // std::byte
#include <cstdint>
#include <fstream>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

#include <unistd.h>

// Maximum size of each disk file (100 MiB).
constexpr std::size_t DISK_SIZE = 100 * 1024 * 1024;

// Number of disks in the RAID array.
constexpr std::size_t NUM_DISKS = 5;

// Supported RAID levels.
enum class RaidLevel : int {
    RAID0 = 0,
    RAID1 = 1,
    RAID4 = 4,
    RAID5 = 5,
};

class RaidArray {
 public:
    enum class Parity {
        Subtractive,
        Additive,
    };

    RaidArray(RaidLevel level, const std::vector<std::string>& filenames, std::size_t block_size,
              Parity parity = Parity::Additive)
        : m_level(level), m_parity(parity), m_blockSize(block_size) {
        if (block_size == 0 || block_size > DISK_SIZE) {
            throw std::invalid_argument{"Block size must be between 1 byte and DISK_SIZE"};
        }
        if (filenames.size() != NUM_DISKS) {
            throw std::invalid_argument{"RaidArray requires exactly " + std::to_string(NUM_DISKS) +
                                        " disk files"};
        }

        // Error if unsupported level
        switch (m_level) {
            case RaidLevel::RAID0:
            case RaidLevel::RAID1:
            case RaidLevel::RAID4:
            case RaidLevel::RAID5:
                break;
            default:
                throw std::invalid_argument{"Unsupported RAID level"};
        }

#ifndef __cpp_lib_fstream_native_handle
        throw std::runtime_error{
            "RAID writes require std::fstream::native_handle() for fsync; "
            "build in C++26 mode with a standard library that supports it"};
#endif

        for (std::size_t i = 0; i < NUM_DISKS; ++i) {
            m_disks[i].open(filenames[i],
                            std::ios::binary | std::ios::in | std::ios::out | std::ios::trunc);
            if (!m_disks[i]) {
                throw std::runtime_error{"Failed to open disk file: " + filenames[i]};
            }
        }
    }

    // Returns effective storage capacity in bytes
    std::uint64_t effectiveCapacity() const {
        const std::uint64_t usableDiskSize = (DISK_SIZE / m_blockSize) * m_blockSize;
        switch (m_level) {
            case RaidLevel::RAID0:
                return usableDiskSize * NUM_DISKS;
            case RaidLevel::RAID1:
                return usableDiskSize;
            case RaidLevel::RAID4:
            case RaidLevel::RAID5:
                return usableDiskSize *
                       (NUM_DISKS - 1);  // Equivalent of 1 parity disk still used for RAID5
        }
        throw std::logic_error{"Unsupported RAID level"};  // Should never happen but just in case
    }

    // Fill one logical data block with the given character.
    void write(const std::uint64_t blockNum, char value) {
        std::vector<char> data(m_blockSize, value);
        write(blockNum, std::as_bytes(std::span{data}));
    }

    // Write one logical data block and update parity where applicable.
    void write(const std::uint64_t blockNum, const std::span<const std::byte> data) {
        if (data.size() != m_blockSize) {
            throw std::invalid_argument{"Write data must match the configured block size"};
        }
        writeDisk(blockNum, data);
    }

    std::vector<char> read(const std::uint64_t blockNum) {
        return readPhysicalBlock(mapBlock(blockNum));
    }

    // Raw LBAs count every block in disk order, including parity and mirrors.
    // A raw write changes only the addressed block.
    void writeRaw(const std::uint64_t rawBlockNum, const char value) {
        std::vector<char> data(m_blockSize, value);
        writeRaw(rawBlockNum, std::as_bytes(std::span{data}));
    }

    void writeRaw(const std::uint64_t rawBlockNum, const std::span<const std::byte> data) {
        if (data.size() != m_blockSize) {
            throw std::invalid_argument{"Write data must match the configured block size"};
        }
        writePhysicalBlock(mapRawBlock(rawBlockNum), data);
    }

    std::vector<char> readRaw(const std::uint64_t rawBlockNum) {
        return readPhysicalBlock(mapRawBlock(rawBlockNum));
    }

    struct PhysicalAddress {
        std::size_t m_disk;
        std::uint64_t m_blockOffset;
    };

    PhysicalAddress getParityBlock(const std::uint64_t logicalBlockNum) const {
        const auto stripe = logicalBlockNum / (NUM_DISKS - 1);
        switch (m_level) {
            case RaidLevel::RAID4:
                return {NUM_DISKS - 1, stripe};
            case RaidLevel::RAID5:
                return {NUM_DISKS - 1 - static_cast<std::size_t>(stripe % NUM_DISKS), stripe};
            case RaidLevel::RAID0:
            case RaidLevel::RAID1:
                break;
        }

        throw std::logic_error{"Parity blocks only for RAID4 and RAID5"};
    }

 private:
    // Map an LBA to its physical location, including parity blocks
    static PhysicalAddress mapRawBlock(const std::uint64_t rawBlockNum) {
        return {static_cast<std::size_t>(rawBlockNum % NUM_DISKS), rawBlockNum / NUM_DISKS};
    }

    // Map a data-only LBA, skipping the parity disk in its stripe.
    PhysicalAddress mapBlock(const std::uint64_t logicalBlockNum) const {
        switch (m_level) {
            case RaidLevel::RAID0:
                return mapRawBlock(logicalBlockNum);
            case RaidLevel::RAID1:
                return {0, logicalBlockNum};  // doesn't matter which mirror we read from
            case RaidLevel::RAID4:
            case RaidLevel::RAID5: {
                const auto parity = getParityBlock(logicalBlockNum);
                auto disk = static_cast<std::size_t>(logicalBlockNum % (NUM_DISKS - 1));
                if (disk >= parity.m_disk) {
                    ++disk;
                }
                return {disk, parity.m_blockOffset};
            }
        }
        throw std::logic_error{"Unsupported RAID level"};
    }

    std::streamoff byteOffset(const PhysicalAddress& address) const {
        // Check before multiplying so the entire block fits without offset overflow.
        if (address.m_blockOffset >= DISK_SIZE / m_blockSize) {
            throw std::out_of_range{"Disk block exceeds the per-disk capacity"};
        }
        return static_cast<std::streamoff>(address.m_blockOffset * m_blockSize);
    }

    void writeDisk(const std::uint64_t logicalBlockNum, const std::span<const std::byte> data) {
        switch (m_level) {
            case RaidLevel::RAID0:
                writePhysicalBlock(mapBlock(logicalBlockNum), data);
                return;
            case RaidLevel::RAID1:
                for (std::size_t disk = 0; disk < NUM_DISKS; ++disk) {
                    writePhysicalBlock({disk, logicalBlockNum}, data);
                }
                return;
            case RaidLevel::RAID4:
            case RaidLevel::RAID5: {
                const auto data_address = mapBlock(logicalBlockNum);
                const auto parityAddress = getParityBlock(logicalBlockNum);
                std::vector<std::byte> parity_data(m_blockSize);
                std::ranges::copy(data, parity_data.begin());

                if (m_parity == Parity::Subtractive) {
                    // Subtractive parity: XOR parity w/ old data, then XOR parity w/ new data
                    // if old and new are different
                    // Remove the old data from parity, then XOR in the new data.
                    const auto oldData = readPhysicalBlock(data_address, true);
                    const auto oldParity = readPhysicalBlock(parityAddress, true);
                    const auto oldDataBytes = std::as_bytes(std::span{oldData});
                    const auto oldParityBytes = std::as_bytes(std::span{oldParity});
                    if (std::ranges::equal(oldDataBytes, data)) {
                        for (std::size_t i = 0; i < m_blockSize; ++i) {
                            parity_data[i] ^= oldParityBytes[i] ^ oldDataBytes[i];
                        }
                    }
                } else {
                    // Additive parity: XOR the new data with all other data blocks.
                    for (std::size_t disk_idx = 0; disk_idx < NUM_DISKS; ++disk_idx) {
                        if (disk_idx == data_address.m_disk || disk_idx == parityAddress.m_disk) {
                            continue;
                        }
                        const auto block =
                            readPhysicalBlock({disk_idx, data_address.m_blockOffset}, true);
                        const auto bytes = std::as_bytes(std::span{block});
                        for (std::size_t i = 0; i < m_blockSize; ++i) {
                            parity_data[i] ^= bytes[i];
                        }
                    }
                }

                writePhysicalBlock(data_address, data);
                writePhysicalBlock(parityAddress, parity_data);
                return;
            }
        }
        throw std::logic_error{"Unsupported RAID level"};
    }

    // Read physical block on a disk
    std::vector<char> readPhysicalBlock(const PhysicalAddress& address,
                                        const bool zeroFillAtEof = false) {
        auto& disk = m_disks[address.m_disk];
        std::vector<char> block(m_blockSize, '\0');

        if (disk.seekg(byteOffset(address), std::ios::beg)) {
            // Read the block of data into the block vector
            if (disk.read(block.data(), static_cast<std::streamsize>(block.size()))) {
                return block;
            }
            // During parity calculation, unwritten bytes contribute zero
            if (zeroFillAtEof && disk.eof() && !disk.bad()) {
                disk.clear();
                return block;
            }
        }
        disk.clear();
        throw std::runtime_error{"Read failed on disk " + std::to_string(address.m_disk)};
    }

    void writePhysicalBlock(const PhysicalAddress& address,
                            const std::span<const std::byte>& dataBlock) {
        auto& disk = m_disks[address.m_disk];

        // Use .data() and reintrerpret_cast to access underlying data instead of making new std::string and calling c_str() to write
        if (!disk.seekp(byteOffset(address), std::ios::beg) ||
            !disk.write(reinterpret_cast<const char*>(dataBlock.data()),
                        static_cast<std::streamsize>(dataBlock.size())) ||
            !disk.flush()) {
            throw std::runtime_error{"Write failed on disk " + std::to_string(address.m_disk)};
        }

        // Call fsync on the disk, since flush() is not fsync, just flushes buffer to the OS
#ifdef __cpp_lib_fstream_native_handle
        const auto fd = disk.native_handle();
        while (::fsync(fd) == -1) {
            const int error = errno;
            if (error != EINTR) {
                throw std::system_error{error, std::generic_category(),
                                        "fsync failed on disk " + std::to_string(address.m_disk)};
            }
        }
#else
        throw std::runtime_error(
            "Error: native_handle() not found. Are you on C++26?");  // should never happen but just in case
#endif
    }

    RaidLevel m_level;
    Parity m_parity = Parity::Additive;
    const std::size_t m_blockSize;
    std::array<std::fstream, NUM_DISKS> m_disks;
};

