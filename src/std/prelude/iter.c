#include "iter.h"

static bool isIterable(Value value){
    return IS_LIST(value) || IS_MAP(value) || IS_STRING(value) || IS_FILE(value);
}

Value iterNative(VM* vm, int argCount, Value* args){
    if(argCount != 1){
        runtimeError(vm, "iter expects exactly one argument.");
        return NULL_VAL;
    }
    
    Value collection = args[0];
    if(isIterable(collection)){
        return OBJECT_VAL(newIterator(vm, collection));
    }
    
    runtimeError(vm, "Object is not iterable.");
    return NULL_VAL;
}

Value iteratorAdvance(VM* vm, int argCount, Value* args){
    if(argCount != 0){
        runtimeError(vm, "iterator.advance expects no arguments.");
        return NULL_VAL;
    }

    ObjectIterator* iterator = AS_ITERATOR(args[-1]);
    iterator->current = advanceIterator(vm, iterator->receiver, &iterator->index);
    return BOOL_VAL(!IS_EMPTY(iterator->current));
}

Value iteratorCurrent(VM* vm, int argCount, Value* args){
    if(argCount != 0){
        runtimeError(vm, "iterator.current expects no arguments.");
        return NULL_VAL;
    }

    ObjectIterator* iterator = AS_ITERATOR(args[-1]);
    if(IS_EMPTY(iterator->current)){
        runtimeError(vm, "iterator.current is unavailable before advance or after completion.");
        return NULL_VAL;
    }

    return iterator->current;
}
