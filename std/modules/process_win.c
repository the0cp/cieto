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

typedef struct{
    HANDLE pipe;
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
    char chunk[4096];
    DWORD got = 0;

    while(ReadFile(read->pipe, chunk, sizeof(chunk), &got, NULL) && got > 0){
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

static void stopProc(HANDLE process, HANDLE job){
    if(job != NULL){
        TerminateJobObject(job, 1);
    }
    TerminateProcess(process, 1);
    WaitForSingleObject(process, INFINITE);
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

    if(!CreatePipe(readEnd, writeEnd, &attrs, 0)){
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
    ProcOutputMode mode,
    HANDLE inheritedError,
    DWORD error,
    ProcRes* res
){
    char msg[128];
    int len = snprintf(
        msg,
        sizeof(msg),
        "process.run: failed to start process: %lu\n",
        (unsigned long)error
    );
    if(len < 0){
        return false;
    }
    if(len >= (int)sizeof(msg)){
        len = (int)sizeof(msg) - 1;
    }

    if(mode == PROC_OUTPUT_CAPTURE){
        return appendProcBuffer(&res->err, msg, (size_t)len);
    }
    if(mode == PROC_OUTPUT_INHERIT){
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

static bool checkEnvNames(VM* vm, ObjectMap* env){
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
                runtimeError(vm, "process.run env names must be unique ignoring case on Windows.\n");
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

static bool buildEnv(VM* vm, ObjectMap* env, char** block){
    *block = NULL;
    if(env == NULL || env->table.count == 0){
        return true;
    }
    if(!checkEnvNames(vm, env)){
        return false;
    }

    LPCH raw = GetEnvironmentStringsA();
    if(raw == NULL){
        runtimeError(vm, "process.run could not read the environment.\n");
        return false;
    }

    size_t inherited = 0;
    for(const char* item = raw; *item != '\0'; item += strlen(item) + 1){
        inherited++;
    }

    if(inherited > SIZE_MAX - (size_t)env->table.count){
        FreeEnvironmentStringsA(raw);
        runtimeError(vm, "process.run environment is too large.\n");
        return false;
    }

    EnvList list = {0};
    list.items = (char**)calloc(inherited + (size_t)env->table.count, sizeof(char*));
    if(list.items == NULL){
        FreeEnvironmentStringsA(raw);
        runtimeError(vm, "process.run could not allocate the environment.\n");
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
            runtimeError(vm, "process.run could not allocate the environment.\n");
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
            runtimeError(vm, "process.run could not allocate the environment.\n");
            return false;
        }
    }

    qsort(list.items, list.count, sizeof(char*), cmpEnv);

    size_t size = 1;
    for(size_t i = 0; i < list.count; i++){
        size_t len = strlen(list.items[i]) + 1;
        if(size > SIZE_MAX - len){
            envListFree(&list);
            runtimeError(vm, "process.run environment is too large.\n");
            return false;
        }
        size += len;
    }

    char* data = (char*)calloc(size, 1);
    if(data == NULL){
        envListFree(&list);
        runtimeError(vm, "process.run could not allocate the environment.\n");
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

bool runProc(
    VM* vm,
    char** argv,
    const ProcOpts* opts,
    ProcRes* res
){
    char* env = NULL;
    if(!buildEnv(vm, opts->env, &env)){
        return false;
    }

    ProcBuffer cmd = {0};
    HANDLE parentOut = NULL;
    HANDLE childOut = NULL;
    HANDLE parentErr = NULL;
    HANDLE childErr = NULL;
    HANDLE childIn = NULL;
    HANDLE parentIn = NULL;
    HANDLE job = NULL;
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    PipeRead outJob = {NULL, &res->out, true};
    PipeRead errJob = {NULL, &res->err, true};
    PipeWrite inJob = {NULL, opts->stdinData, opts->stdinLen, true};
    HANDLE workers[3] = {0};
    DWORD workerCount = 0;

    bool hasInput = opts->stdinData != NULL;
    bool captureOut = opts->stdoutMode == PROC_OUTPUT_CAPTURE;
    bool captureErr = opts->stderrMode == PROC_OUTPUT_CAPTURE;
    bool processStarted = false;
    bool processFinished = false;
    bool workersFinished = false;
    bool success = false;
    const char* failure = NULL;
    DWORD error = ERROR_SUCCESS;

    if(!makeChildOutput(
        opts->stdoutMode,
        STD_OUTPUT_HANDLE,
        &parentOut,
        &childOut
    )){
        failure = "prepare stdout";
        error = GetLastError();
        goto cleanup;
    }

    if(!makeChildOutput(
        opts->stderrMode,
        STD_ERROR_HANDLE,
        &parentErr,
        &childErr
    )){
        failure = "prepare stderr";
        error = GetLastError();
        goto cleanup;
    }

    if(hasInput){
        if(!makePipe(&childIn, &parentIn, false)){
            failure = "prepare stdin";
            error = GetLastError();
            goto cleanup;
        }
    }else{
        childIn = copyStdHandle(STD_INPUT_HANDLE, GENERIC_READ);
        if(childIn == NULL || childIn == INVALID_HANDLE_VALUE){
            failure = "prepare stdin";
            error = GetLastError();
            goto cleanup;
        }
    }

    if(!buildCmdLine(argv, &cmd)){
        failure = "allocate command line";
        goto cleanup;
    }

    if(opts->timeoutMs > 0){
        job = makeJob();
        if(job == NULL){
            failure = "create process job";
            error = GetLastError();
            goto cleanup;
        }
    }

    STARTUPINFOA si;
    ZeroMemory(&si, sizeof(si));

    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = childIn;
    si.hStdOutput = childOut;
    si.hStdError = childErr;

    BOOL started = CreateProcessA(
        NULL,
        cmd.data,
        NULL,
        NULL,
        TRUE,
        CREATE_NO_WINDOW | (job != NULL ? CREATE_SUSPENDED : 0),
        env,
        opts->cwd,
        &si,
        &pi
    );
    DWORD startError = started ? ERROR_SUCCESS : GetLastError();

    free(env);
    env = NULL;
    freeProcBuffer(&cmd);

    if(!started){
        if(!reportStartError(opts->stderrMode, childErr, startError, res)){
            failure = "allocate process error";
            goto cleanup;
        }
        res->code = 127;
        success = true;
        goto cleanup;
    }
    processStarted = true;

    closeProcHandle(&childIn);
    closeProcHandle(&childOut);
    closeProcHandle(&childErr);

    if(job != NULL){
        if(!AssignProcessToJobObject(job, pi.hProcess)){
            failure = "assign process job";
            error = GetLastError();
            goto cleanup;
        }
        if(ResumeThread(pi.hThread) == (DWORD)-1){
            failure = "resume process";
            error = GetLastError();
            goto cleanup;
        }
    }

    if(captureOut){
        outJob.pipe = parentOut;
        workers[workerCount] = CreateThread(NULL, 0, readPipeThread, &outJob, 0, NULL);
        if(workers[workerCount] == NULL){
            failure = "start stdout reader";
            error = GetLastError();
            goto cleanup;
        }
        parentOut = NULL;
        workerCount++;
    }

    if(captureErr){
        errJob.pipe = parentErr;
        workers[workerCount] = CreateThread(NULL, 0, readPipeThread, &errJob, 0, NULL);
        if(workers[workerCount] == NULL){
            failure = "start stderr reader";
            error = GetLastError();
            goto cleanup;
        }
        parentErr = NULL;
        workerCount++;
    }

    if(hasInput){
        if(opts->stdinLen == 0){
            closeProcHandle(&parentIn);
        }else{
            inJob.pipe = parentIn;
            workers[workerCount] = CreateThread(NULL, 0, writePipeThread, &inJob, 0, NULL);
            if(workers[workerCount] == NULL){
                failure = "start stdin writer";
                error = GetLastError();
                goto cleanup;
            }
            parentIn = NULL;
            workerCount++;
        }
    }

    DWORD timeout = opts->timeoutMs == 0 ? INFINITE : opts->timeoutMs;
    DWORD waited = WaitForSingleObject(pi.hProcess, timeout);
    if(waited == WAIT_TIMEOUT){
        waited = WaitForSingleObject(pi.hProcess, 0);
        if(waited == WAIT_TIMEOUT){
            if(!TerminateJobObject(job, 1)){
                DWORD terminateError = GetLastError();
                waited = WaitForSingleObject(pi.hProcess, 0);
                if(waited != WAIT_OBJECT_0){
                    failure = "terminate timed out process";
                    error = terminateError;
                    goto cleanup;
                }
            }else{
                res->timedOut = true;
                waited = WaitForSingleObject(pi.hProcess, INFINITE);
                if(waited != WAIT_OBJECT_0){
                    failure = "wait for timed out process";
                    error = waited == WAIT_FAILED ? GetLastError() : ERROR_SUCCESS;
                    goto cleanup;
                }
            }
        }else if(waited != WAIT_OBJECT_0){
            failure = "wait for process";
            error = waited == WAIT_FAILED ? GetLastError() : ERROR_SUCCESS;
            goto cleanup;
        }
    }else if(waited != WAIT_OBJECT_0){
        failure = "wait for process";
        error = waited == WAIT_FAILED ? GetLastError() : ERROR_SUCCESS;
        goto cleanup;
    }
    processFinished = true;

    closeProcHandle(&job);

    for(DWORD i = 0; i < workerCount; i++){
        if(WaitForSingleObject(workers[i], INFINITE) != WAIT_OBJECT_0){
            failure = "wait for process I/O worker";
            error = GetLastError();
            goto cleanup;
        }
    }
    workersFinished = true;

    DWORD exitCode = 0;
    if(!res->timedOut && !GetExitCodeProcess(pi.hProcess, &exitCode)){
        failure = "read process exit code";
        error = GetLastError();
        goto cleanup;
    }

    if(!outJob.ok || !errJob.ok){
        failure = "allocate process output";
        goto cleanup;
    }

    if(!inJob.ok){
        failure = "write process stdin";
        goto cleanup;
    }

    if(!res->timedOut){
        res->code = (int)exitCode;
    }
    success = true;

cleanup:
    free(env);
    freeProcBuffer(&cmd);
    closeProcHandle(&childIn);
    closeProcHandle(&childOut);
    closeProcHandle(&childErr);
    closeProcHandle(&parentIn);
    closeProcHandle(&parentOut);
    closeProcHandle(&parentErr);

    if(processStarted && !processFinished){
        stopProc(pi.hProcess, job);
    }
    closeProcHandle(&job);

    if(!workersFinished){
        for(DWORD i = 0; i < workerCount; i++){
            WaitForSingleObject(workers[i], INFINITE);
        }
    }
    for(DWORD i = 0; i < workerCount; i++){
        closeProcHandle(&workers[i]);
    }
    closeProcHandle(&pi.hThread);
    closeProcHandle(&pi.hProcess);

    if(failure != NULL){
        if(error != ERROR_SUCCESS){
            runtimeError(
                vm,
                "process.run could not %s: %lu.\n",
                failure,
                (unsigned long)error
            );
        }else{
            runtimeError(vm, "process.run could not %s.\n", failure);
        }
    }
    return success;
}

#endif
