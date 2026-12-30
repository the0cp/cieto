#include <limits.h>
#include <string.h>

#include "mem.h"
#include "registry.h"
#include "path.h"

#ifdef _WIN32
    #include <direct.h>
    #define getcwd _getcwd
#else
    #include <unistd.h>
#endif

#ifndef PATH_MAX
    #define PATH_MAX 4096
#endif

static bool hasDriveLetter(const ObjectString* str){
#ifdef _WIN32
    if(str->length < 2 || str->chars[1] != ':') return false;
    char c = str->chars[0];
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
#else
    (void)str;
    return false;
#endif
}

static bool isValid(const ObjectString* str){
    if(str->length == 0) return false;
    for(size_t i = 0; i < str->length; i++){
        char c = str->chars[i];
        if(c < 32) return false;
        switch(c){
            case '<': case '>': case '*': case '"': case '|': case '?':
                return false;
            case ':':
                if(i != 1 || !hasDriveLetter(str)) return false;
                break;
        }
    }
    return true;
}

static ObjectString* pathArgument(VM* vm, const char* name, int argCount, Value* args){
    if(argCount != 1 || !IS_STRING(args[0])){
        runtimeError(vm, "path.%s expects a single string argument.\n", name);
        return NULL;
    }
    ObjectString* path = AS_STRING(args[0]);
    if(!isValid(path)){
        runtimeError(vm, "path.%s received an invalid path string.\n", name);
        return NULL;
    }
    return path;
}

static Value path_join(VM* vm, int argCount, Value* args){
    if(argCount < 1){
        runtimeError(vm, "path.join expects at least one argument.\n");
        return NULL_VAL;
    }

    ObjectString* result = NULL;
    for(int i = 0; i < argCount; i++){
        if(!IS_STRING(args[i])){
            runtimeError(vm, "path.join expects string arguments.\n");
            return NULL_VAL;
        }
        ObjectString* next = AS_STRING(args[i]);
        if(i > 0 && !isValid(next)) continue;
        if(!result || result->length == 0 || hasDriveLetter(next)){
            result = next;
            continue;
        }

        bool leftSep = isPathSep(result->chars[result->length - 1]);
        bool rightSep = isPathSep(next->chars[0]);
        size_t skip = leftSep && rightSep;
        size_t offset = result->length + (!leftSep && !rightSep);
        size_t len = offset + next->length - skip;
        if(len > INT_MAX){
            runtimeError(vm, "Joined path is too long.");
            return NULL_VAL;
        }
        push(vm, OBJECT_VAL(result));
        char* chars = reallocate(vm, NULL, 0, len + 1);
        memcpy(chars, result->chars, result->length);
        if(offset > result->length) chars[result->length] = PATH_SEP;
        memcpy(chars + offset, next->chars + skip, next->length - skip);
        result = takeString(vm, chars, (int)len);
        pop(vm);
    }
    return OBJECT_VAL(result);
}

static int baseStart(const ObjectString* path, int* end){
    int i = (int)path->length;
    while(i > 0 && isPathSep(path->chars[i - 1])) i--;
    if(end) *end = i;
    while(i > 0 && !isPathSep(path->chars[i - 1])) i--;
    return i;
}

static Value path_base(VM* vm, int argCount, Value* args){
    ObjectString* path = pathArgument(vm, "base", argCount, args);
    if(!path) return NULL_VAL;
    int end;
    int start = baseStart(path, &end);
    return OBJECT_VAL(copyString(vm, path->chars + start, end - start));
}

static Value path_dirname(VM* vm, int argCount, Value* args){
    ObjectString* path = pathArgument(vm, "dir", argCount, args);
    if(!path) return NULL_VAL;
    int len = baseStart(path, NULL);
    if(len == 0) return OBJECT_VAL(copyString(vm, ".", 1));
    while(len > 1 && isPathSep(path->chars[len - 1])) len--;
    return OBJECT_VAL(copyString(vm, path->chars, len));
}

static Value path_ext(VM* vm, int argCount, Value* args){
    ObjectString* path = pathArgument(vm, "ext", argCount, args);
    if(!path) return NULL_VAL;
    for(int i = (int)path->length - 1; i >= 0 && !isPathSep(path->chars[i]); i--){
        if(path->chars[i] == '.'){
            return OBJECT_VAL(copyString(vm, path->chars + i, (int)path->length - i));
        }
    }
    return OBJECT_VAL(copyString(vm, "", 0));
}

static bool isAbsolute(const ObjectString* path){
#ifdef _WIN32
    return hasDriveLetter(path);
#else
    return path->chars[0] == '/';
#endif
}

static Value path_isAbs(VM* vm, int argCount, Value* args){
    ObjectString* path = pathArgument(vm, "isAbs", argCount, args);
    if(!path) return NULL_VAL;
    return BOOL_VAL(isAbsolute(path));
}

static Value path_abs(VM* vm, int argCount, Value* args){
    ObjectString* path = pathArgument(vm, "abs", argCount, args);
    if(!path) return NULL_VAL;
    if(isAbsolute(path)) return args[0];

    char cwd[PATH_MAX];
    if(getcwd(cwd, sizeof(cwd)) == NULL){
        runtimeError(vm, "Failed to get current working directory.\n");
        return NULL_VAL;
    }

    size_t cwdLen = strlen(cwd);
    size_t len = cwdLen + 1 + path->length;
    if(len > INT_MAX){
        runtimeError(vm, "Absolute path is too long.");
        return NULL_VAL;
    }
    char* chars = reallocate(vm, NULL, 0, len + 1);
    memcpy(chars, cwd, cwdLen);
    chars[cwdLen] = PATH_SEP;
    memcpy(chars + cwdLen + 1, path->chars, path->length);
    return OBJECT_VAL(takeString(vm, chars, (int)len));
}

static Value path_sep(VM* vm, int argCount, Value* args){
    if(argCount != 0){
        runtimeError(vm, "path.sep expects no arguments.\n");
        return NULL_VAL;
    }

    const char sep = PATH_SEP;
    return OBJECT_VAL(copyString(vm, &sep, 1));
}

void initPathModule(VM* vm, ObjectModule* module){
    defineCFunc(vm, &module->members, "join", path_join);
    defineCFunc(vm, &module->members, "base", path_base);
    defineCFunc(vm, &module->members, "dirname", path_dirname);
    defineCFunc(vm, &module->members, "ext", path_ext);
    defineCFunc(vm, &module->members, "isAbs", path_isAbs);
    defineCFunc(vm, &module->members, "abs", path_abs);
    defineCFunc(vm, &module->members, "sep", path_sep);
}
