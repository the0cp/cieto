#ifndef CIETO_MODULES_PROCESS_H
#define CIETO_MODULES_PROCESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct VM VM;
typedef struct ObjectMap ObjectMap;
typedef struct CieModule ObjectModule;
typedef struct ObjectString ObjectString;

typedef struct{
    // Readers fill only chars. The VM adopts the buffer after all readers finish.
    ObjectString* storage;
    size_t len;
    size_t capacity;
    uint32_t limit;  // Zero leaves a buffer unbounded, including Windows command lines.
    bool truncated;
}ProcBuffer;

typedef enum{
    PROC_OUTPUT_CAPTURE,
    PROC_OUTPUT_INHERIT,
    PROC_OUTPUT_DISCARD
}ProcOutputMode;

typedef struct{
    bool pipeline;
    const char* cwd;
    ObjectMap* env;
    const char* stdinData;
    size_t stdinLen;
    uint32_t timeoutMs;
    uint32_t maxCaptureBytes;
    ProcOutputMode stdoutMode;
    ProcOutputMode stderrMode;
}ProcOpts;

typedef struct{
    char** argv;
    ProcBuffer err;
    bool started;
    bool hasCode;
    int code;
}ProcStage;

typedef struct{
    ProcStage* stages;
    int count;
    bool timedOut;
    ProcBuffer out;
}ProcRun;

static inline const char* procName(const ProcOpts* opts){
    return opts->pipeline ? "process.pipeline" : "process.run";
}

static inline bool procNeedsGroup(const ProcOpts* opts){
    return opts->pipeline || opts->timeoutMs > 0;
}

typedef struct{
    char** items;
    size_t count;
}ProcEnv;

bool initProcEnv(ProcEnv* list, size_t inherited, const ObjectMap* env);
bool inheritProcEnv(ProcEnv* list, const ObjectMap* env, const char* item);
bool appendProcOverrides(ProcEnv* list, const ObjectMap* env);
void freeProcEnv(ProcEnv* list);

void freeProcBuffer(ProcBuffer* buf);
bool appendProcBuffer(ProcBuffer* buf, const char* data, size_t len);
bool appendProcChar(ProcBuffer* buf, char ch);

bool runProc(VM* vm, const ProcOpts* opts, ProcRun* run);

void initProcessModule(VM* vm, ObjectModule* module);

#endif
