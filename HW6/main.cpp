#include "raid.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iostream>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace {

constexpr std::size_t BLOCK_SIZE = 4 * 1024;

class TestDirectory {
 public:
	TestDirectory()
		: path_{(std::filesystem::temp_directory_path() / "raid-test-XXXXXX").string()} {
		if (::mkdtemp(path_.data()) == nullptr) {
			throw std::system_error{errno, std::generic_category(), "Cannot create test directory"};
		}
	}

	TestDirectory(const TestDirectory&) = delete;
	TestDirectory& operator=(const TestDirectory&) = delete;

	~TestDirectory() {
		std::error_code ignored;
		std::filesystem::remove_all(path_, ignored);
	}

	std::vector<std::string> disk_files() const {
		std::vector<std::string> files;
		files.reserve(NUM_DISKS);
		for (std::size_t disk = 0; disk < NUM_DISKS; ++disk) {
			files.push_back((std::filesystem::path{path_} / ("disk-" + std::to_string(disk))).string());
		}
		return files;
	}

 private:
	std::string path_;
};

bool has_parity(RaidLevel level) {
	return level == RaidLevel::RAID4 || level == RaidLevel::RAID5;
}

void check_parity(RaidArray& raid, std::uint64_t block, std::span<const std::byte> expected) {
	const auto parity = raid.getParityBlock(block);
	const auto raw_block = parity.m_blockOffset * NUM_DISKS + parity.m_disk;
	const auto actual = raid.readRaw(raw_block);
	if (!std::ranges::equal(std::as_bytes(std::span{actual}), expected)) {
		throw std::runtime_error{"Parity mismatch at stripe " + std::to_string(parity.m_blockOffset)};
	}
}

std::array<std::byte, BLOCK_SIZE> random_block(std::mt19937& generator) {
	static_assert(BLOCK_SIZE % sizeof(std::uint32_t) == 0);
	std::array<std::byte, BLOCK_SIZE> data;
	for (std::size_t offset = 0; offset < data.size(); offset += sizeof(std::uint32_t)) {
		const auto word = static_cast<std::uint32_t>(generator());
		std::memcpy(data.data() + offset, &word, sizeof(word));
	}
	return data;
}

void check_random_volume(RaidLevel level, std::uint64_t volume_mib) {
	constexpr std::uint64_t blocks_per_mib = (1024 * 1024) / BLOCK_SIZE;
	constexpr std::uint64_t data_blocks_per_stripe = NUM_DISKS - 1;
	const TestDirectory directory;
	RaidArray raid{level, directory.disk_files(), BLOCK_SIZE};
	const auto capacity_blocks = raid.effectiveCapacity() / BLOCK_SIZE;
	std::mt19937 generator{2026};
	const bool verify_parity = has_parity(level);

	std::cout << "  Testing " << volume_mib << " MiB of random data\n";
	for (auto remaining = volume_mib * blocks_per_mib; remaining > 0;) {
		// RAID1 has only 100 MiB of capacity. Check each pass before overwriting it.
		const auto block_count = std::min(remaining, capacity_blocks);
		std::cout << "    Writing " << block_count << " blocks from LBA 0\n";
		auto replay = generator;
		for (std::uint64_t block = 0; block < block_count; ++block) {
			raid.write(block, random_block(generator));
		}

		std::cout << "    Checking readback" << (verify_parity ? " and stripe parity\n" : "\n");
		std::array<std::byte, BLOCK_SIZE> expected_parity{};
		for (std::uint64_t block = 0; block < block_count; ++block) {
			const auto expected = random_block(replay);
			const auto actual = raid.read(block);
			if (!std::ranges::equal(std::as_bytes(std::span{actual}), expected)) {
				throw std::runtime_error{"Random data mismatch at LBA " + std::to_string(block)};
			}

			if (verify_parity) {
				// XOR the original payloads, not the data returned by the array.
				for (std::size_t i = 0; i < BLOCK_SIZE; ++i) {
					expected_parity[i] ^= expected[i];
				}
				if ((block + 1) % data_blocks_per_stripe == 0 || block + 1 == block_count) {
					check_parity(raid, block, expected_parity);
					expected_parity.fill(std::byte{0});
				}
			}
		}
		remaining -= block_count;
	}
}

void run_tests(RaidLevel level) {
	std::cout << "Testing RAID" << static_cast<int>(level) << ": initializing fresh disks\n";
	const TestDirectory directory;
	RaidArray raid{level, directory.disk_files(), BLOCK_SIZE};
	const auto first_invalid_block = raid.effectiveCapacity() / BLOCK_SIZE;

	std::array<char, BLOCK_SIZE> expected{};
	for (std::size_t i = 0; i < expected.size(); ++i) {
		expected[i] = static_cast<char>('A' + i % 26);
	}
	const auto bytes = std::as_bytes(std::span{expected});

	std::cout << "  Checking that a write to the first out-of-bounds block ("
			  << first_invalid_block << ") is rejected\n";
	bool rejected = false;
	try {
		raid.write(first_invalid_block, bytes);
	} catch (const std::out_of_range&) {
		rejected = true;
	}
	if (!rejected) {
		throw std::runtime_error{"Write to the first out-of-bounds block did not throw"};
	}

	const auto last_valid_block = first_invalid_block - 1;
	std::cout << "  Writing and reading back " << BLOCK_SIZE << " bytes at the last valid block ("
			  << last_valid_block << ")\n";
	raid.write(last_valid_block, bytes);
	if (!std::ranges::equal(raid.read(last_valid_block), expected)) {
		throw std::runtime_error{"Readback did not match the block written"};
	}

	if (has_parity(level)) {
		std::cout << "  Checking that the write updated the stripe's parity block\n";
		check_parity(raid, last_valid_block, bytes);
	}

	for (const auto volume_mib : std::array<std::uint64_t, 3>{25, 50, 100}) {
		check_random_volume(level, volume_mib);
	}
}

}  // namespace

int main() {
	constexpr std::array levels{RaidLevel::RAID0, RaidLevel::RAID1, RaidLevel::RAID4, RaidLevel::RAID5};
	bool failed = false;
	for (const auto level : levels) {
		try {
			run_tests(level);
			std::cout << "PASS: RAID" << static_cast<int>(level) << '\n';
		} catch (const std::exception& error) {
			std::cerr << "FAIL: RAID" << static_cast<int>(level) << ": " << error.what() << '\n';
			failed = true;
		}
	}
	return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
