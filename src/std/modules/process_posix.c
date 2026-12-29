#ifndef _WIN32

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "object.h"
#include "value.h"
#include "vm.h"

#include "process.h"

extern char** environ;

typedef struct{
    char** items;
    size_t count;
}EnvList;

static void writeChildData(int fd, const char* text, size_t len){
    while(len > 0){
        ssize_t wrote = write(fd, text, len);
        if(wrote > 0){
            text += wrote;
            len -= (size_t)wrote;
        }else if(wrote < 0 && errno == EINTR){
            continue;
        }else{
            break;
        }
    }
}

static void closeFd(int fd){
    if(fd >= 0){
        close(fd);
    }
}

// Owned process I/O descriptors must not alias the standard descriptor slots.
static bool moveFdAboveStdio(int* fd){
    if(*fd > STDERR_FILENO){
        return true;
    }

    int moved;
    do{
        moved = fcntl(*fd, F_DUPFD, STDERR_FILENO + 1);
    }while(moved < 0 && errno == EINTR);

    if(moved < 0){
        return false;
    }

    close(*fd);
    *fd = moved;
    return true;
}

static bool makeProcPipe(int fds[2]){
    if(pipe(fds) != 0){
        return false;
    }

    if(moveFdAboveStdio(&fds[0]) && moveFdAboveStdio(&fds[1]) &&
       fcntl(fds[0], F_SETFD, FD_CLOEXEC) == 0 && fcntl(fds[1], F_SETFD, FD_CLOEXEC) == 0){
        return true;
    }

    int error = errno;
    closeFd(fds[0]);
    closeFd(fds[1]);
    fds[0] = -1;
    fds[1] = -1;
    errno = error;
    return false;
}

static int openNullOutput(void){
    int fd;
    do{
        fd = open("/dev/null", O_WRONLY);
    }while(fd < 0 && errno == EINTR);
    if(fd < 0){
        return -1;
    }
    if(moveFdAboveStdio(&fd)){
        return fd;
    }

    int error = errno;
    close(fd);
    errno = error;
    return -1;
}

static bool dupFd(int oldFd, int newFd){
    int result;
    do{
        result = dup2(oldFd, newFd);
    }while(result < 0 && errno == EINTR);
    return result >= 0;
}

static void envListFree(EnvList* list){
    for(size_t i = 0; i < list->count; i++){
        free(list->items[i]);
    }
    free(list->items);
}

static bool envEntryEq(const char* entry, ObjectString* key){
    const char* equal = strchr(entry, '=');
    size_t len = equal != NULL ? (size_t)(equal - entry) : strlen(entry);
    return len == key->length && memcmp(entry, key->chars, len) == 0;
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

static bool buildEnv(VM* vm, const char* name, ObjectMap* env, EnvList* list){
    list->items = NULL;
    list->count = 0;
    if(env == NULL || env->table.count == 0){
        return true;
    }

    size_t inherited = 0;
    while(environ[inherited] != NULL){
        inherited++;
    }

    if(inherited > SIZE_MAX - (size_t)env->table.count - 1){
        runtimeError(vm, "%s environment is too large.\n", name);
        return false;
    }

    list->items = (char**)calloc(
        inherited + (size_t)env->table.count + 1,
        sizeof(char*)
    );
    if(list->items == NULL){
        runtimeError(vm, "%s could not allocate the environment.\n", name);
        return false;
    }

    for(size_t i = 0; i < inherited; i++){
        if(envHasKey(env, environ[i])){
            continue;
        }

        char* copy = strdup(environ[i]);
        if(copy == NULL){
            envListFree(list);
            runtimeError(vm, "%s could not allocate the environment.\n", name);
            return false;
        }
        list->items[list->count++] = copy;
    }

    for(int i = 0; i < env->table.capacity; i++){
        Entry* entry = &env->table.entries[i];
        if(IS_EMPTY(entry->key)){
            continue;
        }
        if(!appendEnv(list, AS_STRING(entry->key), AS_STRING(entry->value))){
            envListFree(list);
            runtimeError(vm, "%s could not allocate the environment.\n", name);
            return false;
        }
    }

    return true;
}

static ssize_t readOutput(int fd, ProcBuffer* buf){
    char chunk[8192];
    ssize_t got;
    do{
        got = read(fd, chunk, sizeof(chunk));
    }while(got < 0 && errno == EINTR);
    if(got > 0 && !appendProcBuffer(buf, chunk, (size_t)got)){
        errno = ENOMEM;
        return -1;
    }
    return got;
}

static ssize_t writeInput(int fd, const char* data, size_t len){
    sigset_t mask;
    sigset_t oldMask;
    sigset_t pending;
    sigemptyset(&mask);
    sigaddset(&mask, SIGPIPE);

    int error = pthread_sigmask(SIG_BLOCK, &mask, &oldMask);
    if(error != 0){
        errno = error;
        return -1;
    }

    bool hadPending = true;
    if(sigpending(&pending) == 0){
        hadPending = sigismember(&pending, SIGPIPE) == 1;
    }

    ssize_t wrote;
    do{
        wrote = write(fd, data, len);
    }while(wrote < 0 && errno == EINTR);

    int writeError = wrote < 0 ? errno : 0;
    if(wrote == 0){
        wrote = -1;
        writeError = EIO;
    }
    if(wrote < 0 && writeError == EPIPE && !hadPending &&
        sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE) == 1){
        int signal;
        sigwait(&mask, &signal);
    }

    int restoreError = pthread_sigmask(SIG_SETMASK, &oldMask, NULL);
    if(restoreError != 0 && wrote >= 0){
        wrote = -1;
        writeError = restoreError;
    }
    errno = writeError;
    return wrote;
}

static bool setNonBlocking(int fd){
    int flags = fcntl(fd, F_GETFL);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

static int procExitCode(int status){
    if(WIFEXITED(status)){
        return WEXITSTATUS(status);
    }

    if(WIFSIGNALED(status)){
        return 128 + WTERMSIG(status);
    }

    return -1;
}

typedef struct{
    ProcRun* run;
    pid_t* pids;
    pid_t pgid;
    int live;
    // stdin writer, final stdout reader, then one stderr reader per stage.
    struct pollfd* fds;
    int exitFd;
    uint64_t deadline;
    const sigset_t* previousMask;
}ProcGroup;

static bool monotonicMs(uint64_t* millis){
    struct timespec now;
    if(clock_gettime(CLOCK_MONOTONIC, &now) != 0){
        return false;
    }
    *millis = (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
    return true;
}

// Check cancellation during both launch and I/O, even when no pipe is ready.
static bool waitInterval(ProcGroup* group, int* waitMs){
    *waitMs = group->pgid != 0 || group->deadline != 0 || group->previousMask != NULL ? 20 : -1;
    if(group->previousMask != NULL){
        sigset_t pending;
        if(sigpending(&pending) != 0){
            return false;
        }
        if((sigismember(&pending, SIGINT) && !sigismember(group->previousMask, SIGINT)) ||
           (sigismember(&pending, SIGTERM) && !sigismember(group->previousMask, SIGTERM))){
            errno = EINTR;
            return false;
        }
    }
    if(group->deadline != 0){
        uint64_t now;
        if(!monotonicMs(&now)){
            return false;
        }
        if(now >= group->deadline){
            group->run->timedOut = true;
            *waitMs = 0;
        }else if(group->deadline - now < 20){
            *waitMs = (int)(group->deadline - now);
        }
    }
    return true;
}

static _Noreturn void failStart(const ProcOpts* opts, int report, unsigned char code, const char* message){
    // A broken inherited stderr must not kill this child before it reports the failure.
    signal(SIGPIPE, SIG_IGN);
    const char* name = procName(opts);
    writeChildData(STDERR_FILENO, name, strlen(name));
    writeChildData(STDERR_FILENO, ": ", 2);
    writeChildData(STDERR_FILENO, message, strlen(message));
    writeChildData(report, (const char*)&code, 1);
    _exit(code);
}

// Successful exec closes the report pipe. A program that exits 127 has still started.
static bool confirmStart(ProcGroup* group, ProcStage* stage, int fd){
    for(;;){
        // Without a deadline or deferred signals, read can wait for exec directly.
        if(group->deadline != 0 || group->previousMask != NULL){
            int waitMs;
            if(!waitInterval(group, &waitMs)){
                return false;
            }
            struct pollfd report = {fd, POLLIN, 0};
            int ready = poll(&report, 1, waitMs);
            if(ready == 0 && group->run->timedOut){
                return true;
            }
            if(ready == 0 || (ready < 0 && errno == EINTR)){
                continue;
            }
            if(ready < 0){
                return false;
            }
        }

        unsigned char code;
        ssize_t size = read(fd, &code, 1);
        if(size < 0 && errno == EINTR){
            continue;
        }
        if(size < 0){
            return false;
        }
        stage->started = size == 0;
        if(!stage->started){
            stage->code = code;
            stage->hasCode = true;
        }
        return true;
    }
}

static bool reapChildren(ProcGroup* group, int flags, bool recordCodes){
    for(int i = 0; i < group->run->count; i++){
        pid_t pid = group->pids[i];
        if(pid == 0){
            continue;
        }
        int status;
        pid_t waited;
        do{
            waited = waitpid(pid, &status, flags);
        }while(waited < 0 && errno == EINTR);
        if(waited == 0){
            continue;
        }
        if(waited < 0){
            return false;
        }
        group->pids[i] = 0;
        group->live--;
        ProcStage* stage = &group->run->stages[i];
        if(recordCodes && stage->started){
            stage->code = procExitCode(status);
            stage->hasCode = true;
        }
    }
    return true;
}

static bool stopGroup(ProcGroup* group){
    if(group->pgid != 0){
        if(kill(-group->pgid, SIGKILL) != 0 && errno != ESRCH){
            return false;
        }
        group->pgid = 0;
    }
    if(group->live == 0){
        return true;
    }

    // A child can fail before joining its group. Never signal an already reaped PID.
    for(int i = 0; i < group->run->count; i++){
        pid_t pid = group->pids[i];
        if(pid > 0 && kill(pid, SIGKILL) != 0 && errno != ESRCH){
            return false;
        }
    }
    return reapChildren(group, 0, false);
}

static bool collectProc(ProcGroup* group, const ProcOpts* opts, bool cancelled){
    ProcRun* run = group->run;
    struct pollfd* fds = group->fds;
    size_t count = (size_t)run->count + 2;
    size_t openPipes = 0;
    for(size_t i = 0; i < count; i++){
        if(fds[i].fd >= 0){
            openPipes++;
        }
    }

    size_t inputOffset = 0;
#ifdef SYS_pidfd_open
    int watched = -1;
#endif
    while(openPipes > 0 || group->live > 0){
        if(group->live > 0){
            int flags = group->pgid == 0 && openPipes == 0 ? 0 : WNOHANG;
            if(!reapChildren(group, flags, true)){
                return false;
            }
            if(group->live == 0){
                // Descendants may still own the captured streams.
                if(!stopGroup(group)){
                    return false;
                }
                if(openPipes == 0){
                    break;
                }
            }
        }

        int waitMs = 0;
        if(!cancelled && !waitInterval(group, &waitMs)){
            return false;
        }
        if(cancelled || run->timedOut){
            cancelled = true;
            if(!stopGroup(group)){
                return false;
            }
            if(fds[0].fd >= 0){
                close(fds[0].fd);
                fds[0].fd = -1;
                openPipes--;
            }
            waitMs = 0;
        }

#ifdef SYS_pidfd_open
        // EOF can precede waitpid readiness. Watch one live child across cancellation
        // checks without changing the host's SIGCHLD policy. A failed open leaves
        // fd = -1, so poll falls back to the regular timeout on older kernels.
        if(openPipes == 0 && group->live > 0){
            if(watched < 0 || group->pids[watched] == 0){
                closeFd(group->exitFd);
                do{
                    watched++;
                }while(group->pids[watched] == 0);
                group->exitFd = syscall(SYS_pidfd_open, group->pids[watched], 0);
            }
            struct pollfd child = {group->exitFd, POLLIN, 0};
            if(poll(&child, 1, waitMs) < 0 && errno != EINTR){
                return false;
            }
            continue;
        }
#endif
        int ready = poll(fds, count, waitMs);
        if(ready < 0 && errno == EINTR){
            continue;
        }
        if(ready < 0){
            return false;
        }
        if(ready == 0){
            if(cancelled){
                break;
            }
            continue;
        }

        for(size_t i = 0; i < count; i++){
            struct pollfd* pipe = &fds[i];
            if(pipe->revents == 0){
                continue;
            }
            if(pipe->revents & POLLNVAL){
                errno = EBADF;
                return false;
            }
            if(i == 0){
                size_t left = opts->stdinLen - inputOffset;
                size_t size = left < 64 * 1024 ? left : 64 * 1024;
                ssize_t wrote = writeInput(pipe->fd, opts->stdinData + inputOffset, size);
                if(wrote > 0){
                    inputOffset += (size_t)wrote;
                    if(inputOffset < opts->stdinLen){
                        continue;
                    }
                }else if(errno == EAGAIN || errno == EWOULDBLOCK){
                    continue;
                }else if(errno != EPIPE && errno != ECONNRESET){
                    return false;
                }
            }else{
                ProcBuffer* buf = i == 1 ? &run->out : &run->stages[i - 2].err;
                ssize_t got = readOutput(pipe->fd, buf);
                if(got > 0){
                    continue;
                }
                if(got < 0){
                    return false;
                }
            }
            close(pipe->fd);
            pipe->fd = -1;
            openPipes--;
        }
    }
    return true;
}

static bool startStage(
    ProcGroup* group,
    const ProcOpts* opts,
    char** env,
    int index,
    int* input,
    int nullFd
){
    ProcStage* stage = &group->run->stages[index];
    bool last = index == group->run->count - 1;
    bool captureOut = !last || opts->stdoutMode == PROC_OUTPUT_CAPTURE;
    bool captureErr = opts->stderrMode == PROC_OUTPUT_CAPTURE;
    int out[2] = {-1, -1};
    int err[2] = {-1, -1};
    int report[2] = {-1, -1};
    int error;
    bool ok = false;

    if((captureOut && !makeProcPipe(out)) ||
       (captureErr && !makeProcPipe(err)) ||
       !makeProcPipe(report)){
        goto cleanup;
    }

    pid_t pid = fork();
    if(pid < 0){
        goto cleanup;
    }
    if(pid == 0){
        int outFd = captureOut ? out[1] : opts->stdoutMode == PROC_OUTPUT_DISCARD ? nullFd : -1;
        int errFd = captureErr ? err[1] : opts->stderrMode == PROC_OUTPUT_DISCARD ? nullFd : -1;

        // dup2 removes FD_CLOEXEC only on the three streams this stage owns.
        if((errFd >= 0 && !dupFd(errFd, STDERR_FILENO)) ||
           (*input >= 0 && !dupFd(*input, STDIN_FILENO)) ||
           (outFd >= 0 && !dupFd(outFd, STDOUT_FILENO))){
            failStart(opts, report[1], 126, "failed to redirect process streams\n");
        }
        closeFd(nullFd);
        if(procNeedsGroup(opts) && setpgid(0, group->pgid) != 0){
            failStart(opts, report[1], 126, "failed to create process group\n");
        }
        if(group->previousMask != NULL && sigprocmask(SIG_SETMASK, group->previousMask, NULL) != 0){
            failStart(opts, report[1], 126, "failed to restore signal mask\n");
        }
        if(opts->cwd != NULL && chdir(opts->cwd) != 0){
            failStart(opts, report[1], 127, "failed to enter cwd\n");
        }
        if(env != NULL){
            environ = env;
        }

        execvp(stage->argv[0], stage->argv);
        failStart(opts, report[1], 127, "failed to execute process\n");
    }

    group->pids[index] = pid;
    group->live++;
    if(procNeedsGroup(opts)){
        if(group->pgid == 0){
            group->pgid = pid;
        }
        // The child also calls setpgid before exec, so either side can win the race.
        setpgid(pid, group->pgid);
    }

    closeFd(*input);
    *input = -1;
    if(last){
        group->fds[1].fd = out[0];
    }else{
        *input = out[0];
    }
    out[0] = -1;
    group->fds[2 + (size_t)index].fd = err[0];
    err[0] = -1;
    close(report[1]);
    report[1] = -1;
    ok = confirmStart(group, stage, report[0]);

cleanup:
    error = errno;
    closeFd(out[0]);
    closeFd(out[1]);
    closeFd(err[0]);
    closeFd(err[1]);
    closeFd(report[0]);
    closeFd(report[1]);
    errno = error;
    return ok;
}

bool runProc(VM* vm, const ProcOpts* opts, ProcRun* run){
    EnvList env = {0};
    if(!buildEnv(vm, procName(opts), opts->env, &env)){
        return false;
    }

    size_t count = (size_t)run->count + 2;
    ProcGroup group = {.run = run, .exitFd = -1};
    group.fds = calloc(count, sizeof(struct pollfd));
    group.pids = calloc((size_t)run->count, sizeof(pid_t));
    if(group.fds == NULL || group.pids == NULL){
        free(group.fds);
        free(group.pids);
        envListFree(&env);
        runtimeError(vm, "%s could not allocate process state.\n", procName(opts));
        return false;
    }
    for(size_t i = 0; i < count; i++){
        group.fds[i] = (struct pollfd){-1, i == 0 ? POLLOUT : POLLIN, 0};
    }

    sigset_t previous;
    int input = -1;
    int nullFd = -1;
    int error;
    const char* failure = NULL;
    bool cancelled = false;

    // Defer CLI termination until its separate process group has been reaped.
    // Embedded VMs leave the host's signal policy alone.
    if(procNeedsGroup(opts) && vm->exitPolicy == EXIT_PROCESS){
        sigset_t mask;
        sigemptyset(&mask);
        sigaddset(&mask, SIGINT);
        sigaddset(&mask, SIGTERM);
        int status = pthread_sigmask(SIG_BLOCK, &mask, &previous);
        if(status != 0){
            errno = status;
            failure = "block termination signals";
            goto cleanup;
        }
        group.previousMask = &previous;
    }

    if(opts->timeoutMs > 0){
        if(!monotonicMs(&group.deadline)){
            failure = "read the monotonic clock";
            goto cleanup;
        }
        group.deadline += opts->timeoutMs;
    }

    if((opts->stdoutMode == PROC_OUTPUT_DISCARD || opts->stderrMode == PROC_OUTPUT_DISCARD) &&
       (nullFd = openNullOutput()) < 0){
        failure = "open /dev/null";
        goto cleanup;
    }

    if(opts->stdinData != NULL){
        int pipe[2];
        if(!makeProcPipe(pipe)){
            failure = "create stdin pipe";
            goto cleanup;
        }
        input = pipe[0];
        if(opts->stdinLen == 0){
            close(pipe[1]);
        }else{
            group.fds[0].fd = pipe[1];
            if(!setNonBlocking(pipe[1])){
                failure = "configure stdin pipe";
                goto cleanup;
            }
        }
    }

    for(int i = 0; i < run->count; i++){
        if(!startStage(&group, opts, env.items, i, &input, nullFd)){
            failure = "start process";
            goto cleanup;
        }
        if(!run->stages[i].started || run->timedOut){
            cancelled = true;
            break;
        }
    }
    closeFd(input);
    input = -1;
    if(!collectProc(&group, opts, cancelled)){
        failure = "communicate with process";
    }

cleanup:
    error = errno;
    if(failure != NULL){
        stopGroup(&group);
    }
    closeFd(input);
    closeFd(nullFd);
    closeFd(group.exitFd);
    for(size_t i = 0; i < count; i++){
        closeFd(group.fds[i].fd);
    }
    free(group.fds);
    free(group.pids);
    envListFree(&env);
    if(group.previousMask != NULL){
        pthread_sigmask(SIG_SETMASK, &previous, NULL);
    }
    if(failure != NULL){
        runtimeError(vm, "%s could not %s: %s.\n", procName(opts), failure, strerror(error));
        return false;
    }
    return true;
}

#endif
