# Benchmark Results

## Cieto v0.5.0

Measured on December 27, 2026 on an Intel Core i7-14700KF with 64 GB of RAM.
The Linux runs used Fedora 45 under WSL 2 and GCC 16.2.1. The Windows 11 runs
used MinGW-w64 GCC 16.2.0 with static linking. Both builds used the project's
Release settings. All times below are medians unless marked P95.

The interpreter and embedding comparisons use the **v0.4.0 and v0.5.0 tags**.
Pipelines first appeared after v0.4.0, so the baseline for pipeline changes is
[`9e55797`](https://github.com/the0cp/cieto/commit/9e557972c729beb543832a309e3666a35df6f78c),
the last commit before the runtime optimizations.

## Linux process pipelines

Each script ran `head -c 1048576 payload | wc -c` on a cached file and wrote
the byte count to a separate file. The driver checked every result. In a
second run, `cat` replaced `wc -c` so each script kept the full 1 MiB in memory.

| Program | Empty launch (ms) | One count (ms) | Count P95 (ms) | 100 ready (ms) | 100 counts (MiB PSS) | 100 full outputs (MiB PSS) |
|---|---:|---:|---:|---:|---:|---:|
| C, fixed pipeline | 0.32 | 1.24 | 1.61 | 21.12 | 11.26 | 111.64 |
| **Cieto v0.5.0** | **0.40** | **1.53** | **1.85** | **22.33** | **16.19** | **122.87** |
| Bash 5.3.15 | 0.55 | 1.87 | 2.21 | 26.28 | 28.53 | 227.75 |
| Lua 5.5.1 | 0.60 | 2.18 | 2.70 | 26.68 | 23.94 | 136.44 |
| Python 3.15.0 | 6.39 | 15.93 | 17.71 | 117.68 | 576.62 | 676.18 |
| Node.js 24.22.3 | 17.38 | 26.40 | 28.57 | 219.58 | 1306.66 | 1549.38 |
| Cieto `9e55797` | 0.39 | 21.72 | 22.11 | 43.10 | 62.94 | 163.38 |

- **Single process.** Each timing includes launch and exit. We ran 153 measured
  trials per case across three passes, interleaving the programs. Empty launch
  runs an empty script or, for C, a program that immediately exits.
- **100 ready.** Each of 15 batches launched 100 copies of the same script.
  Timing ended when the driver had verified all 100 counts. The scripts waited
  on stdin so the driver could sample them together.
- **Memory.** We summed proportional set size (PSS) from each script's
  `/proc/PID/smaps_rollup`, which apportions shared pages among processes.
  Both external commands had exited. This measures the live scripts holding
  their results. Peak memory for the whole process tree can be higher.

Cieto connects the two child processes directly. The C reference uses
`posix_spawnp` for this one successful pipeline. Lua uses a shell through
`io.popen`, Python uses `subprocess`, and Node.js forwards data through streams.
The table includes the cost of those choices.

On this Linux kernel, Cieto can use a pidfd to wake when a child exits after
its pipes close. At `9e55797`, 133 of the 153 count runs took at least 20 ms.
At v0.5.0, none did. The size of the gain depends on when the children exit.

### Short pipelines and large captures

The [short pipeline benchmark](README.md#short-process-pipelines) runs two
small C helpers and checks both exit codes and stderr streams. Each number is
the median of 15 samples, each covering 16 pipelines, divided by 16.

| Time per pipeline | `9e55797` | v0.5.0 |
|---|---:|---:|
| Linux | 0.515 ms | 0.496 ms |
| Windows | 13.657 ms | 14.130 ms |

An additional eight alternating passes on Windows gave 12.746 and 12.667 ms
respectively. The small difference changed direction between runs.

For a 32 MiB capture from `head -c 33554432 /dev/zero | cat`, the Cieto
process's peak RSS on Linux fell from **66.36 to 34.40 MiB**. The runtime can
reuse the read buffer as a string. We took the median of 11 runs per build
using `wait4` and checked the length and both end bytes after garbage collection.

## Interpreter benchmarks

Each time is in milliseconds. The last column for each OS shows the reduction
in elapsed time from v0.4.0, calculated before rounding. Negative values mean
the new version took longer.

| Workload | Linux v0.4.0 | Linux v0.5.0 | Reduction | Windows v0.4.0 | Windows v0.5.0 | Reduction |
|---|---:|---:|---:|---:|---:|---:|
| arithmetic_loop | 136.074 | 130.815 | 3.9% | 133.396 | 128.252 | 3.9% |
| equality_hot | 100.132 | 90.781 | 9.3% | 96.788 | 89.406 | 7.6% |
| function_calls | 74.705 | 70.662 | 5.4% | 75.625 | 71.295 | 5.7% |
| gc_churn | 6.030 | 4.576 | **24.1%** | 10.118 | 7.465 | **26.2%** |
| list_ops | 29.328 | 27.287 | 7.0% | 45.319 | 43.542 | 3.9% |
| map_ops | 19.565 | 19.249 | 1.6% | 41.990 | 41.471 | 1.2% |
| object_dispatch | 81.228 | 67.835 | **16.5%** | 103.024 | 86.117 | **16.4%** |
| string_builder | 3.660 | 3.130 | 14.5% | 3.861 | 3.513 | 9.0% |
| string_ops | 45.422 | 44.265 | 2.5% | 86.118 | 87.474 | −1.6% |

Each build ran three times in interleaved order. Each pass included one warmup
and five verified measurements per workload. We pinned the Linux runs to
logical CPU 4 and let Windows schedule its runs. Both tags used the same
workloads and the v0.4.0 harness with the [nine-test list](smoke.cies), since
v0.4.0 lacks the JSON module used by the current harness.

GC churn and object dispatch improved in every pass on both systems. We also
repeated the Windows string and map tests individually for eight alternating
passes. The differences narrowed to 0.08% and 0.88% respectively.

### Compute workloads on Linux

These two tests ran individually, outside the full suite. Times exclude process
startup. Each implementation checked the same final values over 15 measured
runs. Numeric representations differ, and compilers can inline calls or
simplify the loops.

| Program | Arithmetic, 3 million iterations (ms) | Function calls, 1 million iterations (ms) |
|---|---:|---:|
| C | 7.433 | 0.646 |
| Node.js | 15.367 | 1.202 |
| Lua | 53.977 | 52.237 |
| Cieto | 129.532 | 70.011 |
| Python | 173.208 | 112.200 |

## Runtime footprint

File and structure sizes are in bytes. The Linux builds used Ninja.

| Metric | v0.4.0 | v0.5.0 |
|---|---:|---:|
| Linux CLI, unstripped | 287,112 | 261,328 |
| Windows CLI, statically linked | 367,910 | 337,971 |
| Linux static library, `libcieto.a` | 393,958 | 365,606 |
| Windows static library, `libcieto.a` | 316,934 | 283,140 |
| Linux fixed VM structure, `sizeof(VM)` | 265,600 | 135,056 |
| Linux call frame, `sizeof(CallFrame)` | 2,080 | 40 |

Each VM contains 64 call frames. In v0.5.0, frames share a growable stack of
deferred calls, so a frame only needs to remember where its own entries start.
The VM size above includes the frames and the fixed register stack. It excludes
heap allocations, including the shared `defer` stack. These sizes describe files
and C data structures. Resident memory depends on the workload.

In a separate Linux embedding test, a C host created 100 VMs. Each VM compiled
and ran a small function, and the host checked the return value. From 1 to 100
live VMs, the median PSS increase across five runs fell from **1,426 KiB to
965 KiB**. The same host added 733 KiB with minimal Lua states and 2,373 KiB
with Lua's standard libraries open. The loaded libraries differ across setups.

To reproduce the Linux file and structure sizes, run the following from a clean
checkout of each tag with its submodules initialized.

```sh
cmake --preset release -G Ninja -DCMAKE_C_COMPILER=gcc
cmake --build --preset release --target cieto
stat -c '%n %s' build/release/cieto build/release/libcieto.a
gcc -O3 -Iinclude -Ivm -Icore -Icompiler -Istd -Ivendor/xxhash -Icmd \
    -x c -o build/release/layout - <<'EOF'
#include "vm.h"
#include <stdio.h>

int main(void) {
    printf("VM %zu B, CallFrame %zu B\n", sizeof(VM), sizeof(CallFrame));
    return 0;
}
EOF
build/release/layout
```

## Historical results

<details>
<summary>Earlier runs, before v0.5.0</summary>

## Interpreter results from 2026-09-27

The workloads and measurement methods below differ from the December 2026 runs.

| Benchmark | Median (ms) | Range (ms) |
|---|---:|---:|
| arithmetic_loop | 174.591 | 167.975–176.569 |
| equality_hot | 139.729 | 131.324–150.453 |
| function_calls | 111.932 | 107.781–120.746 |
| gc_churn | 11.899 | 11.766–12.953 |
| list_ops | 48.365 | 46.806–51.814 |
| map_ops | 37.987 | 36.209–40.721 |
| object_dispatch | 139.497 | 133.389–165.569 |
| string_ops | 79.080 | 74.363–82.842 |
| string_builder | 6.104 | 5.543–7.069 |

## Previous Comparison

| Workload | Metric | Previous | Current | Change |
|---|---|---:|---:|---:|
| append | Time (ms) | 2.830 | 1.359 | -51.98% |
| append | Instructions | 184,383,732 | 75,725,025 | -58.93% |
| append | Cycles | 82,606,332 | 28,034,333 | -66.06% |
| append | Branches | 35,544,028 | 10,658,395 | -70.01% |
| strfind | Time (ms) | 2.151 | 0.679 | -68.42% |
| strfind | Instructions | 155,766,683 | 49,609,917 | -68.15% |
| strfind | Cycles | 62,928,513 | 15,313,633 | -75.67% |
| strfind | Branches | 32,148,099 | 7,452,945 | -76.82% |
| numeric | Instructions | 871,207,261 | 734,715,758 | -15.67% |
| numeric | Cycles | 389,859,960 | 339,818,948 | -12.84% |
| numeric | Branches | 110,502,294 | 100,754,380 | -8.82% |
| numeric | Callgrind Ir | 870,998,317 | 734,497,634 | -15.67% |
| numeric | `OP_MOVE` Ir | 114,000,472 | 36,000,504 | -68.42% |
| numeric | Bytecode instructions | 566 | 532 | -6.01% |
| calls | Instructions | 1,003,951,729 | 993,458,039 | -1.05% |
| array | Instructions | 91,127,858 | 88,328,964 | -3.07% |
| object dispatch | Time (ms) | 147.008 | 139.497 | -5.11% |
| object dispatch | Callgrind Ir | 11,701,117,140 | 11,462,057,996 | -2.04% |

## Cross-Language Results

All values are median milliseconds.

| Workload | Cieto | C | Go | Java JIT | Java -Xint | Python | Node | Bash |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| numeric, 300k loops | 29.177 | 0.976 | 2.442 | 3.092 | 14.785 | 28.848 | 3.548 | — |
| calls, 150k loops | 19.235 | 0.856 | 1.311 | 0.952 | 13.446 | 25.342 | 0.170 | — |
| 12 × fib(18) | 3.825 | 0.105 | 0.234 | 0.170 | 2.020 | 3.868 | 0.364 | — |
| array update, 20k items | 2.193 | 0.041 | 0.132 | 0.295 | 0.996 | 2.653 | 3.169 | 165.988 |
| append, 20k items | 3.687 | 0.033 | 0.366 | 0.724 | 6.691 | 1.566 | 2.776 | 155.022 |
| map insert/read, 3k items | 0.671 | 0.009 | 0.502 | 0.562 | 2.226 | 0.374 | 0.399 | 17.192 |
| substring find, 20k calls | 2.840 | ≈0* | 0.150 | 1.048 | 5.587 | 0.838 | 0.843 | 87.078 |
| string `+`, 1.5k calls | 1.438 | 0.001 | 0.006 | 0.064 | 0.393 | 0.055 | 0.058 | 2.732 |
| insertion sort, 500 items | 3.197 | 0.030 | 0.066 | 0.208 | 1.313 | 4.013 | 0.150 | — |
| file read, 25 × 256 KiB | 0.751 | 0.271 | 0.850 | 8.971 | 79.851 | 1.652 | 4.583 | 34.088 |
| file write, 20 × 64 KiB | 3.632 | 2.737 | 3.418 | 9.674 | 26.981 | 3.498 | 3.657 | 24.353 |

`*` The C compiler moved the repeated `strstr` call out of the loop.

## String Builder Comparison

All values are median milliseconds per 1,500 appends.

| Cieto `+` | Cieto Builder | C | Go Builder | Java JIT Builder | Java -Xint Builder | Python `+=` | Node `+=` |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 1.937 | 0.052 | 0.004 | 0.006 | 0.007 | 0.326 | 0.242 | 0.010 |

## Startup Results

| Implementation | Median (ms) | Range (ms) |
|---|---:|---:|
| Cieto | 2.745 | 2.618–2.923 |
| C | 2.788 | 2.480–2.866 |
| Go | 2.062 | 2.043–2.121 |
| Java JIT | 41.025 | 40.335–42.107 |
| Java -Xint | 29.865 | 28.798–31.384 |
| Python | 16.266 | 15.500–16.611 |
| Node | 30.625 | 30.195–31.732 |
| Bash | 3.837 | 3.564–5.114 |

</details>
