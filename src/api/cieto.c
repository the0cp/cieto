#include "cieto.h"

#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "file.h"
#include "global_env.h"
#include "mem.h"
#include "object.h"
#include "value.h"
#include "vm.h"

struct CieCall{
    VM* vm;
    int argCount;
    Value* args;
    Value result;
};

static CieStatus mapInterpreterStatus(InterpreterStatus status){
    switch(status){
        case VM_OK:
        case VM_SCRIPT_EXIT:
            return CIE_STATUS_OK;
        case VM_COMPILE_ERROR:
            return CIE_STATUS_COMPILE_ERROR;
        case VM_RUNTIME_ERROR:
            return CIE_STATUS_RUNTIME_ERROR;
        case VM_OUT_OF_MEMORY:
            return CIE_STATUS_OUT_OF_MEMORY;
    }

    return CIE_STATUS_RUNTIME_ERROR;
}

static Value callHostFunc(VM* vm, int argCount, Value* args){
    Value callee = args[-1];
    // the callee is stored immediately before the first arg

    if(!IS_CFUNC(callee)){
        runtimeError(vm, "Invalid host function call.");
        return NULL_VAL;
    }

    ObjectCFunc* func = AS_CFUNC_OBJECT(callee);

    if(func->hostFunc == NULL){
        runtimeError(vm, "Host function callback is not available.");
        return NULL_VAL;
    }

    CieCall call = {
        .vm = vm,
        .argCount = argCount,
        .args = args,
        .result = NULL_VAL
    };

    func->hostFunc(&call, func->userData);

    return call.result;
}

static bool isValidArgIndex(const CieCall* call, int index){
    return call != NULL && index >= 0 && index < call->argCount;
}

static void setCallResult(CieCall* call, Value value){
    if(call == NULL){
        return;
    }

    call->result = value;
}

static CieStatus setApiError(CieVM* vm, CieStatus status, const char* message){
    if(vm != NULL && vm->reportState != DIAG_REPORTING){
        vm->reportState = DIAG_UNREPORTED;
        snprintf(vm->lastError, sizeof(vm->lastError), "%s", message);
    }
    return status;
}

static CieStatus checkHostEntry(CieVM* vm){
    if(vm == NULL){
        return CIE_STATUS_INVALID_ARGUMENT;
    }
    if(vm->errorStatus == VM_OUT_OF_MEMORY){
        return CIE_STATUS_OUT_OF_MEMORY;
    }
    // A callback can run without script frames. Preserve the outer call's diagnostic.
    if(vm->errorTarget != NULL || vm->reportState == DIAG_REPORTING){
        return CIE_STATUS_RUNTIME_ERROR;
    }
    vm->lastError[0] = '\0';
    vm->reportState = DIAG_UNREPORTED;
    return CIE_STATUS_OK;
}

static bool validString(CieString string){
    return string.length <= INT_MAX && (string.data != NULL || string.length == 0);
}

// Some host NaN payloads overlap the VM's object and scalar tags.
static Value hostNumber(double number){
    Value value = NUM_VAL(number);
    return IS_NUM(value) ? value : NUM_VAL(NAN);
}

static CieStatus toInternalValue(
    VM* vm,
    const CieValue* publicValue,
    Value* internalValue
){
    switch(publicValue->type){
        case CIE_VALUE_NULL:
            *internalValue = NULL_VAL;
            return CIE_STATUS_OK;
        case CIE_VALUE_BOOL:
            *internalValue = BOOL_VAL(publicValue->as.boolean);
            return CIE_STATUS_OK;
        case CIE_VALUE_NUMBER:
            *internalValue = hostNumber(publicValue->as.number);
            return CIE_STATUS_OK;
        case CIE_VALUE_STRING:{
            if(!validString(publicValue->as.string)){
                return setApiError(vm, CIE_STATUS_INVALID_ARGUMENT,
                    "String arguments require non-null data and a supported length.");
            }

            const char* data = publicValue->as.string.data;
            if(data == NULL){
                data = "";
            }

            ObjectString* string = copyString(
                vm,
                data,
                (int)publicValue->as.string.length
            );
            *internalValue = OBJECT_VAL(string);
            return CIE_STATUS_OK;
        }
        case CIE_VALUE_HANDLE:{
            const CieHandle* handle = publicValue->as.handle;
            if(handle == NULL || handle->vm != vm){
                return setApiError(vm, CIE_STATUS_INVALID_ARGUMENT,
                    "Expected a handle from this VM.");
            }
            *internalValue = handle->value;
            return CIE_STATUS_OK;
        }
        case CIE_VALUE_ARGV:{
            int count = publicValue->as.argv.count;
            char* const* values = publicValue->as.argv.values;
            if(count < 0 || (count > 0 && values == NULL) || (size_t)count > SIZE_MAX / sizeof(Value)){
                return setApiError(vm, CIE_STATUS_INVALID_ARGUMENT, "Invalid argv count or array.");
            }

            ObjectList* list = newList(vm);
            push(vm, OBJECT_VAL(list));
            if(count > 0){
                list->items = GROW_ARRAY(vm, Value, NULL, 0, count);
                list->capacity = count;
            }
            for(int i = 0; i < count; i++){
                const char* text = values[i];
                size_t len = text != NULL ? strlen(text) : 0;
                if(text == NULL || len > INT_MAX){
                    pop(vm);
                    return setApiError(vm, CIE_STATUS_INVALID_ARGUMENT, "Expected a valid argv string.");
                }
                // Only expose initialized entries if copying the next string triggers GC.
                ObjectString* item = copyString(vm, text, (int)len);
                list->items[list->count++] = OBJECT_VAL(item);
            }
            *internalValue = pop(vm);
            return CIE_STATUS_OK;
        }
        case CIE_VALUE_OTHER:
        default:
            return setApiError(vm, CIE_STATUS_UNSUPPORTED_TYPE,
                "Arguments contain unsupported value types.");
    }
}

static CieStatus fromInternalValue(VM* vm, Value internalValue, CieValue* publicValue){
    if(IS_NULL(internalValue)){
        *publicValue = cie_value_null();
        return CIE_STATUS_OK;
    }

    if(IS_BOOL(internalValue)){
        *publicValue = cie_value_bool(AS_BOOL(internalValue));
        return CIE_STATUS_OK;
    }

    if(IS_NUM(internalValue)){
        *publicValue = cie_value_number(AS_NUM(internalValue));
        return CIE_STATUS_OK;
    }

    if(IS_STRING(internalValue)){
        ObjectString* string = AS_STRING(internalValue);

        vm->apiResult = internalValue;
        publicValue->type = CIE_VALUE_STRING;
        publicValue->as.string.data = string->chars;
        publicValue->as.string.length = (size_t)string->length;
        return CIE_STATUS_OK;
    }

    publicValue->type = CIE_VALUE_OTHER;
    return setApiError(vm, CIE_STATUS_UNSUPPORTED_TYPE,
        "Use a rooted result for this Cieto value.");
}

CieValue cie_value_null(void){
    return cie_null();
}

CieValue cie_value_bool(bool value){
    return cie_bool(value);
}

CieValue cie_value_number(double value){
    return cie_num(value);
}

CieValue cie_value_string(const char* data, size_t length){
    return cie_strn(data, length);
}

CieValue cie_argv(int argc, char* const* argv){
    return (CieValue){.type = CIE_VALUE_ARGV, .as.argv = {argv, argc}};
}

static CieHandle* retainValue(CieVM* vm, Value value){
    CieHandle* handle = GROW_ARRAY(vm, CieHandle, NULL, 0, 1);
    *handle = (CieHandle){.vm = vm, .value = value, .next = vm->handles};
    if(vm->handles != NULL){
        vm->handles->prev = handle;
    }
    vm->handles = handle;
    return handle;
}

void cie_handle_release(CieHandle* handle){
    if(handle == NULL){
        return;
    }

    if(handle->prev == NULL){
        handle->vm->handles = handle->next;
    }else{
        handle->prev->next = handle->next;
    }
    if(handle->next != NULL){
        handle->next->prev = handle->prev;
    }
    FREE_ARRAY(handle->vm, CieHandle, handle, 1);
}

CieVM* cie_vm_create(void){
    CieVM* vm = malloc(sizeof(*vm));

    if(vm == NULL){
        return NULL;
    }

    if(!initVM(vm, 0, NULL)){
        freeVM(vm);
        free(vm);
        return NULL;
    }

    vm->exitPolicy = EXIT_DISABLED;

    return vm;
}

void cie_vm_destroy(CieVM* vm){
    if(vm == NULL){
        return;
    }

    while(vm->handles != NULL){
        cie_handle_release(vm->handles);
    }
    freeVM(vm);
    free(vm);
}

int cie_run_file(const char* path, int argc, char* const* argv){
    if(!path || !path[0] || argc < 0 || argc == INT_MAX || (argc && !argv) ||
       (size_t)argc + 1 > SIZE_MAX / sizeof(const char*)){
        fprintf(stderr, "Expected a script path and argument list.\n");
        return 2;
    }

    const char** args = malloc(((size_t)argc + 1) * sizeof(*args));
    if(!args){
        fprintf(stderr, "Could not allocate script arguments.\n");
        return 2;
    }
    args[0] = path;
    for(int i = 0; i < argc; i++){
        if(!argv[i]){
            fprintf(stderr, "Expected a string at argument %d.\n", i + 1);
            free(args);
            return 2;
        }
        args[i + 1] = argv[i];
    }

    CieVM* vm = cie_vm_create();
    if(!vm){
        fprintf(stderr, "Could not create Cieto VM.\n");
        free(args);
        return 2;
    }
    vm->argc = argc + 1;
    vm->argv = args;
    vm->exitPolicy = EXIT_SCRIPT;

    InterpreterStatus status = runScript(vm, path, NULL);
    int code = status == VM_OK || status == VM_SCRIPT_EXIT ? vm->exitCode : 2;
    cie_vm_destroy(vm);
    free(args);
    return code;
}

CieStatus cie_vm_eval(
    CieVM* vm,
    const char* source,
    const char* source_name
){
    CIE_TRY(checkHostEntry(vm));
    if(source == NULL){
        return setApiError(vm, CIE_STATUS_INVALID_ARGUMENT, "Expected Cieto source.");
    }

    if(source_name == NULL){
        source_name = "<embedded>";
    }

    InterpreterStatus status = interpret(vm, source, source_name);
    return mapInterpreterStatus(status);
}

int cie_call_arg_count(const CieCall* call){
    if(call == NULL){
        return 0;
    }

    return call->argCount;
}

void cie_vm_set_output(CieVM* vm, CieWriteFunc func, void* userData){
    if(vm == NULL){
        return;
    }

    vm->output.write = func;
    vm->output.userData = userData;
}

void cie_vm_set_error_output(CieVM* vm, CieWriteFunc func, void* userData){
    if(vm == NULL){
        return;
    }

    vm->errOutput.write = func;
    vm->errOutput.userData = userData;
}

CieValueType cie_call_arg_type(const CieCall* call, int index){
    if(!isValidArgIndex(call, index)){
        return CIE_VALUE_OTHER;
    }

    Value value = call->args[index];

    if(IS_NULL(value)){
        return CIE_VALUE_NULL;
    }

    if(IS_BOOL(value)){
        return CIE_VALUE_BOOL;
    }

    if(IS_NUM(value)){
        return CIE_VALUE_NUMBER;
    }

    if(IS_STRING(value)){
        return CIE_VALUE_STRING;
    }

    return CIE_VALUE_OTHER;
}

bool cie_call_get_bool(const CieCall* call, int index, bool* result){
    if(result == NULL || !isValidArgIndex(call, index)){
        return false;
    }

    Value value = call->args[index];

    if(!IS_BOOL(value)){
        return false;
    }

    *result = AS_BOOL(value);
    return true;
}

bool cie_call_get_number(const CieCall* call, int index, double* result){
    if(result == NULL || !isValidArgIndex(call, index)){
        return false;
    }

    Value value = call->args[index];

    if(!IS_NUM(value)){
        return false;
    }

    *result = AS_NUM(value);
    return true;
}

const char* cie_call_get_string(const CieCall* call, int index, size_t* length){
    if(!isValidArgIndex(call, index)){
        return NULL;
    }

    Value value = call->args[index];

    if(!IS_STRING(value)){
        return NULL;
    }

    ObjectString* string = AS_STRING(value);

    if(length != NULL){
        *length = string->length;
    }

    return string->chars;
}

void cie_call_return_null(CieCall* call){
    setCallResult(call, NULL_VAL);
}

void cie_call_return_bool(CieCall* call, bool value){
    setCallResult(call, BOOL_VAL(value));
}

void cie_call_return_number(CieCall* call, double value){
    setCallResult(call, hostNumber(value));
}

void cie_call_return_string(CieCall* call, const char* value, size_t length){
    if(call == NULL){
        return;
    }

    if(value == NULL){
        cie_call_error(call, "Host function returned a null string pointer.");
        return;
    }

    if(length > INT_MAX){
        cie_call_error(call, "Host function returned a string that is too large.");
        return;
    }

    ObjectString* string = copyString(call->vm, value, (int)length);

    setCallResult(call, OBJECT_VAL(string));
}

void cie_call_error(CieCall* call, const char* message){
    if(call == NULL){
        return;
    }

    if(message == NULL){
        message = "Host function failed.";
    }

    runtimeError(call->vm, "%s", message);

    setCallResult(call, NULL_VAL);
}

CieStatus cie_vm_register_native(CieVM* vm, const char* name, CieNativeFunc function, void* user_data){
    CIE_TRY(checkHostEntry(vm));
    if(name == NULL || name[0] == '\0' || function == NULL){
        return setApiError(vm, CIE_STATUS_INVALID_ARGUMENT, "Expected a native function and name.");
    }

    size_t nameLength = strlen(name);
    if(nameLength > INT_MAX){
        return setApiError(vm, CIE_STATUS_INVALID_ARGUMENT, "Cieto function name is too long.");
    }

    jmp_buf errorTarget;
    vm->errorTarget = &errorTarget;

    if(setjmp(errorTarget) != 0){
        vm->errorTarget = NULL;
        recover(vm);
        return mapInterpreterStatus(vm->errorStatus);
    }

    ObjectString* key = copyString(vm, name, (int)nameLength);

    // Root the key while the function object and global table may allocate.
    push(vm, OBJECT_VAL(key));

    ObjectCFunc* native = newHostCFunc(vm, callHostFunc, function, user_data);

    push(vm, OBJECT_VAL(native));

    bool success = globalSetName(vm, &vm->globals, key, OBJECT_VAL(native));

    pop(vm);
    pop(vm);

    vm->errorTarget = NULL;

    if(!success){
        return CIE_STATUS_RUNTIME_ERROR;
    }

    return CIE_STATUS_OK;
}

CieStatus cie_vm_import(CieVM* vm, const char* spec, CieModule** module){
    if(module != NULL){
        *module = NULL;
    }
    CIE_TRY(checkHostEntry(vm));
    if(spec == NULL || spec[0] == '\0' || module == NULL){
        return setApiError(vm, CIE_STATUS_INVALID_ARGUMENT, "Expected a module name and output pointer.");
    }
    size_t length = strlen(spec);
    if(length > INT_MAX){
        return setApiError(vm, CIE_STATUS_INVALID_ARGUMENT, "Module name is too long.");
    }

    jmp_buf errorTarget;
    vm->errorTarget = &errorTarget;
    if(setjmp(errorTarget) != 0){
        vm->errorTarget = NULL;
        recover(vm);
        return mapInterpreterStatus(vm->errorStatus);
    }

    ObjectString* key = copyString(vm, spec, (int)length);
    CieStatus status = mapInterpreterStatus(vmImport(vm, key, module));
    vm->errorTarget = NULL;
    if(status != CIE_STATUS_OK){
        recover(vm);
    }
    return status;
}

typedef struct{
    const char* name;
    CieModule* module;
    const CieHandle* callee;
    bool read;
} HostTarget;

// A member read stops after lookup. A call invokes the same value before returning it.
static CieStatus accessFromHost(
    CieVM* vm,
    const HostTarget* target,
    int argCount,
    const CieValue* args,
    CieValue* result,
    CieHandle** rooted
){
    if(rooted != NULL){
        *rooted = NULL;
    }
    const char* name = target->name;
    if((target->callee == NULL && (name == NULL || name[0] == '\0')) ||
       argCount < 0 || (argCount > 0 && args == NULL)){
        return setApiError(vm, CIE_STATUS_INVALID_ARGUMENT, "Invalid name or argument list.");
    }
    CIE_TRY(checkHostEntry(vm));
    assert(vm->stackTop == vm->stack);
    if(argCount >= STACK_MAX){
        return setApiError(vm, CIE_STATUS_RUNTIME_ERROR, "Stack overflow.");
    }

    jmp_buf errorTarget;
    vm->errorTarget = &errorTarget;
    if(setjmp(errorTarget) != 0){
        vm->errorTarget = NULL;
        recover(vm);
        return mapInterpreterStatus(vm->errorStatus);
    }

    CieStatus status = CIE_STATUS_OK;
    Value value;
    if(target->callee != NULL){
        value = target->callee->value;
    }else{
        size_t length = strlen(name);
        if(length > INT_MAX){
            status = setApiError(vm, CIE_STATUS_INVALID_ARGUMENT, "Cieto name is too long.");
            goto done;
        }
        CieModule* module = target->module;
        GlobalEnv* env = module != NULL ? &module->members : &vm->globals;
        if(!globalGetBytes(vm, env, name, (int)length, &value)){
            if(module != NULL){
                snprintf(vm->lastError, sizeof(vm->lastError), "Module '%s' has no member '%s'.",
                    module->name->chars, name);
            }else{
                snprintf(vm->lastError, sizeof(vm->lastError), "Global function '%s' is not defined.", name);
            }
            status = CIE_STATUS_RUNTIME_ERROR;
            goto done;
        }
    }

    // Capacity was checked once. Publish each slot to the GC before converting the next.
    *vm->stackTop++ = value;
    for(int i = 0; i < argCount; i++){
        Value arg;
        status = toInternalValue(vm, &args[i], &arg);
        if(status != CIE_STATUS_OK){
            goto done;
        }
        *vm->stackTop++ = arg;
    }

    vm->apiResult = NULL_VAL;
    if(!target->read){
        InterpreterStatus called = vmCallStack(vm, argCount);
        if(called != VM_OK){
            status = mapInterpreterStatus(called);
            recover(vm);
            goto done;
        }
    }

    // Keep the result on the stack while allocating the handle, which can trigger GC.
    assert(vm->stackTop == vm->stack + 1);
    if(rooted != NULL){
        *rooted = retainValue(vm, vm->stack[0]);
    }else if(result != NULL){
        status = fromInternalValue(vm, vm->stack[0], result);
    }

done:
    vm->errorTarget = NULL;
    vm->stackTop = vm->stack;
    return status;
}

CieStatus cie_vm_call(
    CieVM* vm, const char* name, int argCount, const CieValue* args, CieValue* result
){
    HostTarget target = {.name = name};
    return accessFromHost(vm, &target, argCount, args, result, NULL);
}

static CieStatus missingResult(CieVM* vm){
    return setApiError(vm, CIE_STATUS_INVALID_ARGUMENT, "Expected a result pointer.");
}

CieStatus cie_vm_call_rooted(
    CieVM* vm, const char* name, int argCount, const CieValue* args, CieHandle** result
){
    if(result == NULL){
        return missingResult(vm);
    }
    HostTarget target = {.name = name};
    return accessFromHost(vm, &target, argCount, args, NULL, result);
}

CieStatus cie_handle_call(
    const CieHandle* callee, int argCount, const CieValue* args, CieValue* result
){
    HostTarget target = {.callee = callee};
    return accessFromHost(callee ? callee->vm : NULL, &target, argCount, args, result, NULL);
}

CieStatus cie_handle_call_rooted(
    const CieHandle* callee, int argCount, const CieValue* args, CieHandle** result
){
    if(result == NULL){
        return missingResult(callee ? callee->vm : NULL);
    }
    HostTarget target = {.callee = callee};
    return accessFromHost(callee ? callee->vm : NULL, &target, argCount, args, NULL, result);
}

CieStatus cie_module_get(CieModule* module, const char* name, CieValue* result){
    if(result == NULL){
        return missingResult(module ? module->vm : NULL);
    }
    HostTarget target = {.name = name, .module = module, .read = true};
    return accessFromHost(module ? module->vm : NULL, &target, 0, NULL, result, NULL);
}

CieStatus cie_module_get_rooted(CieModule* module, const char* name, CieHandle** result){
    if(result == NULL){
        return missingResult(module ? module->vm : NULL);
    }
    HostTarget target = {.name = name, .module = module, .read = true};
    return accessFromHost(module ? module->vm : NULL, &target, 0, NULL, NULL, result);
}

CieStatus cie_module_call(
    CieModule* module, const char* name, int argCount, const CieValue* args, CieValue* result
){
    HostTarget target = {.name = name, .module = module};
    return accessFromHost(module ? module->vm : NULL, &target, argCount, args, result, NULL);
}

CieStatus cie_module_call_rooted(
    CieModule* module, const char* name, int argCount, const CieValue* args, CieHandle** result
){
    if(result == NULL){
        return missingResult(module ? module->vm : NULL);
    }
    HostTarget target = {.name = name, .module = module};
    return accessFromHost(module ? module->vm : NULL, &target, argCount, args, NULL, result);
}

CieStatus cie_size(const CieHandle* collection, int* count){
    CieVM* vm = collection ? collection->vm : NULL;
    CIE_TRY(checkHostEntry(vm));
    if(count == NULL){
        return missingResult(vm);
    }

    Value value = collection->value;
    if(IS_LIST(value)){
        *count = AS_LIST(value)->count;
    }else if(IS_MAP(value)){
        *count = AS_MAP(value)->table.count;
    }else{
        return setApiError(vm, CIE_STATUS_UNSUPPORTED_TYPE, "Expected a List or Map.");
    }
    return CIE_STATUS_OK;
}

// Read string keys directly from the Map, even when the key was never interned.
static CieStatus readMap(VM* vm, HashTable* table, const CieValue* key, Value* result){
    if(key->type == CIE_VALUE_STRING){
        CieString string = key->as.string;
        if(!validString(string)){
            return setApiError(vm, CIE_STATUS_INVALID_ARGUMENT, "Invalid Map string key.");
        }
        const char* data = string.data ? string.data : "";
        int length = (int)string.length;
        uint64_t hash = hashString(data, length, vm->hash_seed);
        const Entry* entry = tableFindString(vm, table, data, length, hash);
        if(entry != NULL){
            *result = entry->value;
            return CIE_STATUS_OK;
        }
    }else{
        Value scalar;
        switch(key->type){
            case CIE_VALUE_NULL: scalar = NULL_VAL; break;
            case CIE_VALUE_BOOL: scalar = BOOL_VAL(key->as.boolean); break;
            case CIE_VALUE_NUMBER:
                if(!isIntegerNumber(key->as.number)){
                    return setApiError(vm, CIE_STATUS_INVALID_ARGUMENT, "Expected an integer Map key.");
                }
                scalar = NUM_VAL(key->as.number);
                break;
            default:
                return setApiError(vm, CIE_STATUS_INVALID_ARGUMENT, "Expected a scalar Map key.");
        }
        if(tableGet(vm, table, scalar, result)){
            return CIE_STATUS_OK;
        }
    }
    return setApiError(vm, CIE_STATUS_NOT_FOUND, "Key not found in Map.");
}

// The original handle keeps the whole path live. No script or allocation runs here.
static CieStatus readPath(
    const CieHandle* root, int keyCount, const CieValue* keys, Value* result
){
    CieVM* vm = root ? root->vm : NULL;
    CIE_TRY(checkHostEntry(vm));
    if(keyCount <= 0 || keys == NULL){
        return setApiError(vm, CIE_STATUS_INVALID_ARGUMENT, "Expected at least one key.");
    }

    Value value = root->value;
    for(int i = 0; i < keyCount; i++){
        const CieValue* key = &keys[i];
        if(IS_MAP(value)){
            CIE_TRY(readMap(vm, &AS_MAP(value)->table, key, &value));
            continue;
        }
        if(!IS_LIST(value)){
            return setApiError(vm, CIE_STATUS_UNSUPPORTED_TYPE, "Expected a List or Map.");
        }
        if(key->type != CIE_VALUE_NUMBER || !isIntegerNumber(key->as.number)){
            return setApiError(vm, CIE_STATUS_INVALID_ARGUMENT, "Expected an integer List index.");
        }
        const ObjectList* list = AS_LIST(value);
        double number = key->as.number;
        if(number < -list->count || number >= list->count){
            return setApiError(vm, CIE_STATUS_NOT_FOUND, "List index out of range.");
        }
        int index = (int)number;
        value = list->items[index < 0 ? index + list->count : index];
    }
    // The previous borrowed result can itself supply one of the keys.
    vm->apiResult = NULL_VAL;
    *result = value;
    return CIE_STATUS_OK;
}

CieStatus cie_get(
    const CieHandle* root, int keyCount, const CieValue* keys, CieValue* result
){
    if(result == NULL){
        return missingResult(root ? root->vm : NULL);
    }
    Value value;
    CIE_TRY(readPath(root, keyCount, keys, &value));
    return fromInternalValue(root->vm, value, result);
}

CieStatus cie_get_rooted(
    const CieHandle* root, int keyCount, const CieValue* keys, CieHandle** result
){
    if(result == NULL){
        return missingResult(root ? root->vm : NULL);
    }
    *result = NULL;
    Value value;
    CIE_TRY(readPath(root, keyCount, keys, &value));

    CieVM* vm = root->vm;
    jmp_buf errorTarget;
    vm->errorTarget = &errorTarget;
    if(setjmp(errorTarget) != 0){
        vm->errorTarget = NULL;
        recover(vm);
        return mapInterpreterStatus(vm->errorStatus);
    }
    *result = retainValue(vm, value);
    vm->errorTarget = NULL;
    return CIE_STATUS_OK;
}

const char* cie_vm_last_error(const CieVM* vm){
    if(vm == NULL || vm->lastError[0] == '\0'){
        return NULL;
    }

    return vm->lastError;
}

void cie_vm_report_error(CieVM* vm, CieStatus status){
    if(status == CIE_STATUS_OK || vm == NULL || vm->reportState != DIAG_UNREPORTED){
        return;
    }
    const char* message = cie_vm_last_error(vm);
    vmWriteErrorCString(vm, message ? message : cie_status_string(status));
    vmWriteErrorCString(vm, "\n");
}

const char* cie_status_string(CieStatus status){
    switch(status){
        case CIE_STATUS_OK:
            return "OK";
        case CIE_STATUS_COMPILE_ERROR:
            return "compile error";
        case CIE_STATUS_RUNTIME_ERROR:
            return "runtime error";
        case CIE_STATUS_INVALID_ARGUMENT:
            return "invalid argument";
        case CIE_STATUS_OUT_OF_MEMORY:
            return "out of memory";
        case CIE_STATUS_UNSUPPORTED_TYPE:
            return "unsupported type";
        case CIE_STATUS_NOT_FOUND:
            return "not found";
    }

    return "unknown status";
}
