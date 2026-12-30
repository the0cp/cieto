#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "object.h"
#include "registry.h"
#include "value.h"
#include "vm.h"

#include "process.h"

void freeProcBuffer(ProcBuffer* buf){
    free(buf->storage);
    *buf = (ProcBuffer){0};
}

static bool growProcBuffer(ProcBuffer* buf, size_t need){
    if(need <= buf->capacity){
        return true;
    }

    size_t capacity = buf->capacity < 256 ? 256 : buf->capacity;
    while(capacity < need){
        if(capacity > SIZE_MAX / 2){
            return false;
        }
        capacity *= 2;
    }

    if(buf->limit != 0 && capacity > buf->limit){
        capacity = buf->limit;
    }
    if(capacity > SIZE_MAX - sizeof(ObjectString) - 1){
        return false;
    }
    ObjectString* storage = realloc(buf->storage, sizeof(ObjectString) + capacity + 1);
    if(storage == NULL){
        return false;
    }

    buf->storage = storage;
    buf->capacity = capacity;
    return true;
}

bool appendProcBuffer(ProcBuffer* buf, const char* data, size_t len){
    // Keep draining the pipe even after the retained prefix is full.
    if(buf->limit != 0 && len > buf->limit - buf->len){
        len = buf->limit - buf->len;
        buf->truncated = true;
    }
    if(len == 0){
        return true;
    }

    if(len > SIZE_MAX - buf->len){
        return false;
    }

    size_t need = buf->len + len;
    if(!growProcBuffer(buf, need)){
        return false;
    }

    memcpy(buf->storage->chars + buf->len, data, len);
    buf->len += len;
    buf->storage->chars[buf->len] = '\0';
    return true;
}

bool appendProcChar(ProcBuffer* buf, char ch){
    return appendProcBuffer(buf, &ch, 1);
}

static bool strEq(ObjectString* str, const char* text){
    size_t len = strlen(text);
    return str->length == len && memcmp(str->chars, text, len) == 0;
}

static bool hasNullByte(ObjectString* str){
    return memchr(str->chars, '\0', str->length) != NULL;
}

void freeProcEnv(ProcEnv* list){
    for(size_t i = 0; i < list->count; i++){
        free(list->items[i]);
    }
    free(list->items);
}

bool initProcEnv(ProcEnv* list, size_t inherited, const ObjectMap* env){
    size_t count = (size_t)env->table.count;
    if(inherited > SIZE_MAX - count - 1){
        return false;
    }
    // POSIX passes this vector directly to exec, including the trailing NULL.
    list->items = calloc(inherited + count + 1, sizeof(char*));
    list->count = 0;
    return list->items != NULL;
}

bool inheritProcEnv(ProcEnv* list, const ObjectMap* env, const char* item){
    const char* equal = strchr(item, '=');
    size_t len = equal ? (size_t)(equal - item) : strlen(item);
    for(int i = 0; i < env->table.capacity; i++){
        Value key = env->table.entries[i].key;
        if(IS_EMPTY(key) || AS_STRING(key)->length != len){
            continue;
        }
#ifdef _WIN32
        if(_strnicmp(item, AS_CSTRING(key), len) == 0) return true;
#else
        if(memcmp(item, AS_CSTRING(key), len) == 0) return true;
#endif
    }

    char* copy = strdup(item);
    if(copy == NULL) return false;
    list->items[list->count++] = copy;
    return true;
}

bool appendProcOverrides(ProcEnv* list, const ObjectMap* env){
    for(int i = 0; i < env->table.capacity; i++){
        const Entry* entry = &env->table.entries[i];
        if(IS_EMPTY(entry->key)) continue;

        const ObjectString* key = AS_STRING(entry->key);
        const ObjectString* value = AS_STRING(entry->value);
        if(key->length > SIZE_MAX - value->length - 2) return false;
        char* item = malloc(key->length + value->length + 2);
        if(item == NULL) return false;

        memcpy(item, key->chars, key->length);
        item[key->length] = '=';
        memcpy(item + key->length + 1, value->chars, value->length + 1);
        list->items[list->count++] = item;
    }
    return true;
}

static bool checkEnv(VM* vm, const char* name, ObjectMap* env){
    for(int i = 0; i < env->table.capacity; i++){
        Entry* entry = &env->table.entries[i];
        if(IS_EMPTY(entry->key)){
            continue;
        }

        if(!IS_STRING(entry->key)){
            runtimeError(vm, "%s env names must be strings.\n", name);
            return false;
        }

        if(!IS_STRING(entry->value)){
            runtimeError(vm, "%s env values must be strings.\n", name);
            return false;
        }

        ObjectString* key = AS_STRING(entry->key);
        ObjectString* value = AS_STRING(entry->value);

        if(key->length == 0 || memchr(key->chars, '=', key->length) != NULL){
            runtimeError(vm, "%s env names must be non-empty and must not contain '='.\n", name);
            return false;
        }

        if(hasNullByte(key) || hasNullByte(value)){
            runtimeError(vm, "%s env must not contain null bytes.\n", name);
            return false;
        }
    }

    return true;
}

typedef struct{
    ObjectList* commands;
    ProcOpts opts;
}ProcSpec;

static bool readOutputMode(VM* vm, const char* name, ObjectString* key, Value value, ProcOutputMode* mode){
    if(!IS_STRING(value)){
        runtimeError(vm, "%s %.*s must be a string.\n", name, (int)key->length, key->chars);
        return false;
    }

    ObjectString* text = AS_STRING(value);
    if(strEq(text, "capture")){
        *mode = PROC_OUTPUT_CAPTURE;
        return true;
    }
    if(strEq(text, "inherit")){
        *mode = PROC_OUTPUT_INHERIT;
        return true;
    }
    if(strEq(text, "discard")){
        *mode = PROC_OUTPUT_DISCARD;
        return true;
    }

    runtimeError(
        vm,
        "%s %.*s must be 'capture', 'inherit', or 'discard'.\n",
        name,
        (int)key->length,
        key->chars
    );
    return false;
}

static bool readSpecMap(VM* vm, ObjectMap* map, const char* field, ProcSpec* spec){
    const char* name = procName(&spec->opts);
    for(int i = 0; i < map->table.capacity; i++){
        Entry* entry = &map->table.entries[i];
        if(IS_EMPTY(entry->key)){
            continue;
        }

        if(!IS_STRING(entry->key)){
            runtimeError(vm, "%s option names must be strings.\n", name);
            return false;
        }

        ObjectString* key = AS_STRING(entry->key);
        if(strEq(key, field)){
            if(spec->commands != NULL){
                runtimeError(vm, "%s %s must not be specified twice.\n", name, field);
                return false;
            }

            if(!IS_LIST(entry->value)){
                runtimeError(vm, "%s %s must be a List.\n", name, field);
                return false;
            }

            spec->commands = AS_LIST(entry->value);
        }else if(strEq(key, "cwd")){
            if(!IS_STRING(entry->value)){
                runtimeError(vm, "%s cwd must be a string.\n", name);
                return false;
            }

            ObjectString* cwd = AS_STRING(entry->value);
            if(cwd->length == 0){
                runtimeError(vm, "%s cwd must not be empty.\n", name);
                return false;
            }

            if(hasNullByte(cwd)){
                runtimeError(vm, "%s cwd must not contain null bytes.\n", name);
                return false;
            }

            spec->opts.cwd = cwd->chars;
        }else if(strEq(key, "env")){
            if(!IS_MAP(entry->value)){
                runtimeError(vm, "%s env must be a Map.\n", name);
                return false;
            }

            spec->opts.env = AS_MAP(entry->value);
            if(!checkEnv(vm, name, spec->opts.env)){
                return false;
            }
        }else if(strEq(key, "stdin")){
            if(!IS_STRING(entry->value)){
                runtimeError(vm, "%s stdin must be a string.\n", name);
                return false;
            }

            ObjectString* input = AS_STRING(entry->value);
            spec->opts.stdinData = input->chars;
            spec->opts.stdinLen = input->length;
        }else if(strEq(key, "stdout")){
            if(!readOutputMode(vm, name, key, entry->value, &spec->opts.stdoutMode)){
                return false;
            }
        }else if(strEq(key, "stderr")){
            if(!readOutputMode(vm, name, key, entry->value, &spec->opts.stderrMode)){
                return false;
            }
        }else if(strEq(key, "maxCaptureBytes")){
            if(!IS_NUM(entry->value)){
                runtimeError(vm, "%s maxCaptureBytes must be a number.\n", name);
                return false;
            }
            double bytes = AS_NUM(entry->value);
            if(!isfinite(bytes) || bytes < 1 || bytes > INT_MAX || trunc(bytes) != bytes){
                runtimeError(vm, "%s maxCaptureBytes must be an integer from 1 to %d.\n", name, INT_MAX);
                return false;
            }
            spec->opts.maxCaptureBytes = (uint32_t)bytes;
        }else if(strEq(key, "timeout")){
            if(!IS_NUM(entry->value)){
                runtimeError(vm, "%s timeout must be a number.\n", name);
                return false;
            }

            double seconds = AS_NUM(entry->value);
            if(!isfinite(seconds) || seconds <= 0){
                runtimeError(vm, "%s timeout must be finite and greater than zero.\n", name);
                return false;
            }

            double millis = ceil(seconds * 1000.0);
            if(millis >= UINT32_MAX){
                runtimeError(vm, "%s timeout is too large.\n", name);
                return false;
            }

            spec->opts.timeoutMs = (uint32_t)millis;
        }else{
            runtimeError(vm, "%s unknown option '%.*s'.\n", name, (int)key->length, key->chars);
            return false;
        }
    }

    return true;
}

static bool readSpec(VM* vm, int argCount, Value* args, ProcSpec* spec){
    const char* name = procName(&spec->opts);
    const char* field = spec->opts.pipeline ? "stages" : "argv";

    ObjectMap* map = NULL;
    if(argCount == 1 && IS_MAP(args[0])){
        map = AS_MAP(args[0]);
    }else if((argCount == 1 || argCount == 2) && IS_LIST(args[0])){
        spec->commands = AS_LIST(args[0]);
        if(argCount == 2){
            if(!IS_MAP(args[1])){
                runtimeError(vm, "%s opts must be a Map.\n", name);
                return false;
            }
            map = AS_MAP(args[1]);
        }
    }else{
        runtimeError(vm, "%s expects %s or a process config.\n", name, field);
        return false;
    }

    if(map != NULL && !readSpecMap(vm, map, field, spec)){
        return false;
    }

    if(spec->commands == NULL){
        runtimeError(vm, "%s config requires %s.\n", name, field);
        return false;
    }

    if(spec->opts.pipeline && spec->commands->count == 0){
        runtimeError(vm, "process.pipeline stages must not be empty.\n");
        return false;
    }

    return true;
}

static char** makeArgv(VM* vm, const char* name, ObjectList* list){
    if(list->count == 0){
        runtimeError(vm, "%s argv must not be empty.\n", name);
        return NULL;
    }

    char** argv = (char**)calloc((size_t)list->count + 1, sizeof(char*));
    if(argv == NULL){
        runtimeError(vm, "%s could not allocate argv.\n", name);
        return NULL;
    }

    for(int i = 0; i < list->count; i++){
        if(!IS_STRING(list->items[i])){
            free(argv);
            runtimeError(vm, "%s argv must contain only strings.\n", name);
            return NULL;
        }

        ObjectString* arg = AS_STRING(list->items[i]);
        if(hasNullByte(arg)){
            free(argv);
            runtimeError(vm, "%s argv must not contain null bytes.\n", name);
            return NULL;
        }

        argv[i] = arg->chars;
    }

    return argv;
}

static Value makeOutput(VM* vm, ProcOutputMode mode, ProcBuffer* output){
    if(mode != PROC_OUTPUT_CAPTURE){
        return NULL_VAL;
    }

    if(output->storage == NULL){
        return OBJECT_VAL(copyString(vm, "", 0));
    }
    ObjectString* storage = output->storage;
    int len = (int)output->len;
    *output = (ProcBuffer){0};
    return OBJECT_VAL(adoptString(vm, storage, len));
}

static Value makeResult(VM* vm, const ProcOpts* opts, ProcRun* run){
    bool ok = !run->timedOut;
    for(int i = 0; i < run->count; i++){
        const ProcStage* stage = &run->stages[i];
        if(stage->err.len > INT_MAX || run->out.len > INT_MAX){
            runtimeError(vm, "%s output is too large.\n", procName(opts));
            return NULL_VAL;
        }
        if(!stage->hasCode || stage->code != 0){
            ok = false;
        }
    }

    ObjectMap* result = newMap(vm);
    push(vm, OBJECT_VAL(result));
    if(opts->maxCaptureBytes != 0){
        mapCString(vm, result, "stdoutTruncated", BOOL_VAL(run->out.truncated));
    }
    mapCString(vm, result, "stdout", makeOutput(vm, opts->stdoutMode, &run->out));
    mapCString(vm, result, "ok", BOOL_VAL(ok));
    mapCString(vm, result, "timedOut", BOOL_VAL(run->timedOut));

    ObjectList* stages = NULL;
    if(opts->pipeline){
        stages = newList(vm, run->count);
        mapCString(vm, result, "stages", OBJECT_VAL(stages));
    }

    for(int i = 0; i < run->count; i++){
        ProcStage* stage = &run->stages[i];
        ObjectMap* entry = result;
        if(stages != NULL){
            entry = newMap(vm);
            push(vm, OBJECT_VAL(entry));
            appendToList(vm, stages, OBJECT_VAL(entry));
            pop(vm);
        }
        mapCString(vm, entry, "started", BOOL_VAL(stage->started));
        bool hasCode = stage->hasCode && (opts->pipeline || !run->timedOut);
        Value code = hasCode ? NUM_VAL((double)stage->code) : NULL_VAL;
        mapCString(vm, entry, "code", code);
        if(opts->maxCaptureBytes != 0){
            mapCString(vm, entry, "stderrTruncated", BOOL_VAL(stage->err.truncated));
        }
        mapCString(vm, entry, "stderr", makeOutput(vm, opts->stderrMode, &stage->err));
    }

    pop(vm);
    return OBJECT_VAL(result);
}

static Value execute(VM* vm, int argCount, Value* args, bool pipeline){
    ProcSpec spec = {.opts.pipeline = pipeline};
    if(!readSpec(vm, argCount, args, &spec)){
        return NULL_VAL;
    }

    const char* name = procName(&spec.opts);
    ProcRun run = {
        .count = pipeline ? spec.commands->count : 1,
        .out.limit = spec.opts.maxCaptureBytes
    };
    run.stages = calloc((size_t)run.count, sizeof(ProcStage));
    if(run.stages == NULL){
        runtimeError(vm, "%s could not allocate stages.\n", name);
        return NULL_VAL;
    }

    Value result = NULL_VAL;
    // Validate every argv before starting any program.
    for(int i = 0; i < run.count; i++){
        ObjectList* argv = spec.commands;
        if(pipeline){
            Value stage = spec.commands->items[i];
            if(!IS_LIST(stage)){
                runtimeError(vm, "process.pipeline stage %d must be a List.\n", i);
                goto cleanup;
            }
            argv = AS_LIST(stage);
        }
        run.stages[i].err.limit = spec.opts.maxCaptureBytes;
        run.stages[i].argv = makeArgv(vm, name, argv);
        if(run.stages[i].argv == NULL){
            goto cleanup;
        }
    }

    if(runProc(vm, &spec.opts, &run)){
        result = makeResult(vm, &spec.opts, &run);
    }

cleanup:
    for(int i = 0; i < run.count; i++){
        free(run.stages[i].argv);
        freeProcBuffer(&run.stages[i].err);
    }
    free(run.stages);
    freeProcBuffer(&run.out);
    return result;
}

static Value process_run(VM* vm, int argCount, Value* args){
    return execute(vm, argCount, args, false);
}

static Value process_pipeline(VM* vm, int argCount, Value* args){
    return execute(vm, argCount, args, true);
}

void initProcessModule(VM* vm, ObjectModule* module){
    defineCFunc(vm, &module->members, "run", process_run);
    defineCFunc(vm, &module->members, "pipeline", process_pipeline);
}
