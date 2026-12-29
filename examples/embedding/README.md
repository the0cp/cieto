# Embedding examples

These examples show how to use Cieto as an embedded scripting VM from C.

- `basic.c`: create a VM and evaluate Cieto source code.
- `native_function.c`: expose a C function to Cieto.
- `call_script.c`: call a Cieto function from C and let the Cieto function call back into C.
- [handles.c](handles.c) keeps a List after releasing its parent Map.
- [retry.c](retry.c) runs [a check script](../checks/run.cies) with the host's arguments.

## `basic.c`

Creates a VM, evaluates a Cieto source string, and destroys the VM.

```sh
cmake --build --preset debug --target cieto_embed_basic
./build/debug/cieto_embed_basic
```

## `native_function.c`

Registers a C function and calls it from Cieto.

```c
cie_vm_register_native(vm, "hostAdd", hostAdd, NULL);
```

Cieto can then call it as a normal function:

```javascript
print(hostAdd(20, 22));
```

## `call_script.c`

Loads a Cieto function and calls it from C. The Cieto function calls back into a native C function.

This demonstrates the full embedding loop:

```text
C -> Cieto -> C -> Cieto -> C
```

## `handles.c`

`cie_get_rooted` keeps the failure list alive after the report is released. The example reads each name with `cie_get` and prints `lexer` and `parser`.

```sh
cmake --build --preset debug --target cieto_embed_handles
./build/debug/cieto_embed_handles
```

## `retry.c`

The host calls `cie_run_file` with the same script and arguments as the CLI. [workflow.cies](../checks/workflow.cies) runs each check with a three-second timeout and prints one JSON report.

```sh
cmake --build --preset debug --target cieto cieto_embed_retry
tool=./build/debug/cieto
"$tool" examples/checks/run.cies "$tool" examples/tour.cies examples/modules/main.cies > build/debug/checks.json
CIETO_CHECK_LOG=build/debug/checks.log ./build/debug/cieto_embed_retry --retry missing.cies "$tool" examples/tour.cies missing.cies
```

The last command intentionally fails. It runs `tour.cies` once and retries only the first failed check named `missing.cies`. Set `CIETO_CHECK_LOG` to append up to 64 KiB per stream for each failed attempt.

The last attempt counts. Exit codes are 0 for success, 1 for a remaining failure and 64 for bad arguments. The host returns 2 for file or VM errors.

## `external-cmake/`

A minimal standalone CMake project that links against an installed `libcieto.a`.

After installing Cieto into a local prefix, configure it with:

```sh
cmake -S examples/embedding/external-cmake -B build/external-cieto -DCIETO_ROOT=/path/to/cieto/install
cmake --build build/external-cieto
```

On Windows PowerShell, for a local debug install:

```powershell
cmake -S .\examples\embedding\external-cmake -B .\build\external-cieto -DCIETO_ROOT="$PWD\install-debug"
cmake --build .\build\external-cieto
.\build\external-cieto\embed_app.exe
```

## Source names

The third argument of `cie_vm_eval()` is a diagnostic name:

```c
cie_vm_eval(vm, source, "<script>");
```

It does not need to be a real file. It is used in error messages.

