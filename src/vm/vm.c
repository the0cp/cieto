#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include <time.h>

#include "vm.h"
#include "compiler.h"
#include "mem.h"
#include "registry.h"
#include "module_loader.h"
#include "gc_policy.h"

#ifdef DEBUG_TRACE
#include "debug.h"
#endif

#define R(n) (frame->base[(n)])
#define K(n) (frame->closure->func->chunk.constants.values[(n)])

static InterpreterStatus run(VM* vm);
static bool call(VM* vm, ObjectClosure* closure, int argCnt, Value* initializedTop);
static bool callValue(VM* vm, Value callee, int argCnt, Value* initializedTop);
static bool callMethod(VM* vm, Value receiver, Object* method, int argCnt, Value* initializedTop);
static void closeUpvalues(VM* vm, Value* last);

#ifdef _WIN32
static int normalizeSystemStatus(int status){
    return status;
}
#else
#include <sys/wait.h>

static int normalizeSystemStatus(int status){
    if(status == -1){
        return -1;
    }

    if(WIFEXITED(status)){
        return WEXITSTATUS(status);
    }

    if(WIFSIGNALED(status)){
        return 128 + WTERMSIG(status);
    }

    return -1;
}
#endif

static void defaultOWrite(const char* text, size_t length, void* userData){
    (void)userData;
    fwrite(text, 1, length, stdout);
}

static void defaultEWrite(const char* text, size_t length, void* userData){
    (void)userData;
    fwrite(text, 1, length, stderr);
}

void vmWrite(VM* vm, const char* text, size_t length){
    if(vm == NULL || text == NULL || length == 0){
        return;
    }

    if(vm->output.write == NULL){
        defaultOWrite(text, length, NULL);
        return;
    }

    writerW(&vm->output, text, length);
}

void vmWriteCString(VM* vm, const char* text){
    if(text != NULL){
        vmWrite(vm, text, strlen(text));
    }
}

void vmWriteError(VM* vm, const char* text, size_t length){
    if(vm == NULL || text == NULL || length == 0){
        return;
    }

    vm->reportState = DIAG_REPORTING;
    if(vm->errOutput.write == NULL){
        defaultEWrite(text, length, NULL);
    }else{
        writerW(&vm->errOutput, text, length);
    }
    vm->reportState = DIAG_REPORTED;
}

void vmWriteErrorCString(VM* vm, const char* text){
    if(text != NULL){
        vmWriteError(vm, text, strlen(text));
    }
}

void resetStack(VM* vm){
    vm->stackTop = vm->stack;
}

void recover(VM* vm){
    // A closure saved before the error can outlive the failed call.
    closeUpvalues(vm, vm->stack);
    resetStack(vm);
    vm->frameCount = 0;
    vm->deferCnt = 0;
    vm->pendingInvokeCnt = 0;
    vm->compiler = NULL;
    // Keep failed modules alive for escaped closures, but never import them as initialized.
    while(vm->importCount > 0){
        vm->imports[--vm->importCount]->status = MODULE_ERROR;
    }
    vm->curGlobal = &vm->globals;
    vm->hadRuntimeError = false;
}

bool initVM(VM* vm, int argc, const char* argv[]){
    resetStack(vm);
    vm->apiResult = NULL_VAL;
    vm->handles = NULL;
    vm->objects = NULL;
    vm->openUpvalues = NULL;
    vm->frameCount = 0;
    vm->defers = NULL;
    vm->deferCnt = 0;
    vm->deferCapacity = 0;
    vm->pendingInvokes = NULL;
    vm->pendingInvokeCnt = 0;
    vm->pendingInvokeCapacity = 0;

    srand((unsigned int)time(NULL));
    uint64_t p1 = (uint64_t)rand();
    uint64_t p2 = (uint64_t)rand();
    vm->hash_seed = (p1 << 32) | p2;
    if(vm->hash_seed == 0) vm->hash_seed = 1;

    initHashTable(&vm->strings);
    initGlobalEnv(&vm->globals);
    initHashTable(&vm->modCache);

    vm->importCount = 0;
    vm->curGlobal = &vm->globals;

    /*
    vm->bytesAllocated = 0;
    vm->gcThreshold = 1024 * 1024 * 10;   // 10MB
    vm->nextGC = vm->gcThreshold;
    vm->gcMode = GC_MODE_AUTO;
    */

    initGC(vm);

    vm->compiler = NULL;
    vm->initString = NULL;

    vm->argc = argc;
    vm->argv = argv;

    vm->hadRuntimeError = false;
    vm->errorTarget = NULL;
    vm->errorStatus = VM_OK;

    vm->exitPolicy = EXIT_PROCESS;
    vm->exitCode = 0;
    vm->reportState = DIAG_UNREPORTED;
    vm->lastError[0] = '\0';

    vm->output.write = defaultOWrite;
    vm->output.userData = NULL;
    vm->errOutput.write = defaultEWrite;
    vm->errOutput.userData = NULL;

    jmp_buf errorTarget;
    vm->errorTarget = &errorTarget;

    if(setjmp(errorTarget) != 0){
        vm->errorTarget = NULL;
        return false;
    }

    vm->initString = copyString(vm, "init", 4);
    registerPrelude(vm, &vm->globals);
    vm->errorTarget = NULL;
    return true;
}

void freeVM(VM* vm){
    freeHashTable(vm, &vm->strings);
    freeGlobalEnv(vm, &vm->globals);
    freeHashTable(vm, &vm->modCache);

    vm->importCount = 0;
    vm->curGlobal = NULL;
    vm->openUpvalues = NULL;
    FREE_ARRAY(vm, ObjectClosure*, vm->defers, vm->deferCapacity);
    FREE_ARRAY(vm, InvokeTarget, vm->pendingInvokes, vm->pendingInvokeCapacity);
    vm->pendingInvokes = NULL;
    vm->pendingInvokeCnt = 0;
    vm->pendingInvokeCapacity = 0;
    freeObjects(vm);

    shutdownGC(vm);
}

void push(VM* vm, Value value){
    if(vm->stackTop - vm->stack >= STACK_MAX){
        raiseVMError(vm, VM_RUNTIME_ERROR, "Stack overflow.");
    }
    *vm->stackTop++ = value;
}

Value pop(VM* vm){
    vm->stackTop--;
    return *vm->stackTop;
}

Value peek(VM* vm, int distance){
    if(vm->stackTop - vm->stack - 1 - distance < 0){
        raiseVMError(vm, VM_RUNTIME_ERROR, "Stack underflow.");
    }
    return vm->stackTop[-1 - distance];
}

static InterpreterStatus beginImport(
    VM* vm, ObjectString* spec, const char* requester, ObjectModule** module
){
    ImportResult result;
    InterpreterStatus status = importModule(vm, spec, requester, &result);
    if(status != VM_OK){
        return status;
    }

    if(result.closure != NULL){
        push(vm, OBJECT_VAL(result.closure));
        if(!call(vm, result.closure, 0, vm->stackTop)){
            result.module->status = MODULE_ERROR;
            return VM_RUNTIME_ERROR;
        }
        // Every initializer owns a frame, so call() already checked the depth.
        vm->imports[vm->importCount++] = result.module;
        vm->curGlobal = &result.module->members;
    }
    *module = result.module;
    return VM_OK;
}

InterpreterStatus vmImport(VM* vm, ObjectString* spec, ObjectModule** result){
    assert(vm->frameCount == 0 && vm->stackTop == vm->stack);
    *result = NULL;
    push(vm, OBJECT_VAL(spec));
    ObjectModule* module;
    InterpreterStatus status = beginImport(vm, spec, NULL, &module);
    if(status == VM_OK && vm->frameCount > 0){
        status = run(vm);
    }
    if(status == VM_OK){
        vm->stackTop = vm->stack;
        *result = module;
    }
    return status;
}

static bool isValidKey(Value key){
    return !IS_NUM(key) || isIntegerNumber(AS_NUM(key));
}

static ObjectUpvalue* captureUpvalue(VM* vm, Value* local){
    ObjectUpvalue* prevUpvalue = NULL;
    ObjectUpvalue* upvalue = vm->openUpvalues;

    while(upvalue != NULL && upvalue->location > local){
        prevUpvalue = upvalue;
        upvalue = upvalue->next;
    }

    if(upvalue != NULL && upvalue->location == local){
        return upvalue;
    }

    ObjectUpvalue* createdUpvalue = newUpvalue(vm, local);
    createdUpvalue->next = upvalue;

    if(prevUpvalue == NULL){
        vm->openUpvalues = createdUpvalue;
    }else{
        prevUpvalue->next = createdUpvalue;
    }
    return createdUpvalue;
}

static void closeUpvalues(VM* vm, Value* last){
    while(vm->openUpvalues != NULL && vm->openUpvalues->location >= last){
        ObjectUpvalue* upvalue = vm->openUpvalues;
        upvalue->closed = *upvalue->location;
        upvalue->location = &upvalue->closed;
        vm->openUpvalues = upvalue->next;
    }
}

InterpreterStatus interpret(VM* vm, const char* code, const char* srcName){
    return interpretWithOpts(vm, code, srcName, NULL);
}

InterpreterStatus interpretWithOpts(VM* vm, const char* code, const char* srcName, const CompileOpts* opts){
    vm->lastError[0] = '\0';

    Value* stackBase = vm->stackTop;
    jmp_buf errorTarget;
    jmp_buf* previousTarget = vm->errorTarget;
    vm->errorTarget = &errorTarget;

    InterpreterStatus status;
    if(setjmp(errorTarget) != 0){
        status = vm->errorStatus;
        goto done;
    }

    ObjectFunc* func = compileWithOpts(vm, code, srcName, opts);

    if(func == NULL){
        if(vm->lastError[0] == '\0'){
            snprintf(vm->lastError, sizeof(vm->lastError), "Compilation failed.");
        }
        status = VM_COMPILE_ERROR;
        goto done;
    }

    push(vm, OBJECT_VAL(func));

    ObjectClosure* closure = newClosure(vm, func, vm->curGlobal);
    pop(vm);    // pop func
    push(vm, OBJECT_VAL(closure));

    if(!call(vm, closure, 0, vm->stackTop)){
        status = VM_RUNTIME_ERROR;
        goto done;
    }

    status = run(vm);

done:
    vm->errorTarget = previousTarget;

    if(status != VM_OK){
        recover(vm);
    }else{
        vm->stackTop = stackBase;
    }   // restore stack top to the base before the call

    return status;
}

static bool checkAccess(VM* vm, ObjectClass* instanceKlass, ObjectString* fieldName){
    // public
    if(isupper(fieldName->chars[0])){
        return true;
    }

    // private check
    if(vm->frameCount > 0){
        CallFrame* frame = &vm->frames[vm->frameCount - 1];
        ObjectFunc* func = frame->closure->func;
        if(func->fieldOwner == instanceKlass){
            return true;
        }
    }

    return false;
}

static Value bindBuiltinMethod(VM* vm, Value receiver, CFunc func){
    ObjectCFunc* cfuncObj = newCFunc(vm, func);
    push(vm, OBJECT_VAL(cfuncObj));
    ObjectBoundMethod* bound = newBoundMethod(vm, receiver, (Object*)cfuncObj);
    pop(vm);    // cfuncObj
    return OBJECT_VAL(bound);
}

typedef struct Property{
    Value value;
    Object* method;
    CFunc builtin;
}Property;

static bool resolveProperty(
    VM* vm,
    Value receiver,
    ObjectString* key,
    PropertyCache* cache,
    Property* property
){
    property->value = NULL_VAL;
    property->method = NULL;
    property->builtin = NULL;

    if(IS_INSTANCE(receiver)){
        ObjectInstance* instance = AS_INSTANCE(receiver);

        if(cache != NULL && cache->klass == OBJECT_VAL(instance->klass)){
            if(cache->fieldSlot >= 0 &&
               (size_t)cache->fieldSlot < instance->fieldCount){
                if(!checkAccess(vm, instance->klass, key)){
                    runtimeError(vm, "Cannot access private field '%s'.", key->chars);
                    return false;
                }
                property->value = instance->fields[cache->fieldSlot];
                return true;
            }

            property->value = cache->method;
            if(IS_CLOSURE(cache->method) || IS_CFUNC(cache->method)){
                property->method = AS_OBJECT(cache->method);
            }
            return true;
        }

        int fieldSlot = classGetFieldSlot(vm, instance->klass, key);
        if(fieldSlot >= 0 && (size_t)fieldSlot < instance->fieldCount){
            if(!checkAccess(vm, instance->klass, key)){
                runtimeError(vm, "Cannot access private field '%s'.", key->chars);
                return false;
            }

            if(cache != NULL){
                cache->klass = OBJECT_VAL(instance->klass);
                cache->method = NULL_VAL;
                cache->fieldSlot = fieldSlot;
            }
            property->value = instance->fields[fieldSlot];
            return true;
        }

        Value method;
        if(!tableGet(vm, &instance->klass->methods, OBJECT_VAL(key), &method)){
            runtimeError(vm, "Undefined field '%s'.", key->chars);
            return false;
        }

        if(cache != NULL){
            cache->klass = OBJECT_VAL(instance->klass);
            cache->method = method;
            cache->fieldSlot = -1;
        }

        property->value = method;
        if(IS_CLOSURE(method) || IS_CFUNC(method)){
            property->method = AS_OBJECT(method);
        }
        return true;
    }

    if(IS_MODULE(receiver)){
        ObjectModule* module = AS_MODULE(receiver);
        if(globalGetName(&module->members, key, &property->value)){
            return true;
        }

        runtimeError(vm, "Module has no member '%s'.", key->chars);
        return false;
    }

    property->builtin = findBuiltinMethod(receiver, key);
    if(property->builtin != NULL){
        return true;
    }

    runtimeError(vm, "Property '%s' not found on object.", key->chars);
    return false;
}

static bool getProperty(
    VM* vm,
    Value receiver,
    ObjectString* key,
    PropertyCache* cache,
    Value* result
){
    Property property;
    if(!resolveProperty(vm, receiver, key, cache, &property)){
        return false;
    }

    if(property.builtin != NULL){
        *result = bindBuiltinMethod(vm, receiver, property.builtin);
    }else if(property.method != NULL){
        *result = OBJECT_VAL(newBoundMethod(vm, receiver, property.method));
    }else{
        *result = property.value;
    }
    return true;
}

static PropertyCache* propertyCacheAt(CallFrame* frame){
    Chunk* chunk = &frame->closure->func->chunk;
    size_t instructionIndex = (size_t)(frame->ip - chunk->code - 1);
    int cacheIndex = chunk->propertyCacheMap[instructionIndex];
    if(cacheIndex < 0){
        return NULL;
    }
    assert(cacheIndex < chunk->propertyCacheCount);
    return &chunk->propertyCaches[cacheIndex];
}

static InterpreterStatus run(VM* vm){
    CallFrame* frame = &vm->frames[vm->frameCount - 1];

    Instruction instruction;

    static void* dispatchTable[] = {
        [OP_MOVE]           = &&DO_OP_MOVE,
        [OP_LOADK]          = &&DO_OP_LOADK,
        [OP_LOADNULL]       = &&DO_OP_LOADNULL,
        [OP_LOADBOOL]       = &&DO_OP_LOADBOOL,

        [OP_GET_GLOBAL]     = &&DO_OP_GET_GLOBAL,
        [OP_SET_GLOBAL]     = &&DO_OP_SET_GLOBAL,
        [OP_GET_UPVAL]      = &&DO_OP_GET_UPVAL,
        [OP_SET_UPVAL]      = &&DO_OP_SET_UPVAL,

        [OP_GET_INDEX]      = &&DO_OP_GET_INDEX,
        [OP_SET_INDEX]      = &&DO_OP_SET_INDEX,
        [OP_GET_PROPERTY]   = &&DO_OP_GET_PROPERTY,
        [OP_SET_PROPERTY]   = &&DO_OP_SET_PROPERTY,

        [OP_ADD]            = &&DO_OP_ADD,
        [OP_SUB]            = &&DO_OP_SUB,
        [OP_MUL]            = &&DO_OP_MUL,
        [OP_DIV]            = &&DO_OP_DIV,
        [OP_MOD]            = &&DO_OP_MOD,
        [OP_NEG]            = &&DO_OP_NEG,
        [OP_NOT]            = &&DO_OP_NOT,

        [OP_EQ]             = &&DO_OP_EQ,
        [OP_LT]             = &&DO_OP_LT,
        [OP_LE]             = &&DO_OP_LE,

        [OP_JMP]            = &&DO_OP_JMP,
        [OP_JMP_IF_FALSE]   = &&DO_OP_JMP_IF_FALSE,
        [OP_JMP_IF_TRUE]    = &&DO_OP_JMP_IF_TRUE,
        [OP_RETURN]         = &&DO_OP_RETURN,

        [OP_CLOSURE]        = &&DO_OP_CLOSURE,
        [OP_CLOSE_UPVAL]    = &&DO_OP_CLOSE_UPVAL,

        [OP_CLASS]          = &&DO_OP_CLASS,
        [OP_METHOD]         = &&DO_OP_METHOD,
        [OP_FIELD]          = &&DO_OP_FIELD,

        [OP_DEFER]          = &&DO_OP_DEFER,
        [OP_SYSTEM]         = &&DO_OP_SYSTEM,

        [OP_TO_STRING]      = &&DO_OP_TO_STRING,
        [OP_CONCAT]         = &&DO_OP_CONCAT,

        [OP_CALL]           = &&DO_OP_CALL,
        [OP_PRE_INVOKE]     = &&DO_OP_PRE_INVOKE,
        [OP_INVOKE]         = &&DO_OP_INVOKE,

        [OP_IMPORT]         = &&DO_OP_IMPORT,

        [OP_BUILD_LIST]     = &&DO_OP_BUILD_LIST,
        [OP_INIT_LIST]      = &&DO_OP_INIT_LIST,
        [OP_FILL_LIST]      = &&DO_OP_FILL_LIST,
        [OP_BUILD_MAP]      = &&DO_OP_BUILD_MAP,
        [OP_SLICE]          = &&DO_OP_SLICE,

        [OP_FOREACH]        = &&DO_OP_FOREACH,
    };

    #ifdef DEBUG_TRACE
        #define DISPATCH() \
            do { \
                instruction = *frame->ip++; \
                dasmInstruction(&frame->closure->func->chunk, \
                    (int)(frame->ip - frame->closure->func->chunk.code - 1), NULL); \
                goto *dispatchTable[GET_OPCODE(instruction)]; \
            } while (0)
    #else
        #define DISPATCH() \
            do { \
                instruction = *frame->ip++; \
                goto *dispatchTable[GET_OPCODE(instruction)]; \
            } while (0)
    #endif

    #define BI_OP(type, op) \
        do { \
            Value b = R(GET_ARG_B(instruction)); \
            Value c = R(GET_ARG_C(instruction)); \
            if(!IS_NUM(b) || !IS_NUM(c)){ \
                runtimeError(vm, "Operands must be numbers."); \
                return VM_RUNTIME_ERROR; \
            } \
            R(GET_ARG_A(instruction)) = type(AS_NUM(b) op AS_NUM(c)); \
        } while(false)

    DISPATCH();

    DO_OP_MOVE:
    {
        R(GET_ARG_A(instruction)) = R(GET_ARG_B(instruction));
    } DISPATCH();

    DO_OP_LOADK:
    {
        R(GET_ARG_A(instruction)) = K(GET_ARG_Bx(instruction));
    } DISPATCH();

    DO_OP_LOADNULL:
    {
        int a = GET_ARG_A(instruction);
        int b = GET_ARG_B(instruction);
        for(int i = 0; i <= b; i++){
            R(a + i) = NULL_VAL;
        }
    } DISPATCH();

    DO_OP_LOADBOOL:
    {
        R(GET_ARG_A(instruction)) = BOOL_VAL(GET_ARG_B(instruction));
        if(GET_ARG_C(instruction)) frame->ip++; // skip next instruction if C != 0
    } DISPATCH();

    DO_OP_GET_GLOBAL:
    {
        int a = GET_ARG_A(instruction);
        uint32_t slot = (uint32_t)GET_ARG_Bx(instruction);
        Value value;

        if(!globalGetSlot(frame->globals, slot, &value)){
            runtimeError(vm, "Undefined global variable.");
            return VM_RUNTIME_ERROR; 
        }
        R(a) = value;
    } DISPATCH();

    DO_OP_SET_GLOBAL:
    {
        int a = GET_ARG_A(instruction);
        uint32_t slot = (uint32_t)GET_ARG_Bx(instruction);

        if(!globalSetSlot(frame->globals, slot, R(a))){
            runtimeError(vm, "Undefined global variable.");
            return VM_RUNTIME_ERROR; 
        }
    } DISPATCH();

    DO_OP_GET_UPVAL:
    {
        R(GET_ARG_A(instruction)) = *frame->closure->upvalues[GET_ARG_B(instruction)]->location;
    } DISPATCH();

    DO_OP_SET_UPVAL:
    {
        *frame->closure->upvalues[GET_ARG_B(instruction)]->location = R(GET_ARG_A(instruction));
    } DISPATCH();

    DO_OP_GET_INDEX:
    {
        Value val = R(GET_ARG_B(instruction));
        Value key = R(GET_ARG_C(instruction));
        Value result = NULL_VAL;

        if(IS_LIST(val)){
            if(!IS_NUM(key)){
                runtimeError(vm, "List index must be a number.");
                return VM_RUNTIME_ERROR;
            }

            ObjectList* list = AS_LIST(val);

            int index = (int)AS_NUM(key);
            if(index < 0){
                index += list->count;
            }
            if(index < 0 || index >= list->count){
                runtimeError(vm, "List index out of range.");
                return VM_RUNTIME_ERROR;
            }
            result = list->items[index];
        }else if(IS_MAP(val)){
            ObjectMap* map = AS_MAP(val);
            if(!isValidKey(key)){
                runtimeError(vm, "Invalid map key.");
                return VM_RUNTIME_ERROR;
            }
            if(!tableGet(vm, &map->table, key, &result)){
                runtimeError(vm, "Key not found in map.");
                return VM_RUNTIME_ERROR;
            }
        }else if(IS_STRING(val)){
            if(!IS_NUM(key)){
                runtimeError(vm, "String index must be a number.");
                return VM_RUNTIME_ERROR;
            }

            ObjectString* str = AS_STRING(val);

            int index = (int)AS_NUM(key);
            if(index < 0){
                index += str->length;
            }
            if(index < 0 || index >= str->length){
                runtimeError(vm, "String index out of range.");
                return VM_RUNTIME_ERROR;
            }
            char chars[2] = {str->chars[index], '\0'};
            ObjectString* charStr = copyStringRaw(vm, chars, 1);
            result = OBJECT_VAL(charStr);
        }else{
            runtimeError(vm, "Only list and map type support indexing.");
            return VM_RUNTIME_ERROR;
        }

        R(GET_ARG_A(instruction)) = result;
    } DISPATCH();

    DO_OP_SET_INDEX:
    {
        Value cont = R(GET_ARG_A(instruction));
        Value key = R(GET_ARG_B(instruction));
        Value newVal = R(GET_ARG_C(instruction));

        if(IS_LIST(cont)){
            if(!IS_NUM(key)){
                runtimeError(vm, "List index must be a number.");
                return VM_RUNTIME_ERROR;
            }

            ObjectList* list = AS_LIST(cont);

            int index = (int)AS_NUM(key);
            if(index < 0){
                index += list->count;
            }
            if(index < 0 || index >= list->count){
                runtimeError(vm, "List index out of range.");
                return VM_RUNTIME_ERROR;
            }
            list->items[index] = newVal;
        }else if(IS_MAP(cont)){
            ObjectMap* map = AS_MAP(cont);
            if(!isValidKey(key)){
                runtimeError(vm, "Invalid map key.");
                return VM_RUNTIME_ERROR;
            }

            tableSet(vm, &map->table, key, newVal);
        }else{
            runtimeError(vm, "Only map type support key-value assignment.");
            return VM_RUNTIME_ERROR;
        }
    } DISPATCH();

    DO_OP_GET_PROPERTY:
    {
        Value receiver = R(GET_ARG_B(instruction));
        Value keyVal = R(GET_ARG_C(instruction));
        if(!IS_STRING(keyVal)){
            runtimeError(vm, "Property name must be a string.");
            return VM_RUNTIME_ERROR;
        }

        ObjectString* key = AS_STRING(keyVal);
        Value result;
        if(!getProperty(vm, receiver, key, propertyCacheAt(frame), &result)){
            return VM_RUNTIME_ERROR;
        }
        R(GET_ARG_A(instruction)) = result;
        
    } DISPATCH();

    DO_OP_SET_PROPERTY:
    {
        Value instanceVal = R(GET_ARG_A(instruction));
        Value keyVal = R(GET_ARG_B(instruction));
        if(!IS_STRING(keyVal)){
            runtimeError(vm, "Property name must be a string.");
            return VM_RUNTIME_ERROR;
        }
        ObjectString* key = AS_STRING(keyVal);
        Value newVal = R(GET_ARG_C(instruction));

        if(IS_INSTANCE(instanceVal)){
            ObjectInstance* instance = AS_INSTANCE(instanceVal);
            PropertyCache* cache = propertyCacheAt(frame);
            int fieldSlot = -1;
            if(cache != NULL && cache->klass == OBJECT_VAL(instance->klass)){
                fieldSlot = cache->fieldSlot;
            }else{
                fieldSlot = classGetFieldSlot(vm, instance->klass, key);
                if(cache != NULL){
                    cache->klass = OBJECT_VAL(instance->klass);
                    cache->method = NULL_VAL;
                    cache->fieldSlot = fieldSlot;
                }
            }

            if(fieldSlot < 0 || (size_t)fieldSlot >= instance->fieldCount){
                runtimeError(vm, "Undefined field '%s'.", key->chars);
                return VM_RUNTIME_ERROR;
            }
            if(!checkAccess(vm, instance->klass, key)){
                runtimeError(vm, "Cannot access private field '%s'.", key->chars);
                return VM_RUNTIME_ERROR;
            }
            instance->fields[fieldSlot] = newVal;
        }else if(IS_MODULE(instanceVal)){
            ObjectModule* module = AS_MODULE(instanceVal);

            if(!globalSetName(vm, &module->members, key, newVal)){
                runtimeError(vm, "Module has no member '%s'.", key->chars);
                return VM_RUNTIME_ERROR;
            }
        }else{
            runtimeError(vm, "Only instance and module support field assignment.");
            return VM_RUNTIME_ERROR;
        }
    } DISPATCH();

    DO_OP_TO_STRING:
    {
        int a = GET_ARG_A(instruction);
        int b = GET_ARG_B(instruction);
        Value val = R(b);

        if(IS_STRING(val)){
            R(a) = val;
        }else{
            ObjectString* str = toString(vm, val);
            R(a) = OBJECT_VAL(str);
        }
    } DISPATCH();

    DO_OP_CONCAT:
    {
        int a = GET_ARG_A(instruction);
        int firstReg = GET_ARG_B(instruction);
        int count = GET_ARG_C(instruction);
        const Value* parts = &R(firstReg);

        for(int i = 0; i < count; i++){
            if(!IS_STRING(parts[i])){
                runtimeError(vm, "Concatenation operands must be strings.");
                return VM_RUNTIME_ERROR;
            }
        }

        ObjectString* result = concatStringsRaw(vm, parts, count);
        if(result == NULL){
            runtimeError(vm, "Concatenated string is too long.");
            return VM_RUNTIME_ERROR;
        }
        R(a) = OBJECT_VAL(result);
    } DISPATCH();

    DO_OP_NOT: {
        Value b = R(GET_ARG_B(instruction));
        R(GET_ARG_A(instruction)) = BOOL_VAL(!isTruthy(b));
    } DISPATCH();

    DO_OP_EQ:
    {
        Value b = R(GET_ARG_B(instruction));
        Value c = R(GET_ARG_C(instruction));
        int a = GET_ARG_A(instruction);
        if(isEqual(b, c) != a){
            frame->ip++;
        }
    } DISPATCH();

    DO_OP_LT:
    {
        Value b = R(GET_ARG_B(instruction));
        Value c = R(GET_ARG_C(instruction));
        int expect = GET_ARG_A(instruction);

        if(!IS_NUM(b) || !IS_NUM(c)){
            runtimeError(vm, "Operands must be numbers.");
            return VM_RUNTIME_ERROR;
        }

        if((AS_NUM(b) < AS_NUM(c)) != expect){
            frame->ip++;
        }
    } DISPATCH();

    DO_OP_LE:
    {
        Value b = R(GET_ARG_B(instruction));
        Value c = R(GET_ARG_C(instruction));
        int expect = GET_ARG_A(instruction);

        if(!IS_NUM(b) || !IS_NUM(c)){
            runtimeError(vm, "Operands must be numbers.");
            return VM_RUNTIME_ERROR;
        }

        if((AS_NUM(b) <= AS_NUM(c)) != expect){
            frame->ip++;
        }
    } DISPATCH();

    DO_OP_ADD: 
    {
        Value b = R(GET_ARG_B(instruction));
        Value c = R(GET_ARG_C(instruction));

        if(IS_NUM(b) && IS_NUM(c)){
            double result = AS_NUM(b) + AS_NUM(c);
            R(GET_ARG_A(instruction)) = NUM_VAL(result);
        }else if(IS_STRING(b) || IS_STRING(c)){
            push(vm, b);
            push(vm, c);

            ObjectString* bStr = IS_STRING(b) ? AS_STRING(b) : toString(vm, b);
            vm->stackTop[-2] = OBJECT_VAL(bStr);

            ObjectString* cStr = IS_STRING(c) ? AS_STRING(c) : toString(vm, c);
            vm->stackTop[-1] = OBJECT_VAL(cStr);

            ObjectString* result = concatStringsRaw(vm, vm->stackTop - 2, 2);
            if(result == NULL){
                pop(vm);
                pop(vm);
                runtimeError(vm, "Concatenated string is too long.");
                return VM_RUNTIME_ERROR;
            }

            pop(vm);
            pop(vm);

            R(GET_ARG_A(instruction)) = OBJECT_VAL(result);
        }else{
            runtimeError(vm, "Operands must be two numbers or two strings.");
            return VM_RUNTIME_ERROR;
        }
    } DISPATCH();

    DO_OP_SUB: BI_OP(NUM_VAL, -); DISPATCH();

    DO_OP_MUL: BI_OP(NUM_VAL, *); DISPATCH();

    DO_OP_DIV:
    {
        Value b = R(GET_ARG_B(instruction));
        Value c = R(GET_ARG_C(instruction));

        if(IS_NUM(b) && IS_NUM(c)){ 
            double v = AS_NUM(c);
            if(v == 0){
                runtimeError(vm, "Runtime error: Division by zero");
                return VM_RUNTIME_ERROR;
            }
            R(GET_ARG_A(instruction)) = NUM_VAL(AS_NUM(b) / v);
        }else if(IS_STRING(b) && IS_STRING(c)){
            ObjectString* aStr = AS_STRING(b);
            ObjectString* bStr = AS_STRING(c);

            #ifdef _WIN32
                #define PATH_SEP '\\'
                #define IS_SEP(c) ((c) == '\\' || (c) == '/')
            #else
                #define PATH_SEP '/'
                #define IS_SEP(c) ((c) == '/')
            #endif

            ObjectString* checkList[2] = {aStr, bStr};
            for(int j = 0; j < 2; j++){
                ObjectString* str = checkList[j];
                for(int i = 0; i < str->length; i++){
                    char c = str->chars[i];
                    bool invalid = false;
                    if(c < 32) invalid = true;
                    switch(c){
                        case '<': case '>': case '*': case '"': 
                        case '|': case '?': invalid = true; break;
                        case ':': 
                            #ifdef _WIN32
                            if (!(i == 1 && ((str->chars[0] >= 'a' && str->chars[0] <= 'z') || 
                                             (str->chars[0] >= 'A' && str->chars[0] <= 'Z')))) {
                                invalid = true;
                            }
                            #else
                            #endif
                            break;
                    }
                    if(invalid){
                        runtimeError(vm, "Path contains invalid characters.");
                        return VM_RUNTIME_ERROR;
                    }
                }
            }

            bool resetPath = false;
            #ifdef _WIN32
                if(bStr->length >= 2 && bStr->chars[1] == ':' && 
                   ((bStr->chars[0] >= 'a' && bStr->chars[0] <= 'z') || 
                    (bStr->chars[0] >= 'A' && bStr->chars[0] <= 'Z')
                )){
                    resetPath = true;
                }
                if(bStr->length > 0 && IS_SEP(bStr->chars[0])) resetPath = true; 
            #else
                if(bStr->length > 0 && IS_SEP(bStr->chars[0])) resetPath = true;
            #endif

            if(resetPath || aStr->length == 0){
                R(GET_ARG_A(instruction)) = OBJECT_VAL(bStr);
            }else if(bStr->length == 0){
                R(GET_ARG_A(instruction)) = OBJECT_VAL(aStr);
            }else{
                bool hasSepA = (aStr->length > 0 && IS_SEP(aStr->chars[aStr->length - 1]));
                bool hasSepB = (bStr->length > 0 && IS_SEP(bStr->chars[0]));

                size_t len = aStr->length + bStr->length - hasSepA - hasSepB + 1; 
                // add 1 for sep; it is the length of valid chars
                
                char* chars = (char*)reallocate(vm, NULL, 0, len + 1);  // add 1 for '\0'
                if(chars == NULL){
                    runtimeError(vm, "Memory allocation failed for path join.");
                    return VM_RUNTIME_ERROR;
                }

                memcpy(chars, aStr->chars, aStr->length);

                if(!hasSepA && !hasSepB){
                    chars[aStr->length] = PATH_SEP;
                    memcpy(chars + aStr->length + 1, bStr->chars, bStr->length);
                }else if(hasSepA && hasSepB){
                    memcpy(chars + aStr->length, bStr->chars + 1, bStr->length - 1);
                }else{
                    memcpy(chars + aStr->length, bStr->chars, bStr->length);
                }

                chars[len] = '\0';

                R(GET_ARG_A(instruction)) = OBJECT_VAL(takeStringRaw(vm, chars, (int)len));
            }
            #undef PATH_SEP
            #undef IS_SEP
        }else{
            runtimeError(vm, "Operands must be numbers or strings.");
            return VM_RUNTIME_ERROR;
        }

    } DISPATCH();

    DO_OP_NEG:
    {
        Value b = R(GET_ARG_B(instruction));
        if(!IS_NUM(b)){
            runtimeError(vm, "Operand must be a number.");
            return VM_RUNTIME_ERROR;
        }
        R(GET_ARG_A(instruction)) = NUM_VAL(-AS_NUM(b));
    } DISPATCH();

    DO_OP_MOD:
    {
        Value b = R(GET_ARG_B(instruction));
        Value c = R(GET_ARG_C(instruction));
        if(!IS_NUM(b) || !IS_NUM(c)){
            runtimeError(vm, "Operands must be numbers.");
            return VM_RUNTIME_ERROR;
        }
        double divisor = AS_NUM(c);
        if(divisor == 0){
            runtimeError(vm, "Runtime error: Division by zero");
            return VM_RUNTIME_ERROR;
        }
        double dividend = AS_NUM(b);
        double result = fabs(dividend) < fabs(divisor)
            ? dividend
            : fmod(dividend, divisor);
        R(GET_ARG_A(instruction)) = NUM_VAL(result);
    } DISPATCH();

    DO_OP_JMP:
    {
        int sBx = GET_ARG_sBx(instruction);
        frame->ip += sBx;
    } DISPATCH();

    DO_OP_JMP_IF_FALSE:
    {
        int reg = GET_ARG_A(instruction);
        int sBx = GET_ARG_sBx(instruction);
        if(!isTruthy(R(reg))){
            frame->ip += sBx;
        }
    } DISPATCH();

    DO_OP_JMP_IF_TRUE:
    {
        int reg = GET_ARG_A(instruction);
        int sBx = GET_ARG_sBx(instruction);
        if(isTruthy(R(reg))){
            frame->ip += sBx;
        }
    } DISPATCH();

    DO_OP_CALL:
    {
        int a = GET_ARG_A(instruction);
        int b = GET_ARG_B(instruction);

        Value callee = R(a);
        int argCount = b - 1;

        Value* oldStackTop = vm->stackTop;
        Value* callTop = &R(a + b);
        for(Value* slot = callTop; slot < oldStackTop; slot++){
            *slot = NULL_VAL;
        }
        vm->stackTop = callTop;

        int frameCnt = vm->frameCount;

        if(!callValue(vm, callee, argCount, oldStackTop)){
            return VM_RUNTIME_ERROR;
        }

        if(vm->frameCount == frameCnt){ 
            // no new frame was pushed
            vm->stackTop = frame->base + frame->closure->func->maxRegSlots;
        }

        frame = &vm->frames[vm->frameCount - 1];
    } DISPATCH();

    DO_OP_PRE_INVOKE:
    {
        int a = GET_ARG_A(instruction);
        Value receiver = R(a);
        Value name = K(GET_ARG_C(instruction));
        if(!IS_STRING(name)){
            runtimeError(vm, "Property name must be a string.");
            return VM_RUNTIME_ERROR;
        }

        if(vm->pendingInvokeCnt >= vm->pendingInvokeCapacity){
            int oldCapacity = vm->pendingInvokeCapacity;
            vm->pendingInvokeCapacity = GROW_CAPACITY(oldCapacity);
            vm->pendingInvokes = GROW_ARRAY(
                vm,
                InvokeTarget,
                vm->pendingInvokes,
                oldCapacity,
                vm->pendingInvokeCapacity
            );
        }

        CFunc builtin = NULL;
        if(!IS_INSTANCE(receiver)){
            builtin = findBuiltinMethod(receiver, AS_STRING(name));
        }

        InvokeTarget target = {
            .method = NULL,
            .builtin = builtin
        };
        if(target.builtin == NULL){
            Property property;
            if(!resolveProperty(
                vm,
                receiver,
                AS_STRING(name),
                propertyCacheAt(frame),
                &property
            )){
                return VM_RUNTIME_ERROR;
            }
            target.method = property.method;
            if(target.method == NULL){
                R(a) = property.value;
            }
        }
        vm->pendingInvokes[vm->pendingInvokeCnt++] = target;
    } DISPATCH();

    DO_OP_INVOKE:
    {
        int a = GET_ARG_A(instruction);
        int argCount = GET_ARG_B(instruction);
        Value* oldStackTop = vm->stackTop;

        if(vm->pendingInvokeCnt <= 0){
            runtimeError(vm, "Method call has no pending target.");
            return VM_RUNTIME_ERROR;
        }
        InvokeTarget target = vm->pendingInvokes[--vm->pendingInvokeCnt];

        Value* callTop = &R(a + argCount + 1);
        for(Value* slot = callTop; slot < oldStackTop; slot++){
            *slot = NULL_VAL;
        }
        vm->stackTop = callTop;

        if(target.builtin != NULL){
            Value result = target.builtin(vm, argCount, &R(a + 1));
            if(vm->hadRuntimeError) return VM_RUNTIME_ERROR;

            R(a) = result;
            vm->stackTop = frame->base + frame->closure->func->maxRegSlots;
        }else{
            int frameCnt = vm->frameCount;
            bool called;
            if(target.method != NULL){
                called = callMethod(vm, R(a), target.method, argCount, oldStackTop);
            }else{
                called = callValue(vm, R(a), argCount, oldStackTop);
            }
            if(!called){
                return VM_RUNTIME_ERROR;
            }

            if(vm->frameCount == frameCnt){
                vm->stackTop = frame->base + frame->closure->func->maxRegSlots;
            }
            frame = &vm->frames[vm->frameCount - 1];
        }
    } DISPATCH();

    DO_OP_IMPORT:
    {
        int a = GET_ARG_A(instruction);
        int bx = GET_ARG_Bx(instruction);
        ObjectString* spec = AS_STRING(K(bx));

        ObjectModule* module;
        const char* requester = frame->closure->func->srcName != NULL ? 
            frame->closure->func->srcName->chars : 
            NULL;

        InterpreterStatus importStatus = beginImport(vm, spec, requester, &module);

        if(importStatus != VM_OK){
            return importStatus;
        }

        R(a) = OBJECT_VAL(module);
        frame = &vm->frames[vm->frameCount - 1];
    } DISPATCH();

    DO_OP_CLOSURE:
    {
        int a = GET_ARG_A(instruction);
        int bx = GET_ARG_Bx(instruction);
        ObjectFunc* func = AS_FUNC(K(bx));
        ObjectClosure* closure = newClosure(vm, func, frame->globals);
        if(closure == NULL){
            runtimeError(vm, "Out of memory creating closure");
            return VM_RUNTIME_ERROR;
        }
        R(a) = OBJECT_VAL(closure);

        for(int i = 0; i < closure->upvalueCnt; i++){
            Instruction nextInstruction = *frame->ip++;
            int isLocal = GET_ARG_B(nextInstruction);
            int index = GET_ARG_C(nextInstruction);
            if(isLocal){
                closure->upvalues[i] = captureUpvalue(vm, &R(index));
            }else{
                closure->upvalues[i] = frame->closure->upvalues[index];
            }
        }
    } DISPATCH();

    DO_OP_CLOSE_UPVAL:
    {
        int a = GET_ARG_A(instruction);
        closeUpvalues(vm, &R(a));
    } DISPATCH();

    DO_OP_CLASS:
    {
        int a = GET_ARG_A(instruction);
        int bx = GET_ARG_Bx(instruction);
        ObjectString* name = AS_STRING(K(bx));
        ObjectClass* klass = newClass(vm, name);
        if(klass == NULL){
            runtimeError(vm, "Out of memory creating class.");
            return VM_RUNTIME_ERROR;
        }
        R(a) = OBJECT_VAL(klass);
    } DISPATCH();

    DO_OP_METHOD:
    {
        int a = GET_ARG_A(instruction);
        int b = GET_ARG_B(instruction);
        int c = GET_ARG_C(instruction);

        ObjectClass* klass = AS_CLASS(R(a));
        Value nameVal = R(b);
        if(!IS_STRING(nameVal)){
            runtimeError(vm, "Method name must be a string.");
            return VM_RUNTIME_ERROR;
        }
        ObjectString* name = AS_STRING(nameVal);
        Value method = R(c);

        if(!classAddMethod(vm, klass, name, method)){
            runtimeError(
                vm,
                "Member '%s' is already defined on class '%s'.",
                name->chars,
                klass->name->chars
            );
            return VM_RUNTIME_ERROR;
        }
        AS_CLOSURE(method)->func->fieldOwner = klass;
    } DISPATCH();

    DO_OP_FIELD:
    {
        int a = GET_ARG_A(instruction);
        int b = GET_ARG_B(instruction);
        int c = GET_ARG_C(instruction);

        ObjectClass* klass = AS_CLASS(R(a));
        Value nameVal = R(b);
        if(!IS_STRING(nameVal)){
            runtimeError(vm, "Field name must be a string.");
            return VM_RUNTIME_ERROR;
        }
        ObjectString* name = AS_STRING(nameVal);
        if(!classAddField(vm, klass, name, R(c))){
            runtimeError(
                vm,
                "Member '%s' is already defined on class '%s'.",
                name->chars,
                klass->name->chars
            );
            return VM_RUNTIME_ERROR;
        }
    } DISPATCH();

    DO_OP_BUILD_LIST:
    {
        int a = GET_ARG_A(instruction);
        int size = GET_ARG_B(instruction);

        ObjectList* list = newList(vm);
        push(vm, OBJECT_VAL(list)); // in case of GC during allocation
        
        if(size > 0){
            list->items = (Value*)reallocate(vm, NULL, 0, sizeof(Value) * size);
            list->capacity = size;
            list->count = 0;
        }
        pop(vm); // pop list after initialization
        
        R(a) = OBJECT_VAL(list);
    } DISPATCH();

    DO_OP_INIT_LIST:
    {
        int a = GET_ARG_A(instruction);
        int startReg = GET_ARG_B(instruction);
        int count = GET_ARG_C(instruction);

        Value listVal = R(a);
        if(!IS_LIST(listVal)){
            runtimeError(vm, "Operand must be a list.");
            return VM_RUNTIME_ERROR;
        }
        
        ObjectList* list = AS_LIST(listVal);

        if(count > 0){
            int needed = list->count + count;
            
            if(list->capacity < needed){
                int oldCapacity = list->capacity;
                int newCapacity = oldCapacity;
                
                while(newCapacity < needed){
                    newCapacity = GROW_CAPACITY(newCapacity);
                }
                
                list->items = (Value*)reallocate(vm, list->items, 
                    sizeof(Value) * oldCapacity, 
                    sizeof(Value) * newCapacity);
                list->capacity = newCapacity;
            }

            for(int k = 0; k < count; k++){
                list->items[list->count++] = R(startReg + k);
            }
        }
    } DISPATCH();

    DO_OP_FILL_LIST:
    {
        int a = GET_ARG_A(instruction);
        Value item = R(GET_ARG_B(instruction));
        Value countVal = R(GET_ARG_C(instruction));

        if(!IS_NUM(countVal)){
            runtimeError(vm, "List fill count must be a number.");
            return VM_RUNTIME_ERROR;
        }

        int count = (int)AS_NUM(countVal);
        if(count < 0){
            runtimeError(vm, "List fill count cannot be negative.");
            return VM_RUNTIME_ERROR;
        }

        ObjectList* list = newList(vm);

        push(vm, OBJECT_VAL(list)); // in case of GC during allocation
        
        if(count > 0){
            list->items = (Value*)reallocate(vm, NULL, 0, sizeof(Value) * count);
            list->capacity = count;
            list->count = count;
            
            for(int k = 0; k < count; k++){
                list->items[k] = item;
            }
        }
        pop(vm); // pop list after initialization
        
        R(a) = OBJECT_VAL(list);
    } DISPATCH();

    // R(A) = slice(R(B), start=R(C), end=R(C+1), step=R(C+2))
    // obj[start:end:step]
    DO_OP_SLICE: {
        int a = GET_ARG_A(instruction);
        int b = GET_ARG_B(instruction);
        int c = GET_ARG_C(instruction);

        Value receiver = R(b);
        Value startVal = R(c);
        Value endVal   = R(c + 1);
        Value stepVal  = R(c + 2);

        int length = 0;
        if(IS_STRING(receiver)){
            length = AS_STRING(receiver)->length;
        }else if (IS_LIST(receiver)){
            length = AS_LIST(receiver)->count;
        }else{
            runtimeError(vm, "Only lists and strings can be sliced.");
            return VM_RUNTIME_ERROR;
        }

        int step = 1;
        if(!IS_NULL(stepVal)){
            if(!IS_NUM(stepVal)){
                runtimeError(vm, "Slice step must be a number.");
                return VM_RUNTIME_ERROR;
            }
            step = (int)AS_NUM(stepVal);
        }
        
        if(step == 0){
            runtimeError(vm, "Slice step cannot be zero.");
            return VM_RUNTIME_ERROR;
        }

        int start;
        if(IS_NULL(startVal)){
            start = (step > 0) ? 0 : length - 1;
        }else{
            if(!IS_NUM(startVal)){
                runtimeError(vm, "Slice start must be a number."); 
                return VM_RUNTIME_ERROR; 
            }
            start = (int)AS_NUM(startVal);

            int originalStart = start;

            if(start < 0){
                start += length;
            }

            if(start < 0){
                #ifdef DEBUG_TRACE
                fprintf(stderr, "[Warn] Slice start %d underflow, clamped to %d.\n", originalStart, (step > 0) ? 0 : -1);
                #endif
                start = (step > 0) ? 0 : -1; 
            }else if(start >= length){
                #ifdef DEBUG_TRACE
                fprintf(stderr, "[Warn] Slice start %d overflow, clamped to %d.\n", originalStart, (step > 0) ? length : length - 1);
                #endif
                start = (step > 0) ? length : length - 1;
            }
        }

        int end;
        if(IS_NULL(endVal)){
            end = (step > 0) ? length : -1;
        }else{
            if(!IS_NUM(endVal)){
                runtimeError(vm, "Slice end must be a number."); 
                return VM_RUNTIME_ERROR; 
            }
            end = (int)AS_NUM(endVal);

            int originalEnd = end;

            if(end < 0){
                end += length;
            }

            if(end < 0){
                #ifdef DEBUG_TRACE
                fprintf(stderr, "[Warn] Slice end %d underflow, clamped to -1.\n", originalEnd);
                #endif
                end = -1;
            }else if(end > length){
                #ifdef DEBUG_TRACE
                fprintf(stderr, "[Warn] Slice end %d overflow, clamped to %d.\n", originalEnd, length);
                #endif
                end = length;
            }
        }

        int count = 0;
        if(step > 0){
            if(start < end){
                count = (end - start + step - 1) / step;
            }
        }else{
            if(start > end){
                count = (start - end - step - 1) / (-step);
            }
        }

        if(IS_STRING(receiver)){
            ObjectString* str = AS_STRING(receiver);
            if(count <= 0){
                R(a) = OBJECT_VAL(copyString(vm, "", 0));
            }else{
                char* chars = (char*)reallocate(vm, NULL, 0, count + 1);
                int destIdx = 0;
                int current = start;
                
                for(int k = 0; k < count; k++){
                    chars[destIdx++] = str->chars[current];
                    current += step;
                }
                chars[count] = '\0';
                R(a) = OBJECT_VAL(takeStringRaw(vm, chars, count));
            }
        }else{
            // List
            ObjectList* list = AS_LIST(receiver);
            ObjectList* newListObj = newList(vm);

            push(vm, OBJECT_VAL(newListObj)); // in case of GC during allocation
            
            if(count > 0){
                newListObj->items = (Value*)reallocate(vm, NULL, 0, sizeof(Value) * count);
                newListObj->capacity = count;
                newListObj->count = count;
                
                int destIdx = 0;
                int current = start;
                
                for(int k = 0; k < count; k++){
                    newListObj->items[destIdx++] = list->items[current];
                    current += step;
                }
            }
            pop(vm); // pop newListObj after initialization

            R(a) = OBJECT_VAL(newListObj);
        }

    } DISPATCH();

    DO_OP_FOREACH:
    {
        int a = GET_ARG_A(instruction);
        int sBx = GET_ARG_sBx(instruction);

        Value iter = R(a);
        Value state = R(a + 1);

        int index = IS_NUM(state) ? (int)AS_NUM(state) : 0;
        bool hasNext = false;

        if(IS_LIST(iter)){
            ObjectList* list = AS_LIST(iter);
            if(index < list->count){
                R(a + 2) = list->items[index++];
                hasNext = true;
            }
        }else if(IS_MAP(iter)){
            Entry* entry;
            if(tableNextEntry(&AS_MAP(iter)->table, &index, &entry)){
                R(a + 2) = entry->key;
                hasNext = true;
            }
        }else if(IS_STRING(iter)){
            ObjectString* string = AS_STRING(iter);
            if((size_t)index < string->length){
                char chars[2] = {string->chars[index++], '\0'};
                R(a + 2) = OBJECT_VAL(copyStringRaw(vm, chars, 1));
                hasNext = true;
            }
        }else if(IS_FILE(iter)){
            ObjectFile* file = AS_FILE(iter);
            if(!file->isOpen || file->handle == NULL){
                runtimeError(vm, "Cannot iterate a closed file.");
                return VM_RUNTIME_ERROR;
            }

            char buffer[1024];
            if(fgets(buffer, sizeof(buffer), file->handle) != NULL){
                size_t len = strlen(buffer);
                if(len > 0 && buffer[len - 1] == '\n'){
                    buffer[--len] = '\0';
                }

                R(a + 2) = OBJECT_VAL(copyString(vm, buffer, (int)len));
                index++;
                hasNext = true;
            }else if(ferror(file->handle)){
                runtimeError(vm, "Could not read from file while iterating.");
                return VM_RUNTIME_ERROR;
            }
        }else{
            runtimeError(vm, "Object is not iterable.");
            return VM_RUNTIME_ERROR;
        }
        R(a + 1) = NUM_VAL(index);

        if(!hasNext){
            frame->ip += sBx;
        }
    } DISPATCH();

    DO_OP_BUILD_MAP:
    {
        int a = GET_ARG_A(instruction);
        R(a) = OBJECT_VAL(newMap(vm));        
    } DISPATCH();

    DO_OP_SYSTEM:
    {
        int a = GET_ARG_A(instruction);
        int b = GET_ARG_B(instruction);
        
        Value cmd = R(b);
        if(!IS_STRING(cmd)){
            runtimeError(vm, "System command expected to be a string.");
            return VM_RUNTIME_ERROR;
        }
        
        int rawStatus = system(AS_STRING(cmd)->chars);
        int status = normalizeSystemStatus(rawStatus);
        Value statusVal = NUM_VAL((double)status);
        R(a) = statusVal;

        ObjectString* exitKey = copyString(vm, "_exit_code", 10);
        globalSetName(vm, frame->globals, exitKey, statusVal);
    } DISPATCH();

    DO_OP_DEFER:
    {
        Value closureVal = R(GET_ARG_A(instruction));
        if(vm->deferCnt - frame->deferBase >= MAX_DEFERS){
            runtimeError(vm, "Exceeded maximum defer count (%d).", MAX_DEFERS);
            return VM_RUNTIME_ERROR;
        }
        if(!IS_CLOSURE(closureVal)){
            runtimeError(vm, "Defer operand must be a closure.");
            return VM_RUNTIME_ERROR;
        }
        if(vm->deferCnt == vm->deferCapacity){
            int capacity = GROW_CAPACITY(vm->deferCapacity);
            vm->defers = GROW_ARRAY(vm, ObjectClosure*, vm->defers, vm->deferCapacity, capacity);
            vm->deferCapacity = capacity;
        }
        vm->defers[vm->deferCnt++] = AS_CLOSURE(closureVal);
    } DISPATCH();

    DO_OP_RETURN:
    {
        int a = GET_ARG_A(instruction);
        int b = GET_ARG_B(instruction);

        if(vm->deferCnt > frame->deferBase){
            ObjectClosure* deferClosure = vm->defers[--vm->deferCnt];
            frame->ip--;  // step back to re-execute return after defer

            push(vm, OBJECT_VAL(deferClosure));
            if(!call(vm, deferClosure, 0, vm->stackTop)){
                return VM_RUNTIME_ERROR;
            }
            frame = &vm->frames[vm->frameCount - 1];
            DISPATCH();
        }

        closeUpvalues(vm, &R(0));

        Value result = (b > 1) ? R(a) : NULL_VAL;

        Value* calleeBase = frame->base;

        if(frame->closure->func->type == TYPE_MODULE){
            vm->imports[--vm->importCount]->status = MODULE_LOADED;
            vm->curGlobal = vm->importCount > 0
                ? &vm->imports[vm->importCount - 1]->members
                : &vm->globals;
        }

        vm->frameCount--;

        if(vm->frameCount == 0){
            vm->stackTop = calleeBase;
            push(vm, result);
            return VM_OK;
        }   // save the result

        frame = &vm->frames[vm->frameCount - 1];

        vm->stackTop = frame->base + frame->closure->func->maxRegSlots;

        calleeBase[0] = result; // place return value in caller's register 0
    } DISPATCH();
    
    #undef DISPATCH

}

static bool call(VM* vm, ObjectClosure* closure, int argCnt, Value* initializedTop){
    if(argCnt != closure->func->arity){
        runtimeError(vm, "Expected %d args but got %d.", closure->func->arity, argCnt);
        return false;
    }

    if(vm->frameCount == FRAMES_MAX){
        runtimeError(vm, "Stack overflow.");
        return false;
    }

    Value* newBase = vm->stackTop - argCnt - 1; // -1 to skip func self
    if(newBase + closure->func->maxRegSlots >= vm->stack + STACK_MAX){
        runtimeError(vm, "Stack overflow.");
        return false;
    }

    CallFrame* frame = &vm->frames[vm->frameCount++];   // 0-indexing++ to actual count
    frame->closure = closure;
    frame->ip = closure->func->chunk.code;
    frame->base = newBase;
    frame->globals = closure->globals;
    frame->deferBase = vm->deferCnt;

    Value* firstLocal = frame->base + argCnt + 1;
    Value* newStackTop = frame->base + closure->func->maxRegSlots;
    assert(initializedTop >= firstLocal);
    assert(initializedTop <= vm->stack + STACK_MAX);

    Value* clearFrom = initializedTop > firstLocal ? initializedTop : firstLocal;
    for(Value* slot = clearFrom; slot < newStackTop; slot++){
        *slot = NULL_VAL;
    }

    vm->stackTop = newStackTop;

    return true;
}

static bool callMethod(VM* vm, Value receiver, Object* method, int argCnt, Value* initializedTop){
    vm->stackTop[-argCnt - 1] = receiver;
    if(method->type != OBJECT_CFUNC){
        return call(vm, AS_CLOSURE(OBJECT_VAL(method)), argCnt, initializedTop);
    }

    CFunc cfunc = AS_CFUNC(OBJECT_VAL(method));
    Value result = cfunc(vm, argCnt, vm->stackTop - argCnt);
    if(vm->hadRuntimeError){
        return false;
    }

    vm->stackTop -= argCnt + 1;
    push(vm, result);
    return true;
}

static bool callValue(VM* vm, Value callee, int argCnt, Value* initializedTop){
    if(IS_OBJECT(callee)){
        switch(OBJECT_TYPE(callee)){
            case OBJECT_CLASS:{
                ObjectClass* klass = AS_CLASS(callee);
                vm->stackTop[-argCnt - 1] = OBJECT_VAL(newInstance(vm, klass));
                if(!IS_NULL(klass->initializer)){
                    if (!call(vm, AS_CLOSURE(klass->initializer), argCnt, initializedTop)){
                        return false;
                    }
                }else if(argCnt != 0){  // no initializer found but got arguments
                    runtimeError(vm, "Expected 0 arguments but got %d.", argCnt);
                    return false;
                }
                return true;
            }
            case OBJECT_BOUND_METHOD:{
                ObjectBoundMethod* bound = AS_BOUND_METHOD(callee);
                return callMethod(
                    vm,
                    bound->receiver,
                    bound->method,
                    argCnt,
                    initializedTop
                );
            }
            case OBJECT_CLOSURE:
                return call(vm, AS_CLOSURE(callee), argCnt, initializedTop);
            case OBJECT_CFUNC:{
                CFunc cfunc = AS_CFUNC(callee);
                Value result = cfunc(vm, argCnt, vm->stackTop - argCnt);

                if(vm->hadRuntimeError){  
                    return false;
                }

                vm->stackTop -= (argCnt + 1); 
                push(vm, result);
                return true;
            }
            default:
                break;
        }
    }
    runtimeError(vm, "Can only call functions and classes.");
    return false;
}

InterpreterStatus vmCallStack(VM* vm, int argCount){
    assert(vm->frameCount == 0);
    assert(vm->stackTop == vm->stack + argCount + 1);

    if(!callValue(vm, vm->stack[0], argCount, vm->stackTop)){
        return VM_RUNTIME_ERROR;
    }

    // Native calls and classes without an initializer already left their result.
    return vm->frameCount == 0 ? VM_OK : run(vm);
}

void runtimeError(VM* vm, const char* format, ...){
    va_list args;
    va_start(args, format);
    vsnprintf(vm->lastError, sizeof(vm->lastError), format, args);
    va_end(args);
    size_t length = strlen(vm->lastError);
    vmWriteError(vm, vm->lastError, length);
    if(length == 0 || vm->lastError[length - 1] != '\n'){
        vmWriteErrorCString(vm, "\n");
    }

    for(int i = vm->frameCount - 1; i >= 0; i--){
        const CallFrame* frame = &vm->frames[i];
        const ObjectFunc* func = frame->closure->func;
        // Dispatch advances ip before executing the instruction.
        size_t next = (size_t)(frame->ip - func->chunk.code);
        if(next == 0 || next > func->chunk.count) continue;

        char location[24];
        snprintf(location, sizeof(location), ":%d", func->chunk.lines[next - 1]);
        vmWriteErrorCString(vm, "  at ");
        vmWriteErrorCString(vm, func->srcName ? func->srcName->chars : "<script>");
        vmWriteErrorCString(vm, location);
        if(func->name != NULL){
            vmWriteErrorCString(vm, " in ");
            vmWriteErrorCString(vm, func->name->chars);
        }
        vmWriteErrorCString(vm, "\n");
    }

    vm->hadRuntimeError = true;
}

_Noreturn void raiseVMError(VM* vm, InterpreterStatus status, const char* message){
    runtimeError(vm, "%s", message);
    unwindVM(vm, status);
}

_Noreturn void unwindVM(VM* vm, InterpreterStatus status){
    vm->errorStatus = status;

    if(vm->errorTarget != NULL){
        longjmp(*vm->errorTarget, 1);
    }

    // Any VM entry point that can allocate or push must install an error target
    abort();
}
