#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <limits.h>

#include "vm.h"
#include "object.h"
#include "value.h"
#include "string.h"

Value string_len(VM* vm, int argCount, Value* args){
    Value receiver = args[-1];
    if(!IS_STRING(receiver)){
        runtimeError(vm, ".len() expect a string.\n");
        return NULL_VAL;
    }
    return NUM_VAL((double)AS_STRING(receiver)->length);
}

Value string_sub(VM* vm, int argCount, Value* args){
    Value receiver = args[-1];
    if(argCount < 1 || !IS_NUM(args[0])){
        runtimeError(vm, ".sub() expects (start, [end]).\n");
        return NULL_VAL;
    }

    ObjectString* strObj = AS_STRING(receiver);
    int len = (int)strObj->length;
    int st = (int)AS_NUM(args[0]);
    int end = len;

    if(argCount > 1 && IS_NUM(args[1])){
        end = (int)AS_NUM(args[1]);
    }

    if(st < 0)  st = len + st;
    if(end < 0) end = len + end;

    if(st < 0) st = 0;
    if(end > len) end = len;

    if(st == 0 && end == len) return receiver;
    if(st >= end) return OBJECT_VAL(copyString(vm, "", 0));

    return OBJECT_VAL(copyStringRaw(vm, strObj->chars + st, end - st));
}

Value string_trim(VM* vm, int argCount, Value* args){
    Value receiver = args[-1];
    ObjectString* strObj = AS_STRING(receiver);

    const char* st = strObj->chars;
    const char* end = st + strObj->length;
    while(st < end && isspace((unsigned char)*st)) st++;
    while(end > st && isspace((unsigned char)end[-1])) end--;

    if((size_t)(end - st) == strObj->length) return receiver;
    if(st == end) return OBJECT_VAL(copyString(vm, "", 0));
    return OBJECT_VAL(copyStringRaw(vm, st, (int)(end - st)));
}

Value string_upper(VM* vm, int argCount, Value* args){
    Value receiver = args[-1];
    ObjectString* strObj = AS_STRING(receiver);
    
    ObjectString* result = newStringRaw(vm, (int)strObj->length);
    for(size_t i = 0; i < strObj->length; i++){
        result->chars[i] = toupper((unsigned char)strObj->chars[i]);
    }
    return OBJECT_VAL(result);
}

Value string_lower(VM* vm, int argCount, Value* args){
    Value receiver = args[-1];
    ObjectString* strObj = AS_STRING(receiver);
    
    ObjectString* result = newStringRaw(vm, (int)strObj->length);
    for(size_t i = 0; i < strObj->length; i++){
        result->chars[i] = tolower((unsigned char)strObj->chars[i]);
    }
    return OBJECT_VAL(result);
}

// Cieto strings may contain zero bytes. Callers handle the empty pattern.
static const char* findBytes(const char* start, const char* end, const ObjectString* pattern){
    size_t len = pattern->length;
    if(len == 1) return memchr(start, pattern->chars[0], end - start);
    if((size_t)(end - start) < len) return NULL;

    // Skip a repeated prefix (e.g. spaces) when choosing which byte to search for.
    size_t anchor = 1;
    while(anchor + 1 < len && pattern->chars[anchor] == pattern->chars[0]) anchor++;
    const char* limit = end - len + 1;
    while(start < limit){
        const char* hit = memchr(start + anchor, pattern->chars[anchor], limit - start);
        if(hit == NULL) return NULL;
        const char* match = hit - anchor;
        if(*match == pattern->chars[0] && memcmp(match, pattern->chars, len) == 0) return match;
        start = match + 1;
    }
    return NULL;
}

Value string_find(VM* vm, int argCount, Value* args){
    Value receiver = args[-1];
    if(argCount != 1 || !IS_STRING(args[0])){
        return NUM_VAL(-1);
    }
    ObjectString* str = AS_STRING(receiver);
    ObjectString* sub = AS_STRING(args[0]);

    if(sub->length == 0) return NUM_VAL(0);
    const char* pos = findBytes(str->chars, str->chars + str->length, sub);
    if(pos == NULL) return NUM_VAL(-1);
    return NUM_VAL((double)(pos - str->chars));
}

Value string_split(VM* vm, int argCount, Value* args){
    Value receiver = args[-1];
    if(argCount != 1 || !IS_STRING(args[0])){
        runtimeError(vm, ".split() expects a delimiter string.\n");
        return NULL_VAL;
    }

    ObjectString* strObj = AS_STRING(receiver);
    ObjectString* delimObj = AS_STRING(args[0]);
    
    const char* str = strObj->chars;
    const char* end = str + strObj->length;
    int delimLen = (int)delimObj->length;

    ObjectList* list = newList(vm, delimLen == 0 ? (int)strObj->length : 0);
    push(vm, OBJECT_VAL(list));

    if(delimLen == 0){
        for(size_t i = 0; i < strObj->length; i++){
            ObjectString* item = copyStringRaw(vm, str + i, 1);
            list->items[list->count++] = OBJECT_VAL(item);
        }
    }else{
        const char* ptr = str;
        for(;;){
            const char* match = findBytes(ptr, end, delimObj);
            int len = (int)((match ? match : end) - ptr);
            // Grow first so appending the new string cannot trigger GC.
            if(list->count == list->capacity) growList(vm, list, 1);
            ObjectString* item = copyStringRaw(vm, ptr, len);
            list->items[list->count++] = OBJECT_VAL(item);
            if(match == NULL) break;
            ptr = match + delimLen;
        }
    }
    pop(vm); // list
    return OBJECT_VAL(list);
}

Value string_replace(VM* vm, int argCount, Value* args){
    Value receiver = args[-1];
    if(argCount != 2 || !IS_STRING(args[0]) || !IS_STRING(args[1])){
        return receiver;
    }

    ObjectString* str = AS_STRING(receiver);
    ObjectString* oldStr = AS_STRING(args[0]);
    ObjectString* newStr = AS_STRING(args[1]);

    if(oldStr->length == 0) return receiver;

    const char* end = str->chars + str->length;
    const char* first = findBytes(str->chars, end, oldStr);
    if(first == NULL) return receiver;

    size_t count = 1;
    const char* match = first;
    while((match = findBytes(match + oldStr->length, end, oldStr)) != NULL) count++;

    size_t kept = str->length - count * oldStr->length;
    if(newStr->length > (INT_MAX - kept) / count){
        runtimeError(vm, "Replaced string is too long.");
        return NULL_VAL;
    }
    ObjectString* result = newStringRaw(vm, (int)(kept + count * newStr->length));
    char* dst = result->chars;
    const char* src = str->chars;
    match = first;
    for(;;){
        size_t len = match - src;
        memcpy(dst, src, len);
        dst += len;
        memcpy(dst, newStr->chars, newStr->length);
        dst += newStr->length;
        src = match + oldStr->length;
        if(--count == 0) break;
        match = findBytes(src, end, oldStr);
    }
    memcpy(dst, src, end - src);
    return OBJECT_VAL(result);
}
