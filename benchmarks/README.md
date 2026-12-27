# Benchmarks

Each benchmark defines one deterministic workload and runs it through
`harness.cies`. The harness verifies the workload result before reporting a
measurement, so a faster but incorrect execution is always a failure.

See [the v0.5.0 results](RESULTS.md) for the Linux and Windows measurements,
including [memory use across 100 processes](RESULTS.md#linux-process-pipelines).

## Run and compare the suite

From the repository root, build the current Release binary with `cieto build.cies build`.
Use a Cieto interpreter with the `json` module to run the report script.

```sh
cieto benchmarks/bench.cies run build/baseline.json
# After a change, rebuild the Release binary before comparing.
cieto benchmarks/bench.cies compare build/baseline.json
```

`run` prints medians in milliseconds and saves all verified samples as one JSON array.
The default output is `build/bench.json`. A successful run replaces the selected file.
Explicit paths are relative to the caller's working directory.

`compare` measures the current build and leaves the baseline untouched. To compare two
saved runs without starting a benchmark, use
`cieto benchmarks/bench.cies compare build/baseline.json build/bench.json`.
Each workload must have five consecutive steady samples in iteration order. The two
runs must have the same benchmark names and workload sizes. Use the same machine,
build options and environment for meaningful comparisons.

The change is `(baseline - current) / baseline * 100` using unrounded medians.
Positive values mean less time elapsed. A zero baseline displays `n/a`.

## Individual benchmarks and smoke tests

Run one benchmark with a release build:

```text
cieto benchmarks/bench_arithmetic_loop.cies
```

The default mode performs one untimed warmup followed by five measured runs in
the same VM. Each measured run emits one JSON line:

```json
{"benchmark":"arithmetic_loop","mode":"steady","size":3000000,"iteration":1,"elapsed_us":12345,"verified":true}
```

Run the fast correctness suite with:

```text
cieto benchmarks/smoke.cies --smoke
```

Smoke mode uses reduced workload sizes, skips warmup, and runs each case once.
CTest runs this mode as a correctness check. It does not compare timings or use
performance thresholds. Both optimized and `--no-opt` execution are checked.

## Short process pipelines

This standalone benchmark uses the child executable from a build with tests
enabled. Run the following from the repository root on Linux.

```sh
build/release/cieto benchmarks/bench_pipeline.cies build/release/cieto_process_stdio_child
```

On Windows use the corresponding executables from the Windows build.

```powershell
build/release-windows/cieto.exe benchmarks/bench_pipeline.cies build/release-windows/cieto_process_stdio_child.exe
```

Each measured iteration runs 16 two-stage pipelines in one VM. Both stage
statuses, the final output and each stderr stream must match. Divide
`elapsed_us` by `size` for the average time per pipeline within the iteration.
Insert `--smoke` before the child path for a single verified pipeline. Keep these
results separate from the interpreter suite because they include OS process
creation, pipe I/O and child exit handling.
