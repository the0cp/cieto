# Changelog

This file records user-visible changes to Cieto.

## Unreleased

### Added

- `io.stdin` reads standard input as a file. `io.eprint(value)` writes to stderr.
- `cieto --unbuffered` sends stdout to the next command without waiting for the buffer to fill.
- `json.tryDecode(text)` returns a value or a parse error with a byte offset, so a script can continue reading.

### Changed

- JSON integers up to 15 digits skip the floating-point parser.
- A `for` loop without an increment jumps straight back to its condition.
- On Windows, `fs.open` preserves bytes in the default mode, `r`, `w`, `a` and their `+` variants. Use `rt` or `wt` for Windows text conversion.

### Fixed

- `break` exits the innermost `while` loop. Finished loops no longer count towards the nesting limit.
- Leaving an inner loop keeps captured variables in the outer loop live.
- File iteration, `readLine()` and `fs.rlines()` keep long lines intact and preserve embedded NUL and carriage return bytes. They strip only LF and CRLF line endings.
- Passing `NULL` to `cie_vm_set_output` restores stdout for the entire printed value.
- The CLI reports failed writes to stdout when a script has an output stream.

## 0.6.0 - 2026-12-31

### Added

- `cieto --check` compiles one or more files without running them. Add `--json` for one diagnostic per line.
- Runtime errors include a stack trace with file names and line numbers across modules.
- `process.run()` sets `started` so callers can tell a missing program from one that exited with code 127.
- `maxCaptureBytes` limits each captured stream in `process.run()` and `process.pipeline()`. The result flags any truncated output.
- `cie_run_file` runs a script with its arguments and returns its exit code to C. The [check runner](../examples/embedding/README.md#retryc) uses the same script from C and the CLI.
- C hosts can import modules, read members, call functions and keep values alive with `CieHandle`.
- `cie_get` reads a nested List or Map in one call. `cie_size` counts entries and `cie_get_rooted` keeps a child alive independently.
- `CIE_ARGS` and short constructors simplify C calls. `cie_argv` passes an entire argument vector as one List.
- `CIE_TRY` propagates a failed status. `cie_vm_report_error` prints a diagnostic only if the VM hasn't already sent it.

### Changed

- Small pre-sized Lists share one allocation with their elements. Empty Lists still allocate storage on the first push.
- String concatenation writes directly into the result. A multi-value `List.push()` grows the buffer at most once.
- The VM keeps the first registers next to its state, so short scripts touch fewer memory pages.
- The collector clears marks during sweeping and skips callback dispatch on allocation.
- The `%` operator uses one subtraction when the divisor fits exactly once.
- The MinGW CLI runs without a separate `libwinpthread-1.dll`.
- C calls prepare arguments directly on the VM stack.
- Process capture reads larger blocks on POSIX and Windows.
- `BUILD_TESTING=OFF` skips tests and examples by default. Build individual examples with the `cieto_embed_*` targets.
- C sources now live under `src/`. The public header remains at `include/cieto.h`.
- Moved `bench.cies` to `benchmarks/bench.cies`. Run the suite from the repository
  root with `cieto benchmarks/bench.cies run`.
- The manual and logo files now live under `docs/` in the repository and in
  installed documentation. The full GPL text is in `LICENSE`.

### Fixed

- String `find()`, `split()` and `replace()` handle embedded NUL bytes.
- Cieto rejects source files containing a NUL byte before executing any code.
- On POSIX, interrupting a timed command cleans up its process group. A closed stderr reader no longer hides launch failures.
- Imports in functions bind the correct local. Failed initializers stay failed, and `./gc` no longer shares a cache entry with the built-in `gc`.
- Closures keep captured locals after VM recovery. NaN values from C no longer collide with internal value tags.
- Native and error callbacks reject attempts to reenter the same VM. Error callbacks preserve the original diagnostic.
- The standalone CMake example searches `lib` and `lib64` and links the thread library on Unix.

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
