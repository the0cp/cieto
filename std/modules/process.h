#ifndef CIETO_MODULES_PROCESS_H
#define CIETO_MODULES_PROCESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct VM VM;
typedef struct ObjectMap ObjectMap;
typedef struct ObjectModule ObjectModule;

typedef struct{
    char* data;
    size_t len;
    size_t capacity;
}ProcBuffer;

typedef enum{
    PROC_OUTPUT_CAPTURE,
    PROC_OUTPUT_INHERIT,
    PROC_OUTPUT_DISCARD
}ProcOutputMode;

typedef struct{
    const char* cwd;
    ObjectMap* env;
    const char* stdinData;
    size_t stdinLen;
    uint32_t timeoutMs;
    ProcOutputMode stdoutMode;
    ProcOutputMode stderrMode;
}ProcOpts;

typedef struct{
    int code;
    bool timedOut;
    ProcBuffer out;
    ProcBuffer err;
}ProcRes;

void freeProcBuffer(ProcBuffer* buf);
bool appendProcBuffer(ProcBuffer* buf, const char* data, size_t len);
bool appendProcChar(ProcBuffer* buf, char ch);

bool runProc(
    VM* vm,
    char** argv,
    const ProcOpts* opts,
    ProcRes* res
);

void initProcessModule(VM* vm, ObjectModule* module);

#endif
