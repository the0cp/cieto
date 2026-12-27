<h1 align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/cieto-horizontal-dark.svg">
    <img src="docs/assets/cieto-horizontal.svg" width="310" alt="Cieto">
  </picture>
</h1>

<p align="center">
  <a href="docs/manual.md">Manual</a> ·
  <a href="examples/">Examples</a> ·
  <a href="#building">Build</a> ·
  <a href="#embedding-cieto-in-c">C API</a> ·
  <a href="https://github.com/the0cp/cieto/blob/master/benchmarks/RESULTS.md">Benchmarks</a>
</p>

Cieto is a compact C-family scripting language for embedding in applications, chaining command-line tools, and writing glue code for AI agents.
The compiler and register-based virtual machine are written entirely in C.

Cieto takes its name from Latin *ciētō*, a future imperative form of *cieō* (“to set in motion”).

## Features

- Register-based bytecode VM
- REPL
- Functions and closures
- Classes and methods
- Modules
- Lists, maps, strings, and slicing
- Small standard library
- Direct process execution and pipelines with configurable I/O and timeouts
- JSON encoding and decoding
- Manual and automatic garbage collection

## What it looks like

```javascript
# A tiny Cieto demo:

import "process";

func slug(s) {
    return s.trim().lower().replace(" ", "-");
}

func badge(s) {
    return "[" + s + "]";
}

func makeCounter(prefix) {
    var n = 0;

    return func(name) {
        n++;
        return "${prefix}-${n}: ${name}";
    };
}

var next = makeCounter("demo");
var topics = [" Register VM ", " Pipe Operator ", " Path Join "];

for (var topic : topics) {
    var name = topic |> slug |> badge;
    print(next(name));
}

var sample = "examples" / "data" / "sample.txt";
print("path: ${sample}");
print("slice: ${"register-vm"[0:8]}, reverse: ${"Cieto"[::-1]}");

var quoted = process.run({
    "argv": ["cieto", "examples/argv_echo.cies", "declarative"],
    "cwd": ".",
    "env": {"MODE": "release"},
    "timeout": 5
});
print(quoted["stdout"]);

$> echo hello from the host shell
print("shell exit code = ${_exit_code}");
```

## Examples

Run the scripts in [`examples/`](examples/) from the repository root.

```sh
./build/debug/cieto examples/tour.cies
./build/debug/cieto examples/file_indexer.cies
./build/debug/cieto examples/git_shortlog.cies
./build/debug/cieto examples/modules/main.cies
# ...
```

## Building

Building Cieto requires GCC and CMake 3.21 or newer. The VM uses GCC's computed goto extension for bytecode dispatch. On Windows, you can install GCC through MinGW-w64, Chocolatey, or MSYS2.

Clone the repo:

```sh
git clone --recursive https://github.com/the0cp/cieto.git
cd cieto
```

If the repository was cloned without `--recursive`, initialize its dependencies with `git submodule update --init --recursive`.

Configure and build a debug version:

```sh
cmake --preset debug
cmake --build --preset debug
```

Configure and build a release version:

```sh
cmake --preset release
cmake --build --preset release
```

On Windows:

```sh
cmake --preset release-windows
cmake --build --preset release-windows
```

The executable is generated under the corresponding build directory, for example:

```text
build/debug/cieto
build/release/cieto
build/release-windows/cieto.exe
```

### Running repository tasks

With Cieto 0.4.0 or later on your PATH, run these commands from the repository root.
On Windows, use an installed copy or a copy outside the build directory so the linker can replace the executable.

```sh
cieto build.cies build
cieto build.cies test
cieto build.cies bench --smoke
cieto build.cies bench
cieto build.cies package
```

`build` configures and builds the `release` preset on Linux or `release-windows` on Windows.
Run it again after changing sources. The other tasks use the existing build.
`test` runs CTest. `bench` prints one JSON record per iteration, with one iteration per benchmark in smoke mode.
`package` uses CPack and the project's install rules to create a ZIP and SHA-256 checksum in `dist/`.

## Installing

Install Cieto to your local user prefix:

```sh
cmake --preset release
cmake --build --preset release
cmake --install build/release --prefix ~/.local
```

Make sure `~/.local/bin` is in your PATH:

```sh
export PATH="$HOME/.local/bin:$PATH"
```

Then run Cieto from anywhere.

To install system-wide:

```sh
sudo cmake --install build/release
```

## Embedding Cieto in C

Cieto can also be used as an embedded scripting VM inside a C program. The host program owns a `CieVM`, loads Cieto source code, registers native C functions, calls Cieto functions, and can capture script output and runtime errors.

A minimal embedded program looks like this:

```c
#include <stdio.h>
#include <cieto.h>

int main(void){
    CieVM* vm = cie_vm_create();

    if(vm == NULL){
        return 1;
    }

    CieStatus status = cie_vm_eval(vm,
        "func add(a, b){ return a + b; }\n",
        "<embedded>"
    );

    if(status != CIE_STATUS_OK){
        fprintf(stderr, "%s\n", cie_vm_last_error(vm));
        cie_vm_destroy(vm);
        return 1;
    }

    CieValue args[] = {
        cie_value_number(20),
        cie_value_number(22)
    };

    CieValue result;
    status = cie_vm_call(vm, "add", 2, args, &result);

    if(status == CIE_STATUS_OK && result.type == CIE_VALUE_NUMBER){
        printf("%.14g\n", result.as.number);
    }

    cie_vm_destroy(vm);
    return status == CIE_STATUS_OK ? 0 : 1;
}
```

The third argument of `cie_vm_eval()` is a diagnostic source name. It does not need to be a real file path; names like `"<embedded>"` or `"<plugin>"` are useful for error messages.

The embedding API currently supports these core operations:

- `cie_vm_create()` / `cie_vm_destroy()` for VM lifetime management
- `cie_vm_eval()` for loading Cieto source code
- `cie_vm_register_native()` for exposing C functions to Cieto
- `cie_vm_call()` for calling global Cieto functions from C
- `cie_vm_set_output()` and `cie_vm_set_error_output()` for capturing `print` output and runtime error output
- `cie_vm_last_error()` for reading the latest compile, runtime, or allocation error

See the [embedding examples](examples/embedding/README.md) for complete C programs.

### Linking against an installed libcieto

After installation, an external C program can include `cieto.h` and link against `libcieto.a`:

```sh
gcc main.c -I /path/to/cieto/include -L /path/to/cieto/lib -lcieto -lm -o embed_app
```

On Windows with MinGW, the command is the same except paths usually point to the local install prefix, for example:

```powershell
gcc .\main.c `
    -I .\install-debug\include `
    -L .\install-debug\lib `
    -lcieto `
    -lm `
    -o .\embed_app.exe
```

## Testing

Run the test suite with *CTest*:

```sh
ctest --preset debug --output-on-failure
```

or for release:

```sh
ctest --preset release --output-on-failure
```

On Windows:

```powershell
ctest --preset release-windows --output-on-failure
```

CTest covers the script suite in optimized and `--no-opt` modes, embedding API tests, frontend/compiler checks, numeric semantics, and benchmark smoke tests. Compiler optimizations must preserve stdout, stderr, exit status, and runtime behavior.

In the [Linux pipeline benchmark](https://github.com/the0cp/cieto/blob/master/benchmarks/RESULTS.md#linux-process-pipelines), 100 Cieto processes each counted 1 MiB with `head | wc -c`.
After the commands exited, the 100 processes holding the results had a combined proportional set size (PSS) of 16.19 MiB.

## Usage

Run the interactive REPL:

```sh
cieto
```

Run a script:

```sh
cieto path/to/script.cies
```

Run a script without compiler optimizations:

```sh
cieto --no-opt path/to/script.cies
```

Dump bytecode:

```sh
cieto --dump path/to/script.cies
cieto --no-opt --dump path/to/script.cies
```

Cieto scripts can also be executed directly with a Unix shebang:

```sh
#!/usr/bin/env cieto

print("hello from Shebang");
```

Make it executable and run it:

```sh
chmod +x hello.cies
./hello.cies
```

See the [manual](docs/manual.md) for language syntax, built-in functions, and examples.

## License

This project is distributed under the [GNU GPL v3](LICENSE).
