#ifndef CIETO_H
#define CIETO_H

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct VM CieVM;
typedef struct CieCall CieCall;
typedef struct CieHandle CieHandle;
typedef struct CieModule CieModule;

typedef enum CieValueType{
    CIE_VALUE_NULL = 0,
    CIE_VALUE_BOOL,
    CIE_VALUE_NUMBER,
    CIE_VALUE_STRING,
    CIE_VALUE_OTHER,
    CIE_VALUE_HANDLE,
    CIE_VALUE_ARGV
} CieValueType;

typedef struct CieString{
    const char* data;
    size_t length;
} CieString;

typedef struct CieValue{
    CieValueType type;

    union{
        bool boolean;
        double number;
        CieString string;
        const CieHandle* handle;
        struct{
            char* const* values;
            int count;
        } argv;
    }as;
} CieValue;

typedef void (*CieWriteFunc)(const char* text, size_t length, void* userData);
typedef void (*CieNativeFunc)(CieCall* call, void* userData);

/* Run a script in a fresh VM with the standard streams. Pass only the extra
 * arguments, or 0, NULL. os.argv[0] is path. Returns 0 on completion, the
 * script's os.exit code, or 2 on failure. Never exits the host process. */
int cie_run_file(const char* path, int argc, char* const* argv);

/*
 * Result of a public Cieto API operation
*/

typedef enum CieStatus{
    CIE_STATUS_OK = 0,
    CIE_STATUS_COMPILE_ERROR,
    CIE_STATUS_RUNTIME_ERROR,
    CIE_STATUS_INVALID_ARGUMENT,
    CIE_STATUS_OUT_OF_MEMORY,
    CIE_STATUS_UNSUPPORTED_TYPE,
    CIE_STATUS_NOT_FOUND
} CieStatus;

/* In a function returning CieStatus, propagate the first error. The expression
 * runs once. Release any resources you own before an early return is possible. */
#define CIE_TRY(expr) do { \
    CieStatus cie_try_status_ = (expr); \
    if(cie_try_status_ != CIE_STATUS_OK) return cie_try_status_; \
} while(0)

CieValue cie_value_null(void);
CieValue cie_value_bool(bool value);
CieValue cie_value_number(double value);

/*
 * Creates a string argument without taking ownership of data. cie_vm_call()
 * copies the bytes into the VM, so data only needs to remain valid until that
 * call returns. A NULL pointer is accepted only when length is zero. Embedded
 * null bytes are supported.
 */
CieValue cie_value_string(const char* data, size_t length);

/* Borrow argc non-null strings through the call, which copies them into one
 * Cieto List. An empty list accepts 0, NULL. */
CieValue cie_argv(int argc, char* const* argv);

/* Construct arguments and keys inline so constant paths can be folded by the host. */
static inline CieValue cie_null(void){
    CieValue value = {CIE_VALUE_NULL, {false}};
    return value;
}

static inline CieValue cie_bool(bool flag){
    CieValue value = {CIE_VALUE_BOOL, {flag}};
    return value;
}

static inline CieValue cie_num(double number){
    CieValue value = {CIE_VALUE_NUMBER, {false}};
    value.as.number = number;
    return value;
}

/* Borrow exactly length bytes, including any embedded nulls. */
static inline CieValue cie_strn(const char* data, size_t length){
    CieValue value = {CIE_VALUE_STRING, {false}};
    value.as.string.data = data;
    value.as.string.length = length;
    return value;
}

/* A NULL pointer passes Cieto null. */
static inline CieValue cie_str(const char* text){
    return text ? cie_strn(text, strlen(text)) : cie_null();
}

/* Borrow a live handle for a call in the same VM. */
static inline CieValue cie_ref(const CieHandle* handle){
    CieValue value = {CIE_VALUE_HANDLE, {false}};
    value.as.handle = handle;
    return value;
}

#ifndef __cplusplus
/* Pass one or more CieValue arguments inline wherever a call takes count, args.
 * For example, cie_module_call(path, "base", CIE_ARGS(cie_str(file)), &out).
 * The sizeof operand is unevaluated. Use 0, NULL for a call without arguments. */
#define CIE_ARGS(...) \
    (int)(sizeof((const CieValue[]){__VA_ARGS__}) / sizeof(CieValue)), \
    (const CieValue[]){__VA_ARGS__}
#endif

/*
 * Creates a new Cieto virtual machine.
 * The VM is created without script command-line arguments.
 * Returns NULL when storage for the VM cannot be allocated.
*/

CieVM* cie_vm_create(void);

/*
 * Destroys a VM created by cie_vm_create() and all its remaining handles.
 * Passing NULL is allowed and has no effect.
*/
void cie_vm_destroy(CieVM* vm);

/*
 * Compiles and executes a null-terminated Cieto source string.
 * source_name identifies diagnostics and sets the directory for relative imports.
 * NULL uses "<embedded>" and the current working directory.
 * VM allocation failures are reported as CIE_STATUS_OUT_OF_MEMORY.
 * After that status, the VM may be destroyed but must not be used for further execution.
*/
CieStatus cie_vm_eval(
    CieVM* vm,
    const char* source,
    const char* source_name
);

/*
 * Sets the output function for the VM.
 * The userData pointer is passed to the output function.
*/
void cie_vm_set_output(CieVM* vm, CieWriteFunc func, void* userData);

/*
 * Sets the error output function for the VM.
 * The userData pointer is passed to the error output function.
 * Do not reenter the same VM from the callback. Rejected calls leave
 * the diagnostic being written intact.
*/
void cie_vm_set_error_output(CieVM* vm, CieWriteFunc func, void* userData);

/*
 * Registers a host-provided native function as a Cieto global.
 * Keep the borrowed user_data valid for as long as the function can be called.
 * During a callback, evaluating code, importing modules, reading members or collections,
 * calling functions or registering functions on that VM returns CIE_STATUS_RUNTIME_ERROR.
*/
CieStatus cie_vm_register_native(
    CieVM* vm,
    const char* name,
    CieNativeFunc function,
    void* user_data
);

/*
 * Calls a global Cieto function. Pass NULL for result to discard the value.
 * A normal result is null, a boolean, a number or a borrowed string. Its
 * string bytes last until the next host call, member read or collection read (including
 * their rooted forms) on this VM or VM destruction. Evaluation and GC are safe.
 * Other results return CIE_STATUS_UNSUPPORTED_TYPE. Use the rooted form
 * below to keep any result, including a collection, instance or closure.
*/
CieStatus cie_vm_call(
    CieVM* vm,
    const char* name,
    int argCount,
    const CieValue* args,
    CieValue* result
);

/*
 * The rooted calls require a result pointer. On success, *result owns one
 * handle to the original value, valid across calls and garbage collection.
 * On failure, *result is NULL. A previous handle in *result is not released.
 * Release each handle once or let VM destruction reclaim it. Copying
 * a pointer or a CieValue does not create a new handle.
 */
CieStatus cie_vm_call_rooted(
    CieVM* vm,
    const char* name,
    int argCount,
    const CieValue* args,
    CieHandle** result
);

/* Invoke a callable handle in its owning VM using the same result rules. */
CieStatus cie_handle_call(
    const CieHandle* callee,
    int argCount,
    const CieValue* args,
    CieValue* result
);

CieStatus cie_handle_call_rooted(
    const CieHandle* callee,
    int argCount,
    const CieValue* args,
    CieHandle** result
);

/* Import a built-in module or script. Relative paths use the working directory.
 * The VM owns the cached module until destruction. No release is needed.
 * This sets *module to NULL on failure and never adds a global binding. */
CieStatus cie_vm_import(CieVM* vm, const char* spec, CieModule** module);

/* Both reads require an output pointer. The rooted form can keep any value,
 * including a function for later use with cie_handle_call(). */
CieStatus cie_module_get(CieModule* module, const char* name, CieValue* result);
CieStatus cie_module_get_rooted(CieModule* module, const char* name, CieHandle** result);

/* Call a member directly. Arguments and results follow the cie_vm_call rules. */
CieStatus cie_module_call(
    CieModule* module, const char* name, int argCount, const CieValue* args, CieValue* result
);
CieStatus cie_module_call_rooted(
    CieModule* module, const char* name, int argCount, const CieValue* args, CieHandle** result
);

/* Number of elements in a List or entries in a Map. Does not borrow a result. */
CieStatus cie_size(const CieHandle* collection, int* count);

/* Read one or more keys from a List or Map without retaining intermediate values.
 * For example, cie_get(report, CIE_ARGS(cie_str("checks"), cie_num(-1)), &out).
 * Lists accept integer indices (negative from the end). Maps accept strings,
 * signed 64-bit integer numbers, booleans and null. A missing key or index
 * returns CIE_STATUS_NOT_FOUND. A stored null is a successful read.
 * Both reads require an output pointer and follow the module result rules. */
CieStatus cie_get(
    const CieHandle* root, int keyCount, const CieValue* keys, CieValue* result
);
CieStatus cie_get_rooted(
    const CieHandle* root, int keyCount, const CieValue* keys, CieHandle** result
);

/* Accepts NULL. All copies of the handle become invalid on release. */
void cie_handle_release(CieHandle* handle);

/*
 * Returns the number of arguments passed by the Cieto script.
*/
int cie_call_arg_count(const CieCall* call);

/*
 * Returns the public type of an argument.
 * Invalid indexes return CIE_VALUE_OTHER.
*/
CieValueType cie_call_arg_type(const CieCall* call, int index);

bool cie_call_get_bool(
    const CieCall* call,
    int index,
    bool* result
);

bool cie_call_get_number(
    const CieCall* call,
    int index,
    double* result
);

/*
 * Returns a borrowed string pointer.
 * The returned pointer belongs to the VM and must not be freed.
 * It is valid only during the native function call.
*/
const char* cie_call_get_string(
    const CieCall* call,
    int index,
    size_t* length
);

void cie_call_return_null(CieCall* call);

void cie_call_return_bool(CieCall* call, bool value);

void cie_call_return_number(CieCall* call, double value);

/*
 * Copies the supplied string into the Cieto VM.
*/
void cie_call_return_string(
    CieCall* call,
    const char* value,
    size_t length
);

/*
 * Stops the current Cieto call with a runtime error.
 */
void cie_call_error(CieCall* call, const char* message);

/*
 * Returns the most recent compilation or runtime error message.
 * Returns NULL if vm is NULL or no error message is currently available.
 * The returned pointer is owned by the VM and must not be freed.
 * It remains valid until the next API operation that updates the error or VM destruction.
*/
const char* cie_vm_last_error(const CieVM* vm);

/* Report the status of the preceding operation through the VM's error output.
 * A success or an already emitted diagnostic produces no additional output. */
void cie_vm_report_error(CieVM* vm, CieStatus status);

/*
 * Returns a static human-readable name for a status value.
 * The returned string must not be freed.
*/
const char* cie_status_string(CieStatus status);

#ifdef __cplusplus
}
#endif

#endif
