#ifdef _WIN32

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include "object.h"
#include "value.h"
#include "vm.h"

#include "process.h"

// A larger read alone still wakes for each small pipeful on Windows.
enum { PROC_PIPE_BYTES = 16 * 1024 };

typedef struct{
    HANDLE pipe;
    HANDLE thread;
    ProcBuffer* buf;
    bool ok;
}PipeRead;

typedef struct{
    HANDLE pipe;
    const char* data;
    size_t len;
    bool ok;
}PipeWrite;

typedef struct{
    char** items;
    size_t count;
}EnvList;

static DWORD WINAPI readPipeThread(LPVOID raw){
    PipeRead* read = (PipeRead*)raw;
    char chunk[PROC_PIPE_BYTES];
    DWORD got = 0;

    for(;;){
        if(!ReadFile(read->pipe, chunk, sizeof(chunk), &got, NULL)){
            if(GetLastError() != ERROR_BROKEN_PIPE){
                read->ok = false;
            }
            break;
        }
        if(got == 0){
            break;
        }
        if(read->ok && !appendProcBuffer(read->buf, chunk, (size_t)got)){
            read->ok = false;
        }
    }

    CloseHandle(read->pipe);
    return read->ok ? 0 : 1;
}

static DWORD WINAPI writePipeThread(LPVOID raw){
    PipeWrite* write = (PipeWrite*)raw;
    size_t offset = 0;

    while(offset < write->len){
        size_t remaining = write->len - offset;
        DWORD size = remaining > 64 * 1024 ? 64 * 1024 : (DWORD)remaining;
        DWORD wrote = 0;

        BOOL ok = WriteFile(write->pipe, write->data + offset, size, &wrote, NULL);
        if(ok && wrote > 0){
            offset += (size_t)wrote;
            continue;
        }

        DWORD error = ok ? ERROR_WRITE_FAULT : GetLastError();
        write->ok = error == ERROR_BROKEN_PIPE ||
            error == ERROR_NO_DATA ||
            error == ERROR_PIPE_NOT_CONNECTED;
        break;
    }

    CloseHandle(write->pipe);
    return write->ok ? 0 : 1;
}

static HANDLE makeJob(void){
    HANDLE job = CreateJobObjectA(NULL, NULL);
    if(job == NULL){
        return NULL;
    }

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info;
    ZeroMemory(&info, sizeof(info));
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if(!SetInformationJobObject(
        job,
        JobObjectExtendedLimitInformation,
        &info,
        sizeof(info)
    )){
        DWORD error = GetLastError();
        CloseHandle(job);
        SetLastError(error);
        return NULL;
    }

    return job;
}

static bool makePipe(HANDLE* readEnd, HANDLE* writeEnd, bool parentReads){
    *readEnd = NULL;
    *writeEnd = NULL;

    SECURITY_ATTRIBUTES attrs;
    attrs.nLength = sizeof(attrs);
    attrs.lpSecurityDescriptor = NULL;
    attrs.bInheritHandle = TRUE;

    if(!CreatePipe(readEnd, writeEnd, &attrs, PROC_PIPE_BYTES)){
        return false;
    }

    HANDLE parentEnd = parentReads ? *readEnd : *writeEnd;
    if(!SetHandleInformation(parentEnd, HANDLE_FLAG_INHERIT, 0)){
        DWORD error = GetLastError();
        CloseHandle(*readEnd);
        CloseHandle(*writeEnd);
        *readEnd = NULL;
        *writeEnd = NULL;
        SetLastError(error);
        return false;
    }

    return true;
}

static void closeProcHandle(HANDLE* handle){
    if(*handle != NULL && *handle != INVALID_HANDLE_VALUE){
        CloseHandle(*handle);
    }
    *handle = NULL;
}

static HANDLE makeNullHandle(DWORD access){
    SECURITY_ATTRIBUTES attrs;
    attrs.nLength = sizeof(attrs);
    attrs.lpSecurityDescriptor = NULL;
    attrs.bInheritHandle = TRUE;

    return CreateFileA(
        "NUL",
        access,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        &attrs,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        NULL
    );
}

static HANDLE copyStdHandle(DWORD id, DWORD nullAccess){
    HANDLE source = GetStdHandle(id);
    if(source == NULL || source == INVALID_HANDLE_VALUE){
        return makeNullHandle(nullAccess);
    }

    HANDLE copy = NULL;
    if(!DuplicateHandle(
        GetCurrentProcess(),
        source,
        GetCurrentProcess(),
        &copy,
        0,
        TRUE,
        DUPLICATE_SAME_ACCESS
    )){
        return NULL;
    }
    return copy;
}

static bool makeChildOutput(
    ProcOutputMode mode,
    DWORD stdHandle,
    HANDLE* parentRead,
    HANDLE* childOutput
){
    if(mode == PROC_OUTPUT_CAPTURE){
        return makePipe(parentRead, childOutput, true);
    }

    *childOutput = mode == PROC_OUTPUT_DISCARD ?
        makeNullHandle(GENERIC_WRITE) : copyStdHandle(stdHandle, GENERIC_WRITE);
    return *childOutput != NULL && *childOutput != INVALID_HANDLE_VALUE;
}

static bool reportStartError(
    const ProcOpts* opts,
    HANDLE inheritedError,
    DWORD error,
    ProcStage* stage
){
    char msg[128];
    int len = snprintf(
        msg,
        sizeof(msg),
        "%s: failed to start process: %lu\n",
        procName(opts),
        (unsigned long)error
    );
    if(len < 0){
        return false;
    }
    if(len >= (int)sizeof(msg)){
        len = (int)sizeof(msg) - 1;
    }

    if(opts->stderrMode == PROC_OUTPUT_CAPTURE){
        return appendProcBuffer(&stage->err, msg, (size_t)len);
    }
    if(opts->stderrMode == PROC_OUTPUT_INHERIT){
        DWORD wrote;
        WriteFile(inheritedError, msg, (DWORD)len, &wrote, NULL);
    }
    return true;
}

// Follow the argument parsing rules used by the Microsoft C runtime.
static bool needsQuote(const char* arg){
    if(arg[0] == '\0'){
        return true;
    }

    for(const char* c = arg; *c != '\0'; c++){
        if(*c == ' ' || *c == '\t' || *c == '"'){
            return true;
        }
    }

    return false;
}

static bool appendQuotedArg(ProcBuffer* cmd, const char* arg){
    if(!needsQuote(arg)){
        return appendProcBuffer(cmd, arg, strlen(arg));
    }

    if(!appendProcChar(cmd, '"')){
        return false;
    }

    int slashes = 0;
    for(const char* c = arg; *c != '\0'; c++){
        if(*c == '\\'){
            slashes++;
            continue;
        }

        if(*c == '"'){
            for(int i = 0; i < slashes * 2 + 1; i++){
                if(!appendProcChar(cmd, '\\')){
                    return false;
                }
            }
            slashes = 0;
            if(!appendProcChar(cmd, '"')){
                return false;
            }
            continue;
        }

        for(int i = 0; i < slashes; i++){
            if(!appendProcChar(cmd, '\\')){
                return false;
            }
        }
        slashes = 0;

        if(!appendProcChar(cmd, *c)){
            return false;
        }
    }

    for(int i = 0; i < slashes * 2; i++){
        if(!appendProcChar(cmd, '\\')){
            return false;
        }
    }

    return appendProcChar(cmd, '"');
}

static bool buildCmdLine(char** argv, ProcBuffer* cmd){
    for(int i = 0; argv[i] != NULL; i++){
        if(i > 0 && !appendProcChar(cmd, ' ')){
            return false;
        }

        if(!appendQuotedArg(cmd, argv[i])){
            return false;
        }
    }

    return true;
}

static void envListFree(EnvList* list){
    for(size_t i = 0; i < list->count; i++){
        free(list->items[i]);
    }
    free(list->items);
}

static bool envEntryEq(const char* entry, ObjectString* key){
    if(entry[0] == '='){
        return false;
    }

    const char* equal = strchr(entry, '=');
    size_t len = equal != NULL ? (size_t)(equal - entry) : strlen(entry);
    return len == key->length && _strnicmp(entry, key->chars, len) == 0;
}

static bool envHasKey(ObjectMap* env, const char* entry){
    for(int i = 0; i < env->table.capacity; i++){
        Entry* item = &env->table.entries[i];
        if(!IS_EMPTY(item->key) && envEntryEq(entry, AS_STRING(item->key))){
            return true;
        }
    }
    return false;
}

static bool checkEnvNames(VM* vm, const char* name, ObjectMap* env){
    for(int i = 0; i < env->table.capacity; i++){
        Entry* left = &env->table.entries[i];
        if(IS_EMPTY(left->key)){
            continue;
        }

        ObjectString* leftKey = AS_STRING(left->key);
        for(int j = i + 1; j < env->table.capacity; j++){
            Entry* right = &env->table.entries[j];
            if(IS_EMPTY(right->key)){
                continue;
            }

            ObjectString* rightKey = AS_STRING(right->key);
            if(leftKey->length == rightKey->length &&
                _strnicmp(leftKey->chars, rightKey->chars, leftKey->length) == 0){
                runtimeError(vm, "%s env names must be unique ignoring case on Windows.\n", name);
                return false;
            }
        }
    }

    return true;
}

static bool appendEnv(EnvList* list, ObjectString* key, ObjectString* value){
    if(key->length > SIZE_MAX - value->length - 2){
        return false;
    }

    size_t len = key->length + value->length + 1;
    char* entry = (char*)malloc(len + 1);
    if(entry == NULL){
        return false;
    }

    memcpy(entry, key->chars, key->length);
    entry[key->length] = '=';
    memcpy(entry + key->length + 1, value->chars, value->length);
    entry[len] = '\0';
    list->items[list->count++] = entry;
    return true;
}

static int cmpEnv(const void* left, const void* right){
    const char* a = *(const char* const*)left;
    const char* b = *(const char* const*)right;
    return _stricmp(a, b);
}

static bool buildEnv(VM* vm, const char* name, ObjectMap* env, char** block){
    *block = NULL;
    if(env == NULL || env->table.count == 0){
        return true;
    }
    if(!checkEnvNames(vm, name, env)){
        return false;
    }

    LPCH raw = GetEnvironmentStringsA();
    if(raw == NULL){
        runtimeError(vm, "%s could not read the environment.\n", name);
        return false;
    }

    size_t inherited = 0;
    for(const char* item = raw; *item != '\0'; item += strlen(item) + 1){
        inherited++;
    }

    if(inherited > SIZE_MAX - (size_t)env->table.count){
        FreeEnvironmentStringsA(raw);
        runtimeError(vm, "%s environment is too large.\n", name);
        return false;
    }

    EnvList list = {0};
    list.items = (char**)calloc(inherited + (size_t)env->table.count, sizeof(char*));
    if(list.items == NULL){
        FreeEnvironmentStringsA(raw);
        runtimeError(vm, "%s could not allocate the environment.\n", name);
        return false;
    }

    for(const char* item = raw; *item != '\0'; item += strlen(item) + 1){
        if(envHasKey(env, item)){
            continue;
        }

        char* copy = strdup(item);
        if(copy == NULL){
            FreeEnvironmentStringsA(raw);
            envListFree(&list);
            runtimeError(vm, "%s could not allocate the environment.\n", name);
            return false;
        }
        list.items[list.count++] = copy;
    }
    FreeEnvironmentStringsA(raw);

    for(int i = 0; i < env->table.capacity; i++){
        Entry* entry = &env->table.entries[i];
        if(IS_EMPTY(entry->key)){
            continue;
        }
        if(!appendEnv(&list, AS_STRING(entry->key), AS_STRING(entry->value))){
            envListFree(&list);
            runtimeError(vm, "%s could not allocate the environment.\n", name);
            return false;
        }
    }

    qsort(list.items, list.count, sizeof(char*), cmpEnv);

    size_t size = 1;
    for(size_t i = 0; i < list.count; i++){
        size_t len = strlen(list.items[i]) + 1;
        if(size > SIZE_MAX - len){
            envListFree(&list);
            runtimeError(vm, "%s environment is too large.\n", name);
            return false;
        }
        size += len;
    }

    char* data = (char*)calloc(size, 1);
    if(data == NULL){
        envListFree(&list);
        runtimeError(vm, "%s could not allocate the environment.\n", name);
        return false;
    }

    char* next = data;
    for(size_t i = 0; i < list.count; i++){
        size_t len = strlen(list.items[i]) + 1;
        memcpy(next, list.items[i], len);
        next += len;
    }

    envListFree(&list);
    *block = data;
    return true;
}

typedef struct{
    HANDLE process;
    PipeRead err;
}Child;

typedef struct{
    char* env;
    HANDLE job;
    HANDLE childIn;
    PipeRead out;
    Child* children;
    ULONGLONG deadline;
}ProcGroup;

static bool startReader(PipeRead* reader, ProcBuffer* buf){
    reader->buf = buf;
    reader->ok = true;
    reader->thread = CreateThread(NULL, 0, readPipeThread, reader, 0, NULL);
    return reader->thread != NULL;
}

static bool finishReader(PipeRead* reader){
    if(reader->thread == NULL){
        closeProcHandle(&reader->pipe);
        return true;
    }
    DWORD waited = WaitForSingleObject(reader->thread, INFINITE);
    closeProcHandle(&reader->thread);
    return waited == WAIT_OBJECT_0 && reader->ok;
}

static bool startStage(ProcGroup* group, const ProcOpts* opts, ProcRun* run, int index){
    ProcStage* stage = &run->stages[index];
    Child* child = &group->children[index];
    bool last = index == run->count - 1;
    HANDLE nextIn = NULL;
    HANDLE childOut = NULL;
    HANDLE childErr = NULL;
    ProcBuffer cmd = {0};
    PROCESS_INFORMATION pi = {0};
    DWORD error;
    bool ok = false;

    if(last){
        if(!makeChildOutput(opts->stdoutMode, STD_OUTPUT_HANDLE, &group->out.pipe, &childOut)){
            goto cleanup;
        }
    }else if(!makePipe(&nextIn, &childOut, true)){
        goto cleanup;
    }
    if(!makeChildOutput(opts->stderrMode, STD_ERROR_HANDLE, &child->err.pipe, &childErr)){
        goto cleanup;
    }
    if(!buildCmdLine(stage->argv, &cmd)){
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        goto cleanup;
    }

    STARTUPINFOA si = {0};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = group->childIn;
    si.hStdOutput = childOut;
    si.hStdError = childErr;
    DWORD flags = CREATE_NO_WINDOW | (group->job != NULL ? CREATE_SUSPENDED : 0);
    if(!CreateProcessA(NULL, cmd.storage->chars, NULL, NULL, TRUE, flags, group->env, opts->cwd, &si, &pi)){
        if(!reportStartError(opts, childErr, GetLastError(), stage)){
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            goto cleanup;
        }
        stage->hasCode = true;
        stage->code = 127;
        ok = true;
        goto cleanup;
    }
    child->process = pi.hProcess;
    if(group->job != NULL){
        if(!AssignProcessToJobObject(group->job, pi.hProcess) ||
           ResumeThread(pi.hThread) == (DWORD)-1){
            goto cleanup;
        }
    }
    stage->started = true;

    // Only the next child may inherit this read end. The producer must never
    // keep its own pipe open for reading after the consumer exits.
    closeProcHandle(&group->childIn);
    if(nextIn != NULL && !SetHandleInformation(nextIn, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)){
        goto cleanup;
    }
    group->childIn = nextIn;
    nextIn = NULL;

    if(child->err.pipe != NULL && !startReader(&child->err, &stage->err)){
        goto cleanup;
    }
    if(last && group->out.pipe != NULL && !startReader(&group->out, &run->out)){
        goto cleanup;
    }
    ok = true;

cleanup:
    error = GetLastError();
    freeProcBuffer(&cmd);
    closeProcHandle(&pi.hThread);
    closeProcHandle(&childOut);
    closeProcHandle(&childErr);
    closeProcHandle(&nextIn);
    SetLastError(error);
    return ok;
}

static DWORD timeLeft(const ProcGroup* group){
    if(group->deadline == 0){
        return INFINITE;
    }
    ULONGLONG now = GetTickCount64();
    return now >= group->deadline ? 0 : (DWORD)(group->deadline - now);
}

static bool collectProc(ProcGroup* group, ProcRun* run, bool cancelled){
    // Use a single deadline regardless of stage count. After a cancellation,
    // still record results for stages that have already exited.
    for(int i = 0; i < run->count; i++){
        ProcStage* stage = &run->stages[i];
        if(!stage->started){
            break;
        }
        HANDLE process = group->children[i].process;
        DWORD waited = WaitForSingleObject(process, cancelled ? 0 : timeLeft(group));
        if(waited == WAIT_TIMEOUT){
            if(!cancelled){
                run->timedOut = true;
                cancelled = true;
            }
            continue;
        }
        DWORD code;
        if(waited != WAIT_OBJECT_0 || !GetExitCodeProcess(process, &code)){
            return false;
        }
        stage->code = (int)code;
        stage->hasCode = true;
    }
    return true;
}

bool runProc(VM* vm, const ProcOpts* opts, ProcRun* run){
    ProcGroup group = {0};
    if(!buildEnv(vm, procName(opts), opts->env, &group.env)){
        return false;
    }
    group.children = calloc((size_t)run->count, sizeof(Child));
    if(group.children == NULL){
        free(group.env);
        runtimeError(vm, "%s could not allocate process state.\n", procName(opts));
        return false;
    }

    PipeWrite input = {NULL, opts->stdinData, opts->stdinLen, true};
    HANDLE writer = NULL;
    bool cancelled = false;
    const char* failure = NULL;
    DWORD error;
    if(opts->timeoutMs > 0){
        group.deadline = GetTickCount64() + opts->timeoutMs;
    }
    if(procNeedsGroup(opts)){
        group.job = makeJob();
        if(group.job == NULL){
            failure = "create process job";
            goto cleanup;
        }
    }

    if(opts->stdinData != NULL){
        if(!makePipe(&group.childIn, &input.pipe, false)){
            failure = "prepare stdin";
            goto cleanup;
        }
        if(opts->stdinLen == 0){
            closeProcHandle(&input.pipe);
        }
    }else{
        group.childIn = copyStdHandle(STD_INPUT_HANDLE, GENERIC_READ);
        if(group.childIn == NULL || group.childIn == INVALID_HANDLE_VALUE){
            failure = "prepare stdin";
            goto cleanup;
        }
    }

    for(int i = 0; i < run->count; i++){
        if(timeLeft(&group) == 0){
            run->timedOut = true;
            cancelled = true;
            break;
        }
        if(!startStage(&group, opts, run, i)){
            failure = "start process";
            goto cleanup;
        }
        if(!run->stages[i].started){
            cancelled = true;
            break;
        }
    }

    if(!cancelled && input.pipe != NULL){
        writer = CreateThread(NULL, 0, writePipeThread, &input, 0, NULL);
        if(writer == NULL){
            failure = "start stdin writer";
            goto cleanup;
        }
    }
    if(!collectProc(&group, run, cancelled)){
        failure = "wait for process";
    }

cleanup:
    error = GetLastError();
    free(group.env);
    closeProcHandle(&group.childIn);
    if(writer == NULL){
        closeProcHandle(&input.pipe);
    }

    // Closing the kill-on-close Job also releases pipes held by descendants.
    // Join every process and I/O worker before freeing their buffers.
    closeProcHandle(&group.job);
    for(int i = 0; i < run->count; i++){
        Child* child = &group.children[i];
        if(child->process != NULL){
            if(!run->stages[i].hasCode){
                // Includes a suspended process if assigning it to the Job failed.
                TerminateProcess(child->process, 1);
                WaitForSingleObject(child->process, INFINITE);
            }
            closeProcHandle(&child->process);
        }
        if(!finishReader(&child->err) && failure == NULL){
            failure = "read stderr";
            error = ERROR_READ_FAULT;
        }
    }
    free(group.children);
    if(!finishReader(&group.out) && failure == NULL){
        failure = "read stdout";
        error = ERROR_READ_FAULT;
    }
    if(writer != NULL){
        DWORD waited = WaitForSingleObject(writer, INFINITE);
        closeProcHandle(&writer);
        if((waited != WAIT_OBJECT_0 || !input.ok) && failure == NULL){
            failure = "write stdin";
            error = ERROR_WRITE_FAULT;
        }
    }

    if(failure != NULL){
        runtimeError(vm, "%s could not %s: %lu.\n", procName(opts), failure, (unsigned long)error);
        return false;
    }
    return true;
}

#endif
