#ifndef CIETO_MODULE_ITER_H
#define CIETO_MODULE_ITER_H

#include "vm.h"
#include "modules/fs.h"

// null is a valid element. EMPTY_VAL signals exhaustion or a reported error.
static inline Value advanceIterator(VM* vm, Value receiver, int* index){
    if(IS_OBJECT(receiver)){
        switch(OBJECT_TYPE(receiver)){
            case OBJECT_LIST:{
                ObjectList* list = AS_LIST(receiver);
                if(*index >= list->count) return EMPTY_VAL;
                return list->items[(*index)++];
            }
            case OBJECT_MAP:{
                const Entry* entry = tableNextEntry(&AS_MAP(receiver)->table, index);
                return entry ? entry->key : EMPTY_VAL;
            }
            case OBJECT_STRING:{
                ObjectString* string = AS_STRING(receiver);
                if((size_t)*index >= string->length) return EMPTY_VAL;
                return OBJECT_VAL(copyStringRaw(vm, string->chars + (*index)++, 1));
            }
            case OBJECT_FILE: return nextFileLine(vm, AS_FILE(receiver));
            default: break;
        }
    }

    runtimeError(vm, "Object is not iterable.");
    return EMPTY_VAL;
}

Value iterNative(VM* vm, int argCount, Value* args);
Value iteratorAdvance(VM* vm, int argCount, Value* args);
Value iteratorCurrent(VM* vm, int argCount, Value* args);

#endif
