#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#define _FILE_OFFSET_BITS 64
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif

#include "common.h"
#include "mem.h"
#include "vm.h"
#include "object.h"
#include "value.h"
#include "registry.h"
#include "fs.h"
#include "glob.h"
#include "path.h"

static void reportFileError(VM* vm, const char* action, const char* path, int errorCode){
    if(path != NULL){
        if(errorCode != 0){
            runtimeError(vm, "%s '%s': %s.", action, path, strerror(errorCode));
        }else{
            runtimeError(vm, "%s '%s'.", action, path);
        }
    }else if(errorCode != 0){
        runtimeError(vm, "%s: %s.", action, strerror(errorCode));
    }else{
        runtimeError(vm, "%s.", action);
    }
}

// Keep the buffer outside GC until the caller has handled any close error.
static ObjectString* readRemainingFile(VM* vm, FILE* file){
    size_t capacity = 0;
    size_t used = 0;
    ObjectString* buffer = NULL;
    char chunk[4096];
    for(;;){
        errno = 0;
        size_t n = fread(chunk, 1, sizeof(chunk), file);
        if(ferror(file)){
            int errorCode = errno;
            free(buffer);
            reportFileError(vm, "Could not read file", NULL, errorCode);
            return NULL;
        }
        if(n > (size_t)INT_MAX - used){
            free(buffer);
            runtimeError(vm, "File content is too large to read.");
            return NULL;
        }

        if(!buffer || used + n > capacity){
            capacity *= 2;
            if(capacity < used + n) capacity = used + n;
            if(capacity > INT_MAX) capacity = INT_MAX;
            ObjectString* next = realloc(buffer, sizeof(*buffer) + capacity + 1);
            if(!next){
                free(buffer);
                runtimeError(vm, "Could not allocate memory for file content.");
                return NULL;
            }
            buffer = next;
        }
        if(n == 0) break;
        memcpy(buffer->chars + used, chunk, n);
        used += n;
    }
    buffer->length = used;
    return buffer;
}

#define GET_FILE(val) \
    if(!IS_FILE(val)){ \
        runtimeError(vm, "Expected a file object.\n"); \
        return NULL_VAL; \
    } \
    ObjectFile* fileObj = AS_FILE(val); \
    if(!fileObj->isOpen || fileObj->handle == NULL){ \
        runtimeError(vm, "File is not open.\n"); \
        return NULL_VAL; \
    }

Value file_read(VM* vm, int argCount, Value* args){
    GET_FILE(args[-1]);
    if(argCount != 0){
        runtimeError(vm, "file.read expects no arguments.");
        return NULL_VAL;
    }

    ObjectString* content = readRemainingFile(vm, fileObj->handle);
    if(!content) return NULL_VAL;
    return OBJECT_VAL(adoptString(vm, content, (int)content->length));
}

Value file_close(VM* vm, int argCount, Value* args){
    GET_FILE(args[-1]);
    if(argCount != 0){
        runtimeError(vm, "file.close expects no arguments.");
        return NULL_VAL;
    }

    FILE* handle = fileObj->handle;
    fileObj->isOpen = false;
    fileObj->handle = NULL;

    errno = 0;
    if(fclose(handle) != 0){
        reportFileError(vm, "Could not close file", NULL, errno);
    }
    return NULL_VAL;
}

Value file_write(VM* vm, int argCount, Value* args){
    GET_FILE(args[-1]);
    if(argCount != 1 || !IS_STRING(args[0])){
        runtimeError(vm, "file.write expects a single string argument.\n");
        return NULL_VAL;
    }

    ObjectString* content = AS_STRING(args[0]);
    errno = 0;
    size_t written = fwrite(content->chars, 1, (size_t)content->length, fileObj->handle);
    if(written != (size_t)content->length || ferror(fileObj->handle)){
        reportFileError(vm, "Could not write all content to file", NULL, errno);
        return NULL_VAL;
    }

    errno = 0;
    if(fflush(fileObj->handle) != 0){
        reportFileError(vm, "Could not flush file content", NULL, errno);
    }
    return NULL_VAL;
}

Value file_readLine(VM* vm, int argCount, Value* args){
    GET_FILE(args[-1]);
    if(argCount != 0){
        runtimeError(vm, "file.readLine expects no arguments.");
        return NULL_VAL;
    }

    size_t capacity = 128;
    size_t length = 0;
    char* buffer = (char*)reallocate(vm, NULL, 0, capacity);
    int c;
    errno = 0;
    while(true){
        c = fgetc(fileObj->handle);
        if(c == EOF || c == '\n'){
            break;
        }
        if(c == '\r')   continue;

        if(length + 1 >= capacity){
            size_t old = capacity;
            capacity *= 2;
            buffer = (char*)reallocate(vm, buffer, old, capacity);
        }
        buffer[length++] = (char)c;
    }

    if(c == EOF && ferror(fileObj->handle)){
        int errorCode = errno;
        reallocate(vm, buffer, capacity, 0);
        reportFileError(vm, "Could not read line from file", NULL, errorCode);
        return NULL_VAL;
    }

    if(length == 0 && c == EOF){
        reallocate(vm, buffer, capacity, 0);
        return NULL_VAL;
    }

    ObjectString* lineStr = copyString(vm, buffer, (int)length);
    reallocate(vm, buffer, capacity, 0);
    return OBJECT_VAL(lineStr);
}

static Value fs_open(VM* vm, int argCount, Value* args){
    if(argCount < 1 || argCount > 2 || !IS_STRING(args[0]) ||
       (argCount == 2 && !IS_STRING(args[1]))){
        runtimeError(vm, "fs.open expects a path string and an optional mode string.");
        return NULL_VAL;
    }

    char* path = AS_CSTRING(args[0]);
    char* mode = "r";
    if(argCount == 2){
        mode = AS_CSTRING(args[1]);
    }

    errno = 0;
    FILE* file = fopen(path, mode);
    if(!file){
        int errorCode = errno;
        if(errorCode != 0){
            runtimeError(vm, "Could not open file '%s' with mode '%s': %s.",
                         path, mode, strerror(errorCode));
        }else{
            runtimeError(vm, "Could not open file '%s' with mode '%s'.", path, mode);
        }
        return NULL_VAL;
    }
    return OBJECT_VAL(newFile(vm, file));
}


static Value fs_readFile(VM* vm, int argCount, Value* args){
    if(argCount != 1 || !IS_STRING(args[0])){
        runtimeError(vm, "fs.read expects a single string argument.\n");
        return NULL_VAL;
    }

    char* path = AS_CSTRING(args[0]);
    errno = 0;
    FILE* file = fopen(path, "rb");
    if(!file){
        reportFileError(vm, "Could not open file", path, errno);
        return NULL_VAL;
    }

    ObjectString* content = readRemainingFile(vm, file);
    if(!content){
        fclose(file);
        return NULL_VAL;
    }

    errno = 0;
    if(fclose(file) != 0){
        int errorCode = errno;
        free(content);
        reportFileError(vm, "Could not close file after reading", path, errorCode);
        return NULL_VAL;
    }

    return OBJECT_VAL(adoptString(vm, content, (int)content->length));
}

static Value fs_readLines(VM* vm, int argCount, Value* args){
    // read all lines
    if(argCount != 1 || !IS_STRING(args[0])){
        runtimeError(vm, "fs.rline expects a single string argument.\n");
        return NULL_VAL;
    }

    char* path = AS_CSTRING(args[0]);
    errno = 0;
    FILE* file = fopen(path, "r");
    if(!file){
        reportFileError(vm, "Could not open file", path, errno);
        return NULL_VAL;
    }

    ObjectList* list = newList(vm, 0);
    push(vm, OBJECT_VAL(list));

    char line[1024];
    errno = 0;
    while(fgets(line, sizeof(line), file)){
        size_t len = strlen(line);
        if(len > 0 && line[len - 1] == '\n'){
            line[len - 1] = '\0';
            len--;
        }

        ObjectString* lineStr = copyString(vm, line, (int)len);
        push(vm, OBJECT_VAL(lineStr));
        appendToList(vm, list, OBJECT_VAL(lineStr));
        pop(vm);
    }

    if(ferror(file)){
        int errorCode = errno;
        fclose(file);
        pop(vm);
        reportFileError(vm, "Could not read file", path, errorCode);
        return NULL_VAL;
    }

    errno = 0;
    if(fclose(file) != 0){
        int errorCode = errno;
        pop(vm);
        reportFileError(vm, "Could not close file after reading", path, errorCode);
        return NULL_VAL;
    }

    pop(vm);
    return OBJECT_VAL(list);
}

static Value writeFile(VM* vm, const char* path, const ObjectString* content, bool append){
    errno = 0;
    FILE* file = fopen(path, append ? "ab" : "wb");
    if(!file){
        const char* error = append ? "Could not open file for appending" : "Could not open file for writing";
        reportFileError(vm, error, path, errno);
        return NULL_VAL;
    }

    errno = 0;
    size_t written = fwrite(content->chars, 1, content->length, file);
    int writeError = errno;
    bool writeFailed = written != content->length || ferror(file);

    errno = 0;
    int closeResult = fclose(file);
    int closeError = errno;

    if(writeFailed){
        reportFileError(vm, "Could not write all content to file", path, writeError);
        return NULL_VAL;
    }
    if(closeResult != 0){
        reportFileError(vm, "Could not close file after writing", path, closeError);
        return NULL_VAL;
    }
    return BOOL_VAL(true);
}

static Value fs_writeFile(VM* vm, int argCount, Value* args){
    if(argCount != 2 || !IS_STRING(args[0]) || !IS_STRING(args[1])){
        runtimeError(vm, "fs.write expects two string arguments.\n");
        return NULL_VAL;
    }
    return writeFile(vm, AS_CSTRING(args[0]), AS_STRING(args[1]), false);
}

static Value fs_appendFile(VM* vm, int argCount, Value* args){
    if(argCount != 2 || !IS_STRING(args[0]) || !IS_STRING(args[1])){
        runtimeError(vm, "fs.append expects path and content strings.\n");
        return NULL_VAL;
    }
    return writeFile(vm, AS_CSTRING(args[0]), AS_STRING(args[1]), true);
}

static bool checkPaths(VM* vm, const char* name, int expected, int argCount, Value* args){
    if(argCount != expected){
        runtimeError(vm, "%s expects %s.", name, expected == 1 ? "one path" : "two paths");
        return false;
    }
    for(int i = 0; i < argCount; i++){
        if(!IS_STRING(args[i]) || memchr(AS_CSTRING(args[i]), '\0', AS_STRING(args[i])->length)){
            runtimeError(vm, "%s expects string paths without null bytes.", name);
            return false;
        }
    }
    return true;
}

static Value fs_stat(VM* vm, int argCount, Value* args){
    if(!checkPaths(vm, "fs.stat", 1, argCount, args)){
        return NULL_VAL;
    }

    const char* path = AS_CSTRING(args[0]);
    struct stat info;
    if(stat(path, &info) != 0){
        reportFileError(vm, "Could not stat file", path, errno);
        return NULL_VAL;
    }

    ObjectMap* result = newMap(vm);
    push(vm, OBJECT_VAL(result));
    mapCString(vm, result, "size", NUM_VAL((double)info.st_size));
    mapCString(vm, result, "mtime", NUM_VAL((double)info.st_mtime));
    mapCString(vm, result, "isFile", BOOL_VAL(S_ISREG(info.st_mode)));
    mapCString(vm, result, "isDir", BOOL_VAL(S_ISDIR(info.st_mode)));
    pop(vm);
    return OBJECT_VAL(result);
}

static Value fs_copy(VM* vm, int argCount, Value* args){
    if(!checkPaths(vm, "fs.copy", 2, argCount, args)){
        return NULL_VAL;
    }

    const char* src = AS_CSTRING(args[0]);
    const char* dest = AS_CSTRING(args[1]);
#ifdef _WIN32
    int input = open(src, O_RDONLY | O_BINARY | O_NOINHERIT);
#else
    // Opening a FIFO must not wait for a writer before we can reject it.
    int input = open(src, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
#endif
    if(input < 0){
        reportFileError(vm, "Could not open copy source", src, errno);
        return NULL_VAL;
    }

    int output = -1;
    int error = 0;
    struct stat info;
    if(fstat(input, &info) != 0){
        error = errno;
        goto cleanup;
    }
    if(!S_ISREG(info.st_mode)){
        error = EINVAL;
        goto cleanup;
    }

    // Exclusive creation also protects the source when both paths name it.
#ifdef _WIN32
    output = open(dest, O_WRONLY | O_CREAT | O_EXCL | O_BINARY | O_NOINHERIT, S_IREAD | S_IWRITE);
#else
    output = open(dest, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, info.st_mode & 0777);
#endif
    if(output < 0){
        error = errno;
        goto cleanup;
    }

    char buffer[16384];
    for(;;){
        ssize_t count = read(input, buffer, sizeof(buffer));
        if(count == 0){
            break;
        }
        if(count < 0){
            if(errno == EINTR){
                continue;
            }
            error = errno;
            goto cleanup;
        }

        ssize_t offset = 0;
        while(offset < count){
            ssize_t written = write(output, buffer + offset, count - offset);
            if(written < 0 && errno == EINTR){
                continue;
            }
            if(written <= 0){
                error = written < 0 ? errno : EIO;
                goto cleanup;
            }
            offset += written;
        }
    }

cleanup:
    if(output >= 0 && close(output) != 0 && !error){
        error = errno;
    }
    if(close(input) != 0 && !error){
        error = errno;
    }
    if(error){
        if(output >= 0){
            remove(dest);
        }
        runtimeError(vm, "Could not copy '%s' to '%s': %s.", src, dest, strerror(error));
        return NULL_VAL;
    }
    return BOOL_VAL(true);
}

#ifndef _WIN32
static int moveNoReplace(const char* src, const char* dest){
#if defined(__linux__) && defined(RENAME_NOREPLACE)
    if(renameat2(AT_FDCWD, src, AT_FDCWD, dest, RENAME_NOREPLACE) == 0){
        return 0;
    }
    if(errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP){
        return errno;
    }
#endif
    // Some filesystems (including WSL's 9p mounts) lack RENAME_NOREPLACE.
    // link() also refuses an existing destination, but both names briefly exist.
    if(link(src, dest) != 0){
        return errno;
    }
    if(unlink(src) != 0){
        int error = errno;
        unlink(dest);
        return error;
    }
    return 0;
}
#endif

static Value fs_move(VM* vm, int argCount, Value* args){
    if(!checkPaths(vm, "fs.move", 2, argCount, args)){
        return NULL_VAL;
    }

    const char* src = AS_CSTRING(args[0]);
    const char* dest = AS_CSTRING(args[1]);
#ifdef _WIN32
    // MoveFileEx can succeed when dest is another hard link to src.
    if(GetFileAttributesA(dest) != INVALID_FILE_ATTRIBUTES){
        runtimeError(vm, "Could not move '%s' to '%s': destination already exists.", src, dest);
        return NULL_VAL;
    }
    if(!MoveFileExA(src, dest, 0)){
        DWORD error = GetLastError();
        runtimeError(vm, "Could not move '%s' to '%s': Windows error %lu.", src, dest, error);
        return NULL_VAL;
    }
#else
    int error = moveNoReplace(src, dest);
    if(error){
        runtimeError(vm, "Could not move '%s' to '%s': %s.", src, dest, strerror(error));
        return NULL_VAL;
    }
#endif
    return BOOL_VAL(true);
}

static Value fs_exists(VM* vm, int argCount, Value* args){
    if(argCount != 1 || !IS_STRING(args[0])){
        runtimeError(vm, "fs.exists expects a single string argument.\n");
        return NULL_VAL;
    }

    char* path = AS_CSTRING(args[0]);
    FILE* file = fopen(path, "rb");
    if(file){
        fclose(file);
        return BOOL_VAL(true);
    }
    return BOOL_VAL(false);
}

static Value fs_remove(VM* vm, int argCount, Value* args){
    if(argCount != 1 || !IS_STRING(args[0])){
        runtimeError(vm, "fs.remove expects a single string argument.\n");
        return NULL_VAL;
    }

    return BOOL_VAL(remove(AS_CSTRING(args[0])) == 0);
}

typedef struct{
    const char* base;
    const char* pattern;
    bool ignoreCase;
    Value exclude;
    bool recursive;
    ObjectList* matches;
}GlobSearch;

static void scanDir(VM* vm, const GlobSearch* search, const char* relDir);

static Value fs_listDir(VM* vm, int argCount, Value* args){
    if(argCount != 1){
        runtimeError(vm, "fs.list expects a single argument.\n");
        return NULL_VAL;
    }

    GlobSearch search = {.base = ".", .pattern = "*", .exclude = NULL_VAL};
    if(IS_STRING(args[0])){
        search.base = AS_CSTRING(args[0]);
    }else if(IS_INSTANCE(args[0])){
        ObjectInstance* instance = AS_INSTANCE(args[0]);
        Value val;

        if(instanceGetField(vm, instance, copyString(vm, "Dir", 3), &val) && IS_STRING(val)){
            search.base = AS_CSTRING(val);
        }
        if(instanceGetField(vm, instance, copyString(vm, "Pattern", 7), &val) && IS_STRING(val)){
            search.pattern = AS_CSTRING(val);
        }
        if(instanceGetField(vm, instance, copyString(vm, "IgnoreCase", 10), &val) && IS_BOOL(val)){
            search.ignoreCase = AS_BOOL(val);
        }
        if(instanceGetField(vm, instance, copyString(vm, "Exclude", 7), &val)){
            search.exclude = val;
        }
        if(instanceGetField(vm, instance, copyString(vm, "Recursive", 9), &val) && IS_BOOL(val)){
            search.recursive = AS_BOOL(val);
        }
    }else{
        runtimeError(vm, "fs.list argument must be a string or a Glob object.\n");
        return NULL_VAL;
    }

    search.matches = newList(vm, 0);
    push(vm, OBJECT_VAL(search.matches));
    scanDir(vm, &search, "");
    return pop(vm);
}

static Value fs_mkdir(VM* vm, int argCount, Value* args){
    if(argCount != 1 || !IS_STRING(args[0])){
        runtimeError(vm, "fs.mkdir expects a single string argument.\n");
        return NULL_VAL;
    }

    char* path = AS_CSTRING(args[0]);
    int result;

    #ifdef _WIN32
    result = _mkdir(path);
    #else
    // POSIX mkdir with 0755 permission
    result = mkdir(path, 0755);
    #endif

    return BOOL_VAL(result == 0);
}

static Value fs_isDir(VM* vm, int argCount, Value* args){
    if(argCount != 1 || !IS_STRING(args[0])){
        runtimeError(vm, "fs.isdir expects a single string argument.\n");
        return NULL_VAL;
    }

    struct stat info;
    return BOOL_VAL(stat(AS_CSTRING(args[0]), &info) == 0 && S_ISDIR(info.st_mode));
}

static bool isExcluded(const GlobSearch* search, const char* path){
    if(IS_STRING(search->exclude)){
        return glob_match_string(path, AS_CSTRING(search->exclude), search->ignoreCase);
    }
    if(!IS_LIST(search->exclude)) return false;
    const ObjectList* list = AS_LIST(search->exclude);
    for(int i = 0; i < list->count; i++){
        Value pattern = list->items[i];
        if(IS_STRING(pattern) && glob_match_string(path, AS_CSTRING(pattern), search->ignoreCase)){
            return true;
        }
    }
    return false;
}

static void visitEntry(VM* vm, const GlobSearch* search, const char* dir, const char* name, bool isDir){
    if(strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return;

    char path[1024];
    if(*dir){
        snprintf(path, sizeof(path), "%s%c%s", dir, PATH_SEP, name);
    }else{
        snprintf(path, sizeof(path), "%s", name);
    }
    if(glob_match_string(path, search->pattern, search->ignoreCase) && !isExcluded(search, path)){
        ObjectString* str = copyString(vm, path, (int)strlen(path));
        push(vm, OBJECT_VAL(str));
        appendToList(vm, search->matches, OBJECT_VAL(str));
        pop(vm);
    }
    if(isDir && search->recursive){
        scanDir(vm, search, path);
    }
}

#ifndef _WIN32
static bool entryIsDir(DIR* dir, const struct dirent* entry){
#ifdef _DIRENT_HAVE_D_TYPE
    if(entry->d_type != DT_UNKNOWN) return entry->d_type == DT_DIR;
#endif
    struct stat st;
    return fstatat(dirfd(dir), entry->d_name, &st, 0) == 0 && S_ISDIR(st.st_mode);
}
#endif

static void scanDir(VM* vm, const GlobSearch* search, const char* relDir){
    char path[2048];
    if(*relDir){
        snprintf(path, sizeof(path), "%s%c%s", search->base, PATH_SEP, relDir);
    }else{
        snprintf(path, sizeof(path), "%s", search->base);
    }
#ifdef _WIN32
    char pattern[sizeof(path) + 4];
    snprintf(pattern, sizeof(pattern), "%s\\*.*", path);
    WIN32_FIND_DATAA entry;
    HANDLE dir = FindFirstFileA(pattern, &entry);
    if(dir == INVALID_HANDLE_VALUE) return;
    do{
        visitEntry(vm, search, relDir, entry.cFileName, entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    }while(FindNextFileA(dir, &entry));
    FindClose(dir);
#else
    DIR* dir = opendir(path);
    if(!dir) return;
    struct dirent* entry;
    while((entry = readdir(dir)) != NULL){
        bool isDir = search->recursive && entryIsDir(dir, entry);
        visitEntry(vm, search, relDir, entry->d_name, isDir);
    }
    closedir(dir);
#endif
}

void initFsModule(VM* vm, ObjectModule* module){
    defineCFunc(vm, &module->members, "read", fs_readFile);
    defineCFunc(vm, &module->members, "write", fs_writeFile);
    defineCFunc(vm, &module->members, "copy", fs_copy);
    defineCFunc(vm, &module->members, "move", fs_move);
    defineCFunc(vm, &module->members, "stat", fs_stat);
    defineCFunc(vm, &module->members, "exists", fs_exists);
    defineCFunc(vm, &module->members, "remove", fs_remove);
    defineCFunc(vm, &module->members, "list", fs_listDir);
    defineCFunc(vm, &module->members, "rlines", fs_readLines);
    defineCFunc(vm, &module->members, "append", fs_appendFile);
    defineCFunc(vm, &module->members, "open", fs_open);
    defineCFunc(vm, &module->members, "mkdir", fs_mkdir);
    defineCFunc(vm, &module->members, "isDir", fs_isDir);
}
