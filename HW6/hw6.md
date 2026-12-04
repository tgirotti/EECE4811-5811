# OS HW6
## Compiling & Running
Because `fsync()` on a `std::ofstream` is not supported prior to C++26, this project requires a modern compiler with support for C++26 and the `__cpp_lib_fstream_native_handle` macro (for `std::fstream::native_handle()`). Assuming you have installed `clang++-22` and `make`, run the following:
```bash
make benchmark
./benchmark | tee results.csv
```
which will create the performance benchmark program. If you want to run a simple tester program that verifies the operation of the RAID array, run
```bash
make
./main
```

To create the plots, create a Python venv, install `matplotlib`, and run `plot_performance.py --help` for information on arugmnts.


## Storage Design
The RAID array is backed by "disks" represented by files. Given a logical block address (LBA), based on the raid level, we can know where to write to any given disk. For RAID0, LBAs are allocated sequentially across disks with no parity. That is, LBA 0 is on Disk 0, LBA 1 on Disk 1, and so on. For RAID1, LBAs are allocated sequentially on one disk and all operations are mirrored to the other disk files. For RAID4 and RAID5, LBAs are allocated sequentially similar to RAID0, however the parity blocks are skipped over and not assigned LBAs. If the user wants to access the parity blocks, they can use write or read rawBlock, which will include these parity blocks as LBAs. 

When a write is performed, there are a few things that occur. For RAID0, an LBA will directly map to its physical block, so the LBA is translated to a disk number and disk offset. For RAID1, this occurs, but for all disks. For RAID4 and RAID5, we first get the parity block for the requested LBA to write to, and then get the data block we will write to. If the parity is subtractive (default), then a subtractive parity update is written to the physical disk location after reading the old parity and data blocks. After the parity calculation is performed, a "physical write" is performed which modifies the data in the file based on a "PhysicalAddress" which is a disk number + offset. In short, a user invokes `write()`, which takes in a logical address and data, and this gets translated to a phsyical address (disk + offset) where the data and parity writes are performed. After each "physical write" to the disk file, `fsync()` is called to commit the writes to the file, simulating a real hardware write.

## Benchmarks
Benchmarks for RAID0, RAID1, RAID4, and RAID5 were performed in various combinations of parameters. For each level, the following parameters were varied:
- Block Size (512B, 1KiB, 4KiB)
- Transfer Size (2 MiB, 50 MiB, 100 MiB)
- Random/Sequential Reads and Writes

These workloads simulate accesses of different file sizes and types. Sequential workloads would mimic larger data transfers, such as copying archives from one folder to another, while random workloads can represent gaming, general computer usage, defragmentation operations, and file servers. The different block sizes simulate differences in the underlying hardware, for example older drives may have sector sizes of 512B, while newer drives utilize 4KiB. Finally, transfer size is varied to evaluate the effect of file sizes.

Each benchmark is run 3 times, and the average value of these runs is taken and plotted on the following charts. Note that the vertical scale for each graph is different in each image, so they are not directly visually comparable across each benchmark scenario. These were ran on Thomas' laptop with an NVME SSD.

![Average throughput in MiB/s](raid_plots/throughput_avg_mib_per_s.png)

![Average time per block in microseconds](raid_plots/avg_block_us.png)

![Average benchmark run time in seconds](raid_plots/avg_run_seconds.png)

![Total I/O time in seconds](raid_plots/total_io_seconds.png)

- **Write Performance**: Across all workloads, RAID0 outperforms the other RAID levels for each scenario and metric. For throughput, RAID0 performs similarly for sequential and random writes, however RAID0 has a slight edge in random writes compared to sequential writes. Due to the underlying structure of the benchmark with "disks" as files utilizing the same storage, a sequential RAID0 write will access each "disk" file on the underlying storage in sequence. That is, `test0.dat` will be written to, followed by `test1.dat`, etc. However, random writes may end up writing to the same file, which may be affected by OS or hardware write caching which speeds things up. RAID1 tends to be the slowest or on-par with RAID4/5. The mirror configuration requires writing to all 5 "disk" files on the underlying storage, which causes write amplification and doesn't take advantage of parallelization. This differs from the textbook's calculations since I don't have multiple disks to test on. For instance, 100MiB sequential write with 4096 B block size transferred in 0.3999 seconds on average for RAID1, and 0.3561 seconds for RAID4, which is not expected. Apart from RAID0, random writes are slower than sequential writes, which is expected.
- **Read Performance:** Random and sequential read performance is similar between RAID levels at 25MiB. Once the size increases to 100MiB, sequential reads outperform random reads for all levels, and differences between levels appear. For larger block sizes, the differences in throughput are noticeable, with RAID0 having the greatest throughput for both sequential and random reads. RAID5 appears to perform the worst for sequential reads except for 512B block size and 50MiB transfers. This does not match with the textbook, which claims performance should match RAID4. This may be again due to the underlying storage. With hardware caching, it's possible that the parity data "disk" is being cached since it's accessed more frequently in RAID4, whereas with RAID5, the parity data is rotated across disks so no such caching can occur. RAID1 mirrors generally perform second-best for sequential read workloads, and worst for random reads. 
- **Storage Efficiency Calculations** (100MiB disks):
  - RAID0: 100% 500MiB (all disks used, no parity)
  - RAID1: 20% 100MiB (5-disk wide mirror, no parity so 1/5 = 20%)
  - RAID4: 80% 400MiB (4/5 disks used for data, 1 for parity)
  - RAID5: 80% 400MiB (equivalent of 1 disk's worth of storage for parity, rest of disk space used for storage)
- **Performance Tradeoffs:** In addition to what was mentioned earlier, it appears that increasing block size increases throughput. This may be due to larger data sizes being able to be committed in one block versus spread across multiple blocks, since `fsync()` is called once the data has been written to a block, meaning less `fsync()` blocking with larger block sizes and thus more I/O throughput. This may be an artifact of utilizing fake disks and may not reflect in the real world. RAID1 mirrors were also slow for both reads and writes. For example, random reads for RAID1 and RAID0 are supposed to be identical according to the textbook, but with our results, RAID1 is consistently slower than RAID0.

### AI Usage Disclosure
AI was used to write most of the code for this project utilizing a "human-in-loop" method, which includes inline text generation in the IDE to accelerate the code output instead of straight-up vibecoding. For example, prompts that were used were along the lines of "Write the function that will take in an LBA and map it to a physical disk block. For RAID0, this means map to a raw block in the stripe. For RAID1, map it to a physical block in the 1st disk. For RAID4 and RAID5, map the data block to a physical block, adding the number of parity blocks encountered as an offset. For example, in a 5-disk array, LBAs 0-3 are on disks 0-3, disk 4 then has parity block P0, and then LBA 4 is on disk 0, and so on. Utilize the PhysicalAddress data structure for these purposes." Any ideas for benchmarks or code were ours, and the LLM was solely used as a way to automate production of code, not design.