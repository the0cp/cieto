#include <stdlib.h>
#include <stdio.h>
#include <time.h>

#include "mem.h"
#include "compiler.h"

#define GC_HEAP_GROW_FACTOR 2

static void markRoots(VM* vm);
static void sweep(VM* vm);

static double nowMs(void){
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

bool collectGarbage(VM* vm){
    if(vm->gcMode == GC_MODE_OFF || vm->gcRunning || vm->bytesAllocated == 0){
        return false;
    }

    vm->gcRunning = true;
    double startMs = nowMs();

#ifdef DEBUG_LOG_GC
    printf("-- gc begin --\n");
#endif

    size_t before = vm->bytesAllocated;

    double phaseStart = nowMs();
    markRoots(vm);
    double markMs = nowMs() - phaseStart;

#ifdef DEBUG_LOG_GC
    printf("Marked objects. Starting sweep...\n");
#endif

    phaseStart = nowMs();
    tableRemoveWhite(vm, &vm->strings);
    double internMs = nowMs() - phaseStart;

    phaseStart = nowMs();
    sweep(vm);
    double sweepMs = nowMs() - phaseStart;

    double elapsedMs = nowMs() - startMs;

    vm->gcStats.count++;
    vm->gcStats.bytesBefore = before;
    vm->gcStats.bytesAfter = vm->bytesAllocated;
    vm->gcStats.bytesTotalFreed += before - vm->bytesAllocated;
    vm->gcStats.totalMs += elapsedMs;
    vm->gcStats.markMs += markMs;
    vm->gcStats.internMs += internMs;
    vm->gcStats.sweepMs += sweepMs;

    if(elapsedMs > vm->gcStats.maxPauseMs){
        vm->gcStats.maxPauseMs = elapsedMs;
    }

    vm->nextGC = vm->bytesAllocated * GC_HEAP_GROW_FACTOR;

    if(vm->nextGC < vm->gcThreshold){
        vm->nextGC = vm->gcThreshold;
    }

#ifdef DEBUG_LOG_GC
    printf("-- sweep finished. Collected %zu bytes (from %zu to %zu) next at %zu --\n", 
        before - vm->bytesAllocated, 
        before, 
        vm->bytesAllocated, 
        vm->nextGC);
    printf("-- gc end --\n");
#endif

    vm->gcRunning = false;
    return true;
}

static void traceRef(VM* vm, Object* object){
    switch(object->type){
        case OBJECT_LIST:{
            ObjectList* list = (ObjectList*)object;
            for(int i = 0; i < list->count; i++){
                markValue(vm, list->items[i]);
            }
            break;
        }
        case OBJECT_MAP:{
            ObjectMap* map = (ObjectMap*)object;
            markTable(vm, &map->table);
            break;
        }
        case OBJECT_FUNC:{
            ObjectFunc* func = (ObjectFunc*)object;
            markObject(vm, (Object*)func->name);
            markObject(vm, (Object*)func->srcName);
            markArray(vm, &func->chunk.constants);
            for(int i = 0; i < func->chunk.propertyCacheCount; i++){
                markValue(vm, func->chunk.propertyCaches[i].klass);
                markValue(vm, func->chunk.propertyCaches[i].method);
            }
            break;
        }
        case OBJECT_CLOSURE:{
            ObjectClosure* closure = (ObjectClosure*)object;
            markObject(vm, (Object*)closure->func);
            for(int i = 0; i < closure->upvalueCnt; i++){
                markObject(vm, (Object*)closure->upvalues[i]);
            }
            break;
        }
        case OBJECT_UPVALUE:{
            markValue(vm, ((ObjectUpvalue*)object)->closed);
            break;
        }
        case OBJECT_MODULE:{
            ObjectModule* module = (ObjectModule*)object;
            markObject(vm, (Object*)module->name);
            markObject(vm, (Object*)module->path);
            markGlobalEnv(vm, &module->members);
            break;
        }
        case OBJECT_CLASS:{
            ObjectClass* klass = (ObjectClass*)object;
            markObject(vm, (Object*)klass->name);
            markTable(vm, &klass->methods);
            markTable(vm, &klass->fieldSlots);
            markArray(vm, &klass->fieldDefaults);
            markValue(vm, klass->initializer);
            break;
        }
        case OBJECT_INSTANCE:{
            ObjectInstance* instance = (ObjectInstance*)object;
            markObject(vm, (Object*)instance->klass);
            for(size_t i = 0; i < instance->fieldCount; i++){
                markValue(vm, instance->fields[i]);
            }
            break;
        }
        case OBJECT_BOUND_METHOD:{
            ObjectBoundMethod* bound = (ObjectBoundMethod*)object;
            markValue(vm, bound->receiver);
            markObject(vm, (Object*)bound->method);
            break;
        }
        case OBJECT_ITERATOR:{
            ObjectIterator* iterator = (ObjectIterator*)object;
            markValue(vm, iterator->receiver);
            markValue(vm, iterator->current);
            break;
        }
        case OBJECT_STRING:
        case OBJECT_CFUNC:  
        case OBJECT_FILE:
        case OBJECT_STRING_BUILDER:
            break;
    }
}

void markObject(VM* vm, Object* object){
    if(object == NULL)  return;
    if(object->isMarked)    return;

    object->isMarked = true;
    traceRef(vm, object);
}

void markValue(VM* vm, Value value){
    if(IS_OBJECT(value)){
        markObject(vm, AS_OBJECT(value));
    }
}

void markArray(VM* vm, ValueArray* array){
    for(int i = 0; i < array->count; i++){
        markValue(vm, array->values[i]);
    }
}

static void markRoots(VM* vm){
    markValue(vm, vm->apiResult);
    for(CieHandle* handle = vm->handles; handle != NULL; handle = handle->next){
        markValue(vm, handle->value);
    }

    for(Value* slot = vm->stack; slot < vm->stackTop; slot++){
        markValue(vm, *slot);
    }

    for(int i = 0; i < vm->frameCount; i++){
        markObject(vm, (Object*)vm->frames[i].closure);
    }

    for(int i = 0; i < vm->deferCnt; i++){
        markObject(vm, (Object*)vm->defers[i]);
    }

    for(ObjectUpvalue* upvalue = vm->openUpvalues; upvalue != NULL; upvalue = upvalue->next){
        markObject(vm, (Object*)upvalue);
    }

    for(int i = 0; i < vm->pendingInvokeCnt; i++){
        markObject(vm, vm->pendingInvokes[i].method);
    }

    markGlobalEnv(vm, &vm->globals);
    // A module lives on the stack while compiling, then in the cache during initialization.
    markTable(vm, &vm->modCache);

    if(vm->compiler != NULL){
        markCompilerRoots(vm);
    }

    markObject(vm, (Object*)vm->initString);
}

static void sweep(VM* vm){
    Object** link = &vm->objects;
    while(*link != NULL){
        Object* object = *link;
        if(object->isMarked){
            object->isMarked = false;
            link = &object->next;
        }else{
            *link = object->next;
            freeObject(vm, object);
        }
    }
}

void* reallocate(VM* vm, void* ptr, size_t oldSize, size_t newSize){
    if(newSize > oldSize){
        vm->bytesAllocated += newSize - oldSize;
#ifdef DEBUG_STRESS_GC
        bool shouldCollect = true;
#else
        bool shouldCollect = vm->bytesAllocated > vm->nextGC;
#endif
        if(shouldCollect && vm->gcMode == GC_MODE_AUTO){
            collectGarbage(vm);
        }
    }else{
        vm->bytesAllocated -= oldSize - newSize;
    }

    if(newSize == 0){
        free(ptr);
        return NULL;
    }

    void* newPtr = realloc(ptr, newSize);
    if(newPtr == NULL){
        vm->bytesAllocated = newSize >= oldSize
            ? vm->bytesAllocated - (newSize - oldSize)
            : vm->bytesAllocated + (oldSize - newSize);
        raiseVMError(vm, VM_OUT_OF_MEMORY, "Out of memory.");
    }
    return newPtr;
}
