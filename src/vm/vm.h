#ifndef CIETO_VM_H
#define CIETO_VM_H

#include "hashtable.h"
#include "object.h"
#include "instruction.h"
#include "global_env.h"
#include "writer.h"

#include <setjmp.h>
#include <stddef.h>

typedef struct Chunk Chunk;
typedef struct Object Object;
typedef struct Compiler Compiler;

typedef enum{
    VM_OK,
    VM_COMPILE_ERROR,
    VM_RUNTIME_ERROR,
    VM_OUT_OF_MEMORY,
    VM_SCRIPT_EXIT
}InterpreterStatus;

#define FRAMES_MAX 64
#define STACK_MAX (FRAMES_MAX * 256)
#define MAX_DEFERS 255
#define VM_ERROR_MESSAGE_MAX 512

typedef void(*VMWriteFunc)(const char* text, size_t length, void* userData);

typedef struct CompileOpts{
    bool foldConst;
    bool eliminateMoves;
}CompileOpts;

typedef struct CallFrame{
    ObjectClosure* closure;
    Instruction* ip;
    Value* base;
    GlobalEnv* globals;   // point to defining module's global env for global access
    int deferBase;
}CallFrame;

typedef struct InvokeTarget{
    Object* method;
    CFunc builtin;
}InvokeTarget;

typedef struct CieHandle{
    VM* vm;
    Value value;
    struct CieHandle* prev;
    struct CieHandle* next;
}CieHandle;

typedef enum{
    GC_MODE_AUTO,
    GC_MODE_MANUAL,
    GC_MODE_OFF
}GCMode;

typedef struct GCStats{
    size_t count;
    size_t bytesBefore;
    size_t bytesAfter;
    size_t bytesTotalFreed;

    double totalMs;
    double maxPauseMs;
    double markMs;
    double internMs;
    double sweepMs;
}GCStats;

typedef struct VM{
    Value* stackTop;         // for alloc new CallFrame
    HashTable strings;

    GlobalEnv globals;
    GlobalEnv* curGlobal;
    ObjectModule* imports[FRAMES_MAX];
    int importCount;
    HashTable modCache;
    Object* objects;
    ObjectString* initString;
    ObjectUpvalue* openUpvalues;    // descending locations
    CallFrame frames[FRAMES_MAX];
    int frameCount;
    // Frames own consecutive slices of this LIFO stack.
    ObjectClosure** defers;
    int deferCnt;
    int deferCapacity;
    InvokeTarget* pendingInvokes;
    int pendingInvokeCnt;
    int pendingInvokeCapacity;

    size_t bytesAllocated;
    size_t nextGC;
    size_t gcThreshold;

    GCMode gcMode;
    bool gcRunning;
    GCStats gcStats;

    Compiler* compiler;
    uint64_t hash_seed;

    int argc;
    const char** argv;

    bool hadRuntimeError;

    /* Borrowed string result and explicitly retained host values. */
    Value apiResult;
    CieHandle* handles;

    /* Recovery point for failures that cannot be threaded through every VM helper. */
    jmp_buf* errorTarget;
    InterpreterStatus errorStatus;

    /* Only the CLI owns the process. The file runner captures os.exit instead. */
    enum { EXIT_PROCESS, EXIT_DISABLED, EXIT_SCRIPT } exitPolicy;
    int exitCode;
    enum { DIAG_UNREPORTED, DIAG_REPORTING, DIAG_REPORTED } reportState;

    /*
     * Most recent compilation or runtime error.
     * The message remains available after recover().
    */
    char lastError[VM_ERROR_MESSAGE_MAX];

    Writer output;
    Writer errOutput;

    // Keep the first registers next to the VM state without moving live values.
    Value stack[STACK_MAX];
}VM;

bool initVM(VM* vm, int argc, const char* argv[]);
void freeVM(VM* vm);
void resetStack(VM* vm);
void recover(VM* vm);
void push(VM* vm, Value value);
Value pop(VM* vm);
Value peek(VM* vm, int distance);

InterpreterStatus interpret(VM* vm, const char* code, const char* srcName);
InterpreterStatus interpretWithOpts(
    VM* vm,
    const char* code,
    const char* srcName,
    const CompileOpts* opts
);
/* Enter from the host with [callee, args...] and leave one result on success. */
InterpreterStatus vmCallStack(VM* vm, int argCount);
/* Enter with an empty stack. On success the stack stays empty and the cache owns the module. */
InterpreterStatus vmImport(VM* vm, ObjectString* spec, ObjectModule** result);

void vmWrite(VM* vm, const char* text, size_t length);
void vmWriteCString(VM* vm, const char* text);
void vmWriteError(VM* vm, const char* text, size_t length);
void vmWriteErrorCString(VM* vm, const char* text);

void runtimeError(VM* vm, const char* format, ...);
_Noreturn void unwindVM(VM* vm, InterpreterStatus status);
_Noreturn void raiseVMError(VM* vm, InterpreterStatus status, const char* message);

#endif // CIETO_VM_H
