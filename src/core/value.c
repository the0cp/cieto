#define CIETO_MAX_SAFE_INT 9007199254740991.0

#include <limits.h>
#include <stdio.h>

#include "mem.h"
#include "value.h"
#include "object.h"

static int u64ToString(uint64_t num, char* out){
    char buffer[32];
    int length = 0;

    do{
        buffer[length++] = (char)('0' + (num % 10));
        num /= 10;
    }while(num != 0);

    for(int i = 0; i < length; i++){
        out[i] = buffer[length - 1 - i];
    }

    out[length] = '\0';
    return length;
}

static int numToString(double num, char* out, size_t cap){
    if(num == 0.0){
        out[0] = '0';
        out[1] = '\0';
        return 1;
    }

    if(num > 0.0 && num <= CIETO_MAX_SAFE_INT){
        uint64_t n = (uint64_t)num;
        if((double)n == num){
            return u64ToString(n, out);
        }
    }

    if(num < 0.0 && num >= -CIETO_MAX_SAFE_INT){
        uint64_t n = (uint64_t)(-num);
        if((double)(-n) == num){
            out[0] = '-';
            return 1 + u64ToString(n, out + 1);
        }
    }

    return snprintf(out, cap, "%.14g", num);
}

typedef struct{
    const char* chars;
    int length;
}StringView;

static StringView valueText(Value value, char number[32]){
    if(IS_STRING(value)){
        ObjectString* str = AS_STRING(value);
        return (StringView){str->chars, (int)str->length};
    }
    if(IS_NUM(value)){
        return (StringView){number, numToString(AS_NUM(value), number, 32)};
    }
    if(IS_NULL(value)) return (StringView){"null", 4};
    if(IS_BOOL(value)) return AS_BOOL(value) ? (StringView){"true", 4} : (StringView){"false", 5};
    return (StringView){"Unknown", 7};
}

static void appendString(VM* vm, char** buffer, int* length, int* capacity, const char* str, int len){
    if(*length + len > *capacity){
        int oldCapacity = *capacity;
        *capacity = (*capacity < 8 ? 8 : *capacity * 2) + len;
        *buffer = (char*)reallocate(vm, *buffer, oldCapacity, *capacity);
    }
    memcpy(*buffer + *length, str, len);
    *length += len;
}

ObjectString* toString(VM* vm, Value value){
    if(IS_STRING(value)){
        return AS_STRING(value);
    }

    char number[32];
    if(IS_LIST(value)){
        ObjectList* list = AS_LIST(value);
        char* buffer = NULL;
        int length = 0;
        int capacity = 0;

        appendString(vm, &buffer, &length, &capacity, "[", 1);

        for(int i = 0; i < list->count; i++){
            Value item = list->items[i];
            
            if(IS_STRING(item)){
                ObjectString* s = AS_STRING(item);
                appendString(vm, &buffer, &length, &capacity, "\"", 1);
                appendString(vm, &buffer, &length, &capacity, s->chars, s->length);
                appendString(vm, &buffer, &length, &capacity, "\"", 1);
            }else if(IS_LIST(item)){
                ObjectString* s = toString(vm, item);
                push(vm, OBJECT_VAL(s));
                appendString(vm, &buffer, &length, &capacity, s->chars, s->length);
                pop(vm);
            }else{
                StringView text = valueText(item, number);
                appendString(vm, &buffer, &length, &capacity, text.chars, text.length);
            }

            if(i < list->count - 1){
                appendString(vm, &buffer, &length, &capacity, ", ", 2);
            }
        }

        appendString(vm, &buffer, &length, &capacity, "]", 1);

        ObjectString* result = copyStringRaw(vm, buffer, length);
        reallocate(vm, buffer, capacity, 0);
        return result;
    }
    StringView text = valueText(value, number);
    return copyStringRaw(vm, text.chars, text.length);
}

ObjectString* concatValues(VM* vm, Value left, Value right){
    // OP_ADD guarantees one operand is a string, so only one needs conversion.
    if(IS_LIST(left) || IS_LIST(right)){
        Value parts[] = {left, right};
        int i = IS_LIST(left) ? 0 : 1;
        parts[i] = OBJECT_VAL(toString(vm, parts[i]));
        push(vm, parts[i]);
        ObjectString* result = concatStringsRaw(vm, parts, 2);
        pop(vm);
        return result;
    }

    char number[32];
    StringView a = valueText(left, number);
    StringView b = valueText(right, number);
    if(a.length > INT_MAX - b.length) return NULL;

    ObjectString* result = newStringRaw(vm, a.length + b.length);
    memcpy(result->chars, a.chars, a.length);
    memcpy(result->chars + a.length, b.chars, b.length);
    return result;
}

void initValueArray(ValueArray* array){
    array->values = NULL;
    array->count = 0;
    array->capacity = 0;
}

void writeValueArray(VM* vm, ValueArray* array, Value value){
    if(array->count + 1 > array->capacity){
        size_t oldCapacity = array->capacity;
        array->capacity = oldCapacity < 8 ? 8 : oldCapacity * 2;
        array->values = (Value*)reallocate(
            vm,
            array->values,
            sizeof(Value) * oldCapacity,
            sizeof(Value) * array->capacity
        );
    }
    array->values[array->count++] = value;
}

void freeValueArray(VM* vm, ValueArray* array){
    reallocate(vm, array->values, sizeof(Value) * array->capacity, 0);
    initValueArray(array);
}

void valueWrite(Value value, Writer* writer){
    if(IS_NULL(value)){
        writerWCString(writer, "null");
    }else if(IS_BOOL(value)){
        writerWCString(writer, AS_BOOL(value) ? "true" : "false");
    }else if(IS_NUM(value)){
        char buffer[32];
        int length = numToString(AS_NUM(value), buffer, sizeof(buffer));
        writerW(writer, buffer, (size_t)length);
    }else if(IS_OBJECT(value)){
        objectWrite(value, writer);
    }else{
        writerWCString(writer, "Unknown value type");
    }
}

ValueType getValueType(Value value){
    if(IS_NULL(value))   return VALUE_NULL;
    if(IS_BOOL(value))   return VALUE_BOOL;
    if(IS_NUM(value))    return VALUE_NUM;
    if(IS_OBJECT(value)) return VALUE_OBJECT;
    return VALUE_UNKNOWN;  // For unsupported types
}

bool isTruthy(Value value){
    return !(IS_NULL(value) ||
            (IS_BOOL(value) && !AS_BOOL(value)) ||
            (IS_NUM(value) && AS_NUM(value) == 0));
}

bool isEqual(Value a, Value b){
    if(IS_NUM(a)){
        return IS_NUM(b) && AS_NUM(a) == AS_NUM(b);
    }
    if(IS_NULL(a)){
        return IS_NULL(b);
    }
    if(IS_BOOL(a)){
        return a == b;
    }
    if(!IS_OBJECT(a) || !IS_OBJECT(b)){
        return false;
    }

    Object* objA = AS_OBJECT(a);
    Object* objB = AS_OBJECT(b);
    if(objA == objB){
        return true;
    }
    if(objA->type != objB->type){
        return false;
    }

    switch(objA->type){
        case OBJECT_STRING: {
            ObjectString* strA = AS_STRING(a);
            ObjectString* strB = AS_STRING(b);
            if(strA->length != strB->length) return false;
            if(strA->hash && strB->hash && strA->hash != strB->hash) return false;

            return memcmp(strA->chars, strB->chars, strA->length) == 0;
        }
        case OBJECT_LIST: {
            ObjectList* listA = AS_LIST(a);
            ObjectList* listB = AS_LIST(b);

            if(listA->count != listB->count) return false;

            for(int i = 0; i < listA->count; i++){
                if(!isEqual(listA->items[i], listB->items[i])){
                    return false;
                }
            }
            return true;
        }
        default:
            return false;
    }
}
