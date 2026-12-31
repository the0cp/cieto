#include <string.h>

#include "registry.h"
#include "object.h"
#include "value.h"
#include "vm.h"
#include "mem.h"
#include "gc.h"

static const char* const modeNames[] = {
    [GC_MODE_AUTO] = "auto",
    [GC_MODE_MANUAL] = "manual",
    [GC_MODE_OFF] = "off"
};

static Value gc_mode(VM* vm, int argCount, Value* args){
    if(argCount == 0){
        const char* modeStr = modeNames[vm->gcMode];
        return OBJECT_VAL(copyString(vm, modeStr, (int)strlen(modeStr)));
    }

    if(argCount != 1 || !IS_STRING(args[0])){
        runtimeError(vm, "gc.mode expects a single string argument.\n");
        return NULL_VAL;
    }

    const char* modeStr = AS_CSTRING(args[0]);
    for(size_t i = 0; i < sizeof(modeNames) / sizeof(modeNames[0]); i++){
        if(strcmp(modeStr, modeNames[i]) == 0){
            vm->gcMode = (GCMode)i;
            return args[0];
        }
    }

    runtimeError(vm, "Invalid GC mode: %s. Valid modes are 'auto', 'manual', 'off'.\n", modeStr);
    return NULL_VAL;
}

static Value gc_collect(VM* vm, int argCount, Value* args){
    if(argCount != 0){
        runtimeError(vm, "gc.collect does not take any arguments.\n");
        return NULL_VAL;
    }

    return BOOL_VAL(collectGarbage(vm));
}

static Value gc_threshold(VM* vm, int argCount, Value* args){
    if(argCount == 0){
        return NUM_VAL((double)vm->gcThreshold);
    }

    if(argCount != 1 || !IS_NUM(args[0])){
        runtimeError(vm, "gc.threshold expects a single numeric argument.\n");
        return NULL_VAL;
    }

    double threshold = AS_NUM(args[0]);

    if(threshold < 0){
        runtimeError(vm, "gc.threshold expects a non-negative number.\n");
        return NULL_VAL;
    }

    vm->gcThreshold = (size_t)threshold;
    vm->nextGC = vm->gcThreshold;

    return NUM_VAL((double)vm->gcThreshold);
}

static int countObjects(VM* vm){
    int count = 0;
    Object* obj = vm->objects;
    while(obj){
        count++;
        obj = obj->next;
    }
    return count;
}

static Value gc_stats(VM* vm, int argCount, Value* args){
    if(argCount != 0){
        runtimeError(vm, "gc.stats does not take any arguments.\n");
        return NULL_VAL;
    }

    ObjectMap* statsMap = newMap(vm);
    push(vm, OBJECT_VAL(statsMap));

    const char* modeName = modeNames[vm->gcMode];
    ObjectString* modeStr = copyString(vm, modeName, (int)strlen(modeName));

    mapCString(vm, statsMap, "mode", OBJECT_VAL(modeStr));
    mapCString(vm, statsMap, "bytes", NUM_VAL((double)vm->bytesAllocated));
    mapCString(vm, statsMap, "next", NUM_VAL((double)vm->nextGC));
    mapCString(vm, statsMap, "threshold", NUM_VAL((double)vm->gcThreshold));
    mapCString(vm, statsMap, "objects", NUM_VAL((double)countObjects(vm)));
    mapCString(vm, statsMap, "running", BOOL_VAL(vm->gcRunning));
    mapCString(vm, statsMap, "policy", OBJECT_VAL(modeStr));

    mapCString(vm, statsMap, "gc_count", NUM_VAL((double)vm->gcStats.count));
    mapCString(vm, statsMap, "gc_total_ms", NUM_VAL(vm->gcStats.totalMs));
    mapCString(vm, statsMap, "gc_max_pause_ms", NUM_VAL(vm->gcStats.maxPauseMs));
    mapCString(vm, statsMap, "gc_bytes_before", NUM_VAL((double)vm->gcStats.bytesBefore));
    mapCString(vm, statsMap, "gc_bytes_after", NUM_VAL((double)vm->gcStats.bytesAfter));
    mapCString(vm, statsMap, "gc_bytes_freed_total", NUM_VAL((double)vm->gcStats.bytesTotalFreed));
    mapCString(vm, statsMap, "gc_mark_ms", NUM_VAL(vm->gcStats.markMs));
    mapCString(vm, statsMap, "gc_intern_ms", NUM_VAL(vm->gcStats.internMs));
    mapCString(vm, statsMap, "gc_sweep_ms", NUM_VAL(vm->gcStats.sweepMs));

    pop(vm);
    return OBJECT_VAL(statsMap);
}

void initGcModule(VM* vm, ObjectModule* module){
    defineCFunc(vm, &module->members, "mode", gc_mode);
    defineCFunc(vm, &module->members, "collect", gc_collect);
    defineCFunc(vm, &module->members, "threshold", gc_threshold);
    defineCFunc(vm, &module->members, "stats", gc_stats);
}
