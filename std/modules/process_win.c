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
        CloseHandle(job);
        return NULL;
    }

    return job;
}

static bool makePipe(HANDLE* readEnd, HANDLE* writeEnd, bool parentReads){
    SECURITY_ATTRIBUTES attrs;
    attrs.nLength = sizeof(attrs);
    attrs.lpSecurityDescriptor = NULL;
    attrs.bInheritHandle = TRUE;

    if(!CreatePipe(readEnd, writeEnd, &attrs, 0)){
        return false;
    }

    HANDLE parentEnd = parentReads ? *readEnd : *writeEnd;
    if(!SetHandleInformation(parentEnd, HANDLE_FLAG_INHERIT, 0)){
        CloseHandle(*readEnd);
        CloseHandle(*writeEnd);
        return false;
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

    HANDLE outRead = INVALID_HANDLE_VALUE;
    HANDLE outWrite = INVALID_HANDLE_VALUE;
    HANDLE errRead = INVALID_HANDLE_VALUE;
    HANDLE errWrite = INVALID_HANDLE_VALUE;
    HANDLE inRead = INVALID_HANDLE_VALUE;
    HANDLE inWrite = INVALID_HANDLE_VALUE;
    bool hasInput = opts->stdinData != NULL;

    if(!makePipe(&outRead, &outWrite, true)){
        free(env);
        runtimeError(vm, "process.run could not create pipes.\n");
        return false;
    }

    if(!makePipe(&errRead, &errWrite, true)){
        free(env);
        CloseHandle(outRead);
        CloseHandle(outWrite);
        runtimeError(vm, "process.run could not create pipes.\n");
        return false;
    }

    if(hasInput && !makePipe(&inRead, &inWrite, false)){
        free(env);
        CloseHandle(outRead);
        CloseHandle(outWrite);
        CloseHandle(errRead);
        CloseHandle(errWrite);
        runtimeError(vm, "process.run could not create pipes.\n");
        return false;
    }

    ProcBuffer cmd = {0};
    if(!buildCmdLine(argv, &cmd)){
        free(env);
        CloseHandle(outRead);
        CloseHandle(outWrite);
        CloseHandle(errRead);
        CloseHandle(errWrite);
        if(hasInput){
            CloseHandle(inRead);
            CloseHandle(inWrite);
        }
        runtimeError(vm, "process.run could not allocate command line.\n");
        return false;
    }

    HANDLE job = NULL;
    if(opts->timeoutMs > 0){
        job = makeJob();
        if(job == NULL){
            free(env);
            freeProcBuffer(&cmd);
            CloseHandle(outRead);
            CloseHandle(outWrite);
            CloseHandle(errRead);
            CloseHandle(errWrite);
            if(hasInput){
                CloseHandle(inRead);
                CloseHandle(inWrite);
            }
            runtimeError(vm, "process.run could not create process job.\n");
            return false;
        }
    }

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));

    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = hasInput ? inRead : GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = outWrite;
    si.hStdError = errWrite;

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

    free(env);
    freeProcBuffer(&cmd);
    CloseHandle(outWrite);
    CloseHandle(errWrite);
    if(hasInput){
        CloseHandle(inRead);
    }

    if(!started){
        DWORD errCode = GetLastError();
        CloseHandle(outRead);
        CloseHandle(errRead);
        if(hasInput){
            CloseHandle(inWrite);
        }
        if(job != NULL){
            CloseHandle(job);
        }

        char msg[128];
        int len = snprintf(
            msg,
            sizeof(msg),
            "process.run: failed to start process: %lu\n",
            (unsigned long)errCode
        );
        if(len >= (int)sizeof(msg)){
            len = (int)sizeof(msg) - 1;
        }
        if(len < 0 || !appendProcBuffer(&res->err, msg, (size_t)len)){
            runtimeError(vm, "process.run could not allocate process error.\n");
            return false;
        }

        res->code = 127;
        return true;
    }

    if(job != NULL &&
        (!AssignProcessToJobObject(job, pi.hProcess) || ResumeThread(pi.hThread) == (DWORD)-1)){
        CloseHandle(outRead);
        CloseHandle(errRead);
        if(hasInput){
            CloseHandle(inWrite);
        }
        stopProc(pi.hProcess, job);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(job);
        runtimeError(vm, "process.run could not start process job.\n");
        return false;
    }

    PipeRead outJob = {outRead, &res->out, true};
    PipeRead errJob = {errRead, &res->err, true};
    HANDLE readers[2] = {0};
    readers[0] = CreateThread(NULL, 0, readPipeThread, &outJob, 0, NULL);
    if(readers[0] == NULL){
        CloseHandle(outRead);
        CloseHandle(errRead);
        if(hasInput){
            CloseHandle(inWrite);
        }
        stopProc(pi.hProcess, job);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        if(job != NULL){
            CloseHandle(job);
        }
        runtimeError(vm, "process.run could not start output readers.\n");
        return false;
    }

    readers[1] = CreateThread(NULL, 0, readPipeThread, &errJob, 0, NULL);
    if(readers[1] == NULL){
        CloseHandle(errRead);
        if(hasInput){
            CloseHandle(inWrite);
        }
        stopProc(pi.hProcess, job);
        WaitForSingleObject(readers[0], INFINITE);
        CloseHandle(readers[0]);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        if(job != NULL){
            CloseHandle(job);
        }
        runtimeError(vm, "process.run could not start output readers.\n");
        return false;
    }

    PipeWrite inJob = {inWrite, opts->stdinData, opts->stdinLen, true};
    HANDLE workers[3] = {readers[0], readers[1], NULL};
    DWORD workerCount = 2;
    if(hasInput){
        if(opts->stdinLen == 0){
            CloseHandle(inWrite);
        }else{
            workers[workerCount] = CreateThread(NULL, 0, writePipeThread, &inJob, 0, NULL);
            if(workers[workerCount] == NULL){
                CloseHandle(inWrite);
                stopProc(pi.hProcess, job);
                WaitForMultipleObjects(2, readers, TRUE, INFINITE);
                CloseHandle(readers[0]);
                CloseHandle(readers[1]);
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                if(job != NULL){
                    CloseHandle(job);
                }
                runtimeError(vm, "process.run could not start stdin writer.\n");
                return false;
            }
            workerCount++;
        }
    }

    DWORD timeout = opts->timeoutMs == 0 ? INFINITE : opts->timeoutMs;
    DWORD waited = WaitForSingleObject(pi.hProcess, timeout);
    bool waitOk = true;
    if(waited == WAIT_TIMEOUT){
        waited = WaitForSingleObject(pi.hProcess, 0);
        if(waited == WAIT_TIMEOUT){
            if(!TerminateJobObject(job, 1)){
                waited = WaitForSingleObject(pi.hProcess, 0);
                if(waited != WAIT_OBJECT_0){
                    waitOk = false;
                    stopProc(pi.hProcess, job);
                }
            }else{
                res->timedOut = true;
                waited = WaitForSingleObject(pi.hProcess, INFINITE);
                waitOk = waited == WAIT_OBJECT_0;
            }
        }else if(waited != WAIT_OBJECT_0){
            waitOk = false;
            stopProc(pi.hProcess, job);
        }
    }else if(waited != WAIT_OBJECT_0){
        waitOk = false;
        stopProc(pi.hProcess, job);
    }

    if(job != NULL){
        CloseHandle(job);
    }

    DWORD workerWait = WaitForMultipleObjects(workerCount, workers, TRUE, INFINITE);

    DWORD exitCode = 0;
    bool gotCode = res->timedOut || GetExitCodeProcess(pi.hProcess, &exitCode);

    for(DWORD i = 0; i < workerCount; i++){
        CloseHandle(workers[i]);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if(!waitOk || workerWait != WAIT_OBJECT_0 || !gotCode){
        runtimeError(vm, "process.run could not wait for process.\n");
        return false;
    }

    if(!outJob.ok || !errJob.ok){
        runtimeError(vm, "process.run could not allocate process output.\n");
        return false;
    }

    if(!inJob.ok){
        runtimeError(vm, "process.run failed while writing stdin.\n");
        return false;
    }

    if(!res->timedOut){
        res->code = (int)exitCode;
    }
    return true;
}

#endif
