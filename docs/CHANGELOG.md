# Changelog

This file records user-visible changes to Cieto.

## Unreleased

### Changed

- C sources now live under `src/`. The public header remains at `include/cieto.h`.
- Moved `bench.cies` to `benchmarks/bench.cies`. Run the suite from the repository
  root with `cieto benchmarks/bench.cies run`.
- The manual and logo files now live under `docs/` in the repository and in
  installed documentation. The full GPL text is in `LICENSE`.

## 0.5.0 - 2026-12-27

### Added

- `process.pipeline()` connects argument lists with OS pipes, returns the final
  stdout and each stage's status and stderr, and applies one timeout to all stages.
- `json.decode()` and `json.encode()` read and write JSON values.
- `fs.copy()`, `fs.move()` and `fs.stat()` support file management scripts.
- `build.cies` runs repository tasks and `bench.cies` compares saved benchmark runs.

### Changed

- Call frames share a growable stack for `defer`. Each frame retains its own
  limit and reverse execution order.
- Fixed-layout instances now store their fields alongside the object header.
- Captured process output can reuse its read buffer as a VM string. Linux
  pipelines can wake on child exit after the streams close when pidfds are available.

### Performance

- Compared with 0.4.0, the GC churn benchmark took 24.1% less time on Linux
  and 26.2% less on Windows. Object dispatch took 16.5% and 16.4% less time,
  respectively. See the [benchmark results](../benchmarks/RESULTS.md).

### Fixed

- Global and module value arrays now grow only when full. Bytecode line data
  uses one entry per instruction and releases its full allocation from GC accounting.
- Increment and decrement preserve the receiver and key when updating fields
  and indexed values. Local postfix updates need fewer register moves.

## 0.4.0 - 2026-11-27

### Breaking changes

- `print` is now a regular prelude function. Replace `print value;` with
  `print(value);`.
- The public `CieValue` layout now includes string values. Applications that
  link against the embedding API must be rebuilt against the 0.4.0 headers.

### Added

- `process.run()` accepts binary-safe string `stdin` and closes the input pipe
  after all bytes are written.
- `process.run()` supports independent `stdout` and `stderr` modes:
  `"capture"`, `"inherit"`, and `"discard"`.
- The embedding API accepts string arguments and exposes VM-managed string
  results with explicit lengths.

### Changed

- Process timeouts continue to terminate the managed Windows Job or POSIX
  process group while stdin and captured output are active.
- Script tests run directly through CTest in both optimized and non-optimized
  modes.

### Fixed

- Embedded VMs report host-visible failures without allowing script execution
  to terminate the host process.
- Process stream setup now handles closed POSIX standard descriptors and
  missing Windows standard handles without corrupting resource ownership.
- Process launch errors follow the configured stderr mode consistently on
  Windows and POSIX.

## 0.3.0 - 2026-09-27

- Added fixed class field layouts and cached method dispatch.
- Improved string concatenation and added `StringBuilder`.
