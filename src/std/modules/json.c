#include <float.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"
#include "methods/string_builder.h"
#include "registry.h"
#include "utf8.h"

#define JSON_MAX_DEPTH 128

static const char escapeCodes[] = "\"\\bfnrt/";
static const char escapeBytes[] = "\"\\\b\f\n\r\t/";

static void append(VM* vm, ObjectStringBuilder* buf, const char* bytes, size_t len){
    if(len == 0){
        return;
    }
    if(len > (size_t)(INT_MAX - buf->length)){
        raiseVMError(vm, VM_RUNTIME_ERROR, "JSON string is too large.");
    }

    stringBuilderReserve(vm, buf, buf->length + (int)len);
    memcpy(buf->chars + buf->length, bytes, len);
    buf->length += (int)len;
    buf->chars[buf->length] = '\0';
}

typedef struct{
    VM* vm;
    ObjectStringBuilder* out;
    Value path[JSON_MAX_DEPTH];
}Encoder;

static const char* encodeString(Encoder* e, ObjectString* str){
    const char* start = str->chars;
    const char* end = start + str->length;
    append(e->vm, e->out, "\"", 1);
    for(const char* s = start; s < end;){
        unsigned char c = *s;
        if(c >= 0x80){
            int width = utf8Width(s, end);
            if(!width){
                return "invalid UTF-8 in string";
            }
            s += width;
            continue;
        }
        if(c >= 0x20 && c != '"' && c != '\\'){
            s++;
            continue;
        }

        append(e->vm, e->out, start, s - start);
        const char* escaped = c ? strchr(escapeBytes, c) : NULL;
        if(escaped){
            char pair[] = {'\\', escapeCodes[escaped - escapeBytes]};
            append(e->vm, e->out, pair, 2);
        }else{
            const char* hex = "0123456789abcdef";
            char code[] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
            append(e->vm, e->out, code, 6);
        }
        start = ++s;
    }
    append(e->vm, e->out, start, end - start);
    append(e->vm, e->out, "\"", 1);
    return NULL;
}

static const char* encodeNumber(Encoder* e, double number){
    if(!isfinite(number)){
        return "expected a finite number";
    }

    char text[64];
    // Keep common decimals like 0.1 readable, without rounding away precision.
    int digits = trunc(number) == number ? DBL_DECIMAL_DIG : DBL_DIG;
    int len = snprintf(text, sizeof(text), "%.*g", digits, number);
    if(digits == DBL_DIG && len > 0 && strtod(text, NULL) != number){
        len = snprintf(text, sizeof(text), "%.*g", DBL_DECIMAL_DIG, number);
    }
    if(len < 0 || (size_t)len >= sizeof(text)){
        return "could not format number";
    }

    // An embedding host may use a different decimal separator.
    const char* decimal = localeconv()->decimal_point;
    if(strcmp(decimal, ".") != 0){
        char* point = strstr(text, decimal);
        if(point){
            append(e->vm, e->out, text, point - text);
            append(e->vm, e->out, ".", 1);
            const char* rest = point + strlen(decimal);
            append(e->vm, e->out, rest, text + len - rest);
            return NULL;
        }
    }
    append(e->vm, e->out, text, len);
    return NULL;
}

static const char* encodeValue(Encoder* e, Value value, int depth){
    if(IS_NULL(value)){
        append(e->vm, e->out, "null", 4);
        return NULL;
    }
    if(IS_BOOL(value)){
        if(AS_BOOL(value)){
            append(e->vm, e->out, "true", 4);
        }else{
            append(e->vm, e->out, "false", 5);
        }
        return NULL;
    }
    if(IS_NUM(value)){
        return encodeNumber(e, AS_NUM(value));
    }
    if(IS_STRING(value)){
        return encodeString(e, AS_STRING(value));
    }
    if(!IS_LIST(value) && !IS_MAP(value)){
        return "unsupported value";
    }
    if(depth == JSON_MAX_DEPTH){
        return "nesting limit exceeded";
    }

    // Only ancestors are cycles. Siblings may share a list or map.
    for(int i = 0; i < depth; i++){
        if(e->path[i] == value){
            return "cyclic list or map";
        }
    }
    e->path[depth] = value;

    if(IS_LIST(value)){
        ObjectList* list = AS_LIST(value);
        append(e->vm, e->out, "[", 1);
        for(int i = 0; i < list->count; i++){
            if(i){
                append(e->vm, e->out, ",", 1);
            }
            const char* error = encodeValue(e, list->items[i], depth + 1);
            if(error){
                return error;
            }
        }
        append(e->vm, e->out, "]", 1);
        return NULL;
    }

    append(e->vm, e->out, "{", 1);
    int cursor = 0;
    const Entry* entry;
    bool first = true;
    while((entry = tableNextEntry(&AS_MAP(value)->table, &cursor)) != NULL){
        if(!IS_STRING(entry->key)){
            return "map keys must be strings";
        }
        if(!first){
            append(e->vm, e->out, ",", 1);
        }
        first = false;
        const char* error = encodeString(e, AS_STRING(entry->key));
        if(error){
            return error;
        }
        append(e->vm, e->out, ":", 1);
        error = encodeValue(e, entry->value, depth + 1);
        if(error){
            return error;
        }
    }
    append(e->vm, e->out, "}", 1);
    return NULL;
}

static Value json_encode(VM* vm, int argCount, Value* args){
    if(argCount != 1){
        runtimeError(vm, "json.encode expects one value.");
        return NULL_VAL;
    }

    ObjectStringBuilder* out = newStringBuilder(vm);
    push(vm, OBJECT_VAL(out));
    Encoder encoder = {.vm = vm, .out = out};
    const char* error = encodeValue(&encoder, args[0], 0);
    if(error){
        pop(vm);
        runtimeError(vm, "json.encode: %s.", error);
        return NULL_VAL;
    }

    ObjectString* result = copyStringRaw(vm, out->chars, out->length);
    pop(vm);
    return OBJECT_VAL(result);
}

typedef struct{
    VM* vm;
    const char* cur;
    const char* end;
    ObjectStringBuilder* buf;
}Decoder;

// ObjectString has a trailing NUL. Only cur == end means end of input,
// since an embedded NUL is a syntax error even after a complete value.
static void skipSpace(Decoder* d){
    while(*d->cur == ' ' || *d->cur == '\t' || *d->cur == '\n' || *d->cur == '\r'){
        d->cur++;
    }
}

static int readHex4(Decoder* d){
    int code = 0;
    for(int i = 0; i < 4; i++){
        char c = *d->cur;
        code <<= 4;
        if(c >= '0' && c <= '9'){
            code += c - '0';
        }else if(c >= 'a' && c <= 'f'){
            code += c - 'a' + 10;
        }else if(c >= 'A' && c <= 'F'){
            code += c - 'A' + 10;
        }else{
            return -1;
        }
        d->cur++;
    }
    return code;
}

static const char* readUnicode(Decoder* d){
    int code = readHex4(d);
    if(code < 0){
        return "expected four hexadecimal digits";
    }
    if(code >= 0xd800 && code <= 0xdbff){
        if(d->end - d->cur < 2 || d->cur[0] != '\\' || d->cur[1] != 'u'){
            return "missing low surrogate";
        }
        d->cur += 2;
        int low = readHex4(d);
        if(low < 0xdc00 || low > 0xdfff){
            return "invalid low surrogate";
        }
        code = 0x10000 + ((code - 0xd800) << 10) + low - 0xdc00;
    }else if(code >= 0xdc00 && code <= 0xdfff){
        return "unexpected low surrogate";
    }

    char bytes[4];
    int len;
    if(code < 0x80){
        bytes[0] = code;
        len = 1;
    }else if(code < 0x800){
        bytes[0] = 0xc0 | (code >> 6);
        bytes[1] = 0x80 | (code & 63);
        len = 2;
    }else if(code < 0x10000){
        bytes[0] = 0xe0 | (code >> 12);
        bytes[1] = 0x80 | ((code >> 6) & 63);
        bytes[2] = 0x80 | (code & 63);
        len = 3;
    }else{
        bytes[0] = 0xf0 | (code >> 18);
        bytes[1] = 0x80 | ((code >> 12) & 63);
        bytes[2] = 0x80 | ((code >> 6) & 63);
        bytes[3] = 0x80 | (code & 63);
        len = 4;
    }
    append(d->vm, d->buf, bytes, len);
    return NULL;
}

static const char* readString(Decoder* d, Value* value){
    const char* start = ++d->cur;
    d->buf->length = 0;
    while(d->cur < d->end){
        unsigned char c = *d->cur;
        if(c == '"'){
            int len = (int)(d->cur - start);
            if(d->buf->length){
                append(d->vm, d->buf, start, len);
                start = d->buf->chars;
                len = d->buf->length;
            }
            *value = OBJECT_VAL(copyStringRaw(d->vm, start, len));
            d->cur++;
            return NULL;
        }
        if(c < 0x20){
            return "unescaped control character";
        }
        if(c >= 0x80){
            int width = utf8Width(d->cur, d->end);
            if(!width){
                return "invalid UTF-8 in string";
            }
            d->cur += width;
            continue;
        }
        if(c != '\\'){
            d->cur++;
            continue;
        }

        append(d->vm, d->buf, start, d->cur - start);
        d->cur++;
        if(*d->cur == 'u'){
            d->cur++;
            const char* error = readUnicode(d);
            if(error){
                return error;
            }
        }else{
            const char* escape = *d->cur ? strchr(escapeCodes, *d->cur) : NULL;
            if(!escape){
                return "invalid escape";
            }
            append(d->vm, d->buf, &escapeBytes[escape - escapeCodes], 1);
            d->cur++;
        }
        start = d->cur;
    }
    return "unterminated string";
}

static bool readDigits(Decoder* d){
    const char* start = d->cur;
    while(*d->cur >= '0' && *d->cur <= '9'){
        d->cur++;
    }
    return d->cur != start;
}

static const char* readNumber(Decoder* d, Value* value){
    const char* start = d->cur;
    if(*d->cur == '-'){
        d->cur++;
    }
    const char* digits = d->cur;
    if(*d->cur == '0'){
        d->cur++;
    }else if(!readDigits(d)){
        return "expected a digit";
    }

    const char* point = NULL;
    if(*d->cur == '.'){
        point = d->cur++;
        if(!readDigits(d)){
            return "expected fractional digits";
        }
    }
    if(*d->cur == 'e' || *d->cur == 'E'){
        d->cur++;
        if(*d->cur == '+' || *d->cur == '-'){
            d->cur++;
        }
        if(!readDigits(d)){
            return "expected exponent digits";
        }
    }else if(!point && d->cur - digits <= 15){
        // Every integer with at most 15 decimal digits fits exactly in a double.
        uint64_t n = 0;
        while(digits < d->cur){
            n = n * 10 + (*digits++ - '0');
        }
        *value = NUM_VAL(*start == '-' ? -(double)n : (double)n);
        return NULL;
    }

    // Isolate the token when a locale could treat the next comma as a decimal.
    const char* end = d->cur;
    const char* decimal = localeconv()->decimal_point;
    if(strcmp(decimal, ".") != 0){
        d->buf->length = 0;
        if(point){
            append(d->vm, d->buf, start, point - start);
            append(d->vm, d->buf, decimal, strlen(decimal));
            start = point + 1;
        }
        append(d->vm, d->buf, start, end - start);
        start = d->buf->chars;
        end = start + d->buf->length;
    }

    char* tail;
    double number = strtod(start, &tail);
    if(tail != end || !isfinite(number)){
        return "invalid or out-of-range number";
    }
    *value = NUM_VAL(number);
    return NULL;
}

static const char* readValue(Decoder* d, int depth, Value* value);

static const char* readContainer(Decoder* d, int depth, Value* value){
    if(depth == JSON_MAX_DEPTH){
        return "nesting limit exceeded";
    }
    bool object = *d->cur++ == '{';
    char close = object ? '}' : ']';
    *value = object ? OBJECT_VAL(newMap(d->vm)) : OBJECT_VAL(newList(d->vm, 0));
    skipSpace(d);
    if(*d->cur == close){
        d->cur++;
        return NULL;
    }

    push(d->vm, *value);
    for(;;){
        Value key;
        if(object){
            if(*d->cur != '"'){
                return "expected a string key";
            }
            const char* error = readString(d, &key);
            if(error){
                return error;
            }
            push(d->vm, key);
            skipSpace(d);
            if(*d->cur != ':'){
                return "expected ':'";
            }
            d->cur++;
        }

        Value item;
        const char* error = readValue(d, depth + 1, &item);
        if(error){
            return error;
        }
        // Both table growth and list growth may collect the new item.
        push(d->vm, item);
        if(object){
            tableSet(d->vm, &AS_MAP(*value)->table, key, item);
            pop(d->vm);    // item
            pop(d->vm);    // key
        }else{
            appendToList(d->vm, AS_LIST(*value), item);
            pop(d->vm);    // item
        }

        skipSpace(d);
        if(*d->cur == close){
            break;
        }
        if(*d->cur != ','){
            return object ? "expected ',' or '}'" : "expected ',' or ']'";
        }
        d->cur++;
        skipSpace(d);
    }
    d->cur++;
    pop(d->vm);    // container
    return NULL;
}

static const char* readValue(Decoder* d, int depth, Value* value){
    skipSpace(d);
    char c = *d->cur;
    if(c == '{' || c == '['){
        return readContainer(d, depth, value);
    }
    if(c == '"'){
        return readString(d, value);
    }
    if(c == '-' || (c >= '0' && c <= '9')){
        return readNumber(d, value);
    }
    if(c != 'n' && c != 't' && c != 'f'){
        return "expected a value";
    }

    const char* word = c == 'n' ? "null" : c == 't' ? "true" : "false";
    while(*word){
        if(*d->cur != *word){
            return "invalid literal";
        }
        d->cur++;
        word++;
    }
    *value = c == 'n' ? NULL_VAL : BOOL_VAL(c == 't');
    return NULL;
}

static const char* decode(VM* vm, const ObjectString* text, Value* value, size_t* offset){
    Value* base = vm->stackTop;
    Decoder d = {vm, text->chars, text->chars + text->length, newStringBuilder(vm)};
    push(vm, OBJECT_VAL(d.buf));
    const char* error = readValue(&d, 0, value);
    if(!error){
        skipSpace(&d);
        if(d.cur != d.end) error = "trailing input";
    }

    // Drop scratch space and any keys/containers left by an incomplete parse.
    vm->stackTop = base;
    *offset = (size_t)(d.cur - text->chars);
    return error;
}

static Value json_decode(VM* vm, int argCount, Value* args){
    if(argCount != 1 || !IS_STRING(args[0])){
        runtimeError(vm, "json.decode expects one string.");
        return NULL_VAL;
    }
    Value value;
    size_t offset;
    const char* error = decode(vm, AS_STRING(args[0]), &value, &offset);
    if(!error) return value;
    runtimeError(vm, "json.decode at byte %zu: %s.", offset, error);
    return NULL_VAL;
}

static Value json_tryDecode(VM* vm, int argCount, Value* args){
    if(argCount != 1 || !IS_STRING(args[0])){
        runtimeError(vm, "json.tryDecode expects one string.");
        return NULL_VAL;
    }
    ObjectMap* result = newMap(vm);
    push(vm, OBJECT_VAL(result));
    Value value;
    size_t offset;
    const char* error = decode(vm, AS_STRING(args[0]), &value, &offset);
    if(error){
        mapCString(vm, result, "error", OBJECT_VAL(copyString(vm, error, (int)strlen(error))));
        mapCString(vm, result, "offset", NUM_VAL((double)offset));
    }else{
        // mapCString roots the decoded value before allocating the key.
        mapCString(vm, result, "value", value);
    }
    mapCString(vm, result, "ok", BOOL_VAL(!error));
    return pop(vm);
}

void initJsonModule(VM* vm, ObjectModule* module){
    defineCFunc(vm, &module->members, "encode", json_encode);
    defineCFunc(vm, &module->members, "decode", json_decode);
    defineCFunc(vm, &module->members, "tryDecode", json_tryDecode);
}
