#include "file.h"
#include "vm.h"
#include "compiler.h"
#include "chunk.h"
#include "debug.h"

#include <errno.h>
#include <stdint.h>

static bool endsWith(const char* str, const char* suffix){
    if(!str || !suffix) return false;
    size_t str_len = strlen(str);
    size_t suffix_len = strlen(suffix);
    if(suffix_len > str_len)    return false;
    return strncmp(str+str_len-suffix_len, suffix, suffix_len) == 0;
}

int readScript(const char* path, char** source){
    if(path == NULL || source == NULL){
        return EINVAL;
    }

    *source = NULL;

    FILE* file = fopen(path, "rb");
    if(file == NULL){
        return errno != 0 ? errno : EIO;
    }

    if(fseek(file, 0L, SEEK_END) != 0){
        int error = errno != 0 ? errno : EIO;
        fclose(file);
        return error;
    }

    long end = ftell(file);
    if(end < 0 || (uintmax_t)end > SIZE_MAX - 1){
        int error = end < 0 && errno != 0 ? errno : EFBIG;
        fclose(file);
        return error;
    }

    if(fseek(file, 0L, SEEK_SET) != 0){
        int error = errno != 0 ? errno : EIO;
        fclose(file);
        return error;
    }

    size_t size = (size_t)end;
    char* content = malloc(size + 1);
    if(content == NULL){
        fclose(file);
        return ENOMEM;
    }

    size_t read = fread(content, 1, size, file);
    if(read != size){
        int error = ferror(file) && errno != 0 ? errno : EIO;
        free(content);
        fclose(file);
        return error;
    }

    content[size] = '\0';
    fclose(file);
    *source = content;
    return 0;
}

static ObjectFunc* compileSource(
    VM* vm,
    const char* source,
    const char* path,
    const CompileOpts* opts,
    InterpreterStatus* status
){
    jmp_buf errorTarget;
    jmp_buf* previousTarget = vm->errorTarget;
    vm->errorTarget = &errorTarget;

    if(setjmp(errorTarget) != 0){
        *status = vm->errorStatus;
        vm->errorTarget = previousTarget;
        recover(vm);
        return NULL;
    }

    ObjectFunc* func = compileWithOpts(vm, source, path, opts);
    vm->errorTarget = previousTarget;
    *status = func != NULL ? VM_OK : VM_COMPILE_ERROR;
    return func;
}

int runScript(VM* vm, const char* path) {
    return runScriptWithOpts(vm, path, NULL);
}

int runScriptWithOpts(VM* vm, const char* path, const CompileOpts* opts) {
    char* content;
    int error = readScript(path, &content);
    if(error != 0){
        fprintf(stderr, "Could not read file '%s': %s.\n", path, strerror(error));
        return EXIT_FAILURE;
    }

    InterpreterStatus status = interpretWithOpts(vm, content, path, opts);
    free(content);
    return status == VM_OK ? EXIT_SUCCESS : EXIT_FAILURE;
}

int buildScript(VM* vm, const char* path){
    char* source;
    int error = readScript(path, &source);
    if(error != 0){
        fprintf(stderr, "Could not read file '%s': %s.\n", path, strerror(error));
        return EXIT_FAILURE;
    }

    Chunk chunk;
    initChunk(&chunk);

    InterpreterStatus status;
    ObjectFunc* func = compileSource(vm, source, path, NULL, &status);
    if(func == NULL){
        free(source);
        freeChunk(vm, &chunk);
        return status == VM_COMPILE_ERROR ? 65 : EXIT_FAILURE;
    }

    char outputPath[1024];
    strncpy(outputPath, path, sizeof(outputPath) - 1);
    outputPath[sizeof(outputPath) - 1] = '\0';  // null end
    char* dot = strrchr(outputPath, '.');
    int base_len;
    if(dot != NULL){
        base_len = dot - outputPath;
    }else{
        base_len = strlen(path);
    }

    int written = snprintf(outputPath, sizeof(outputPath), "%.*s.pco", base_len, path);

    if(written < 0 || written >= sizeof(outputPath)){
        fprintf(stderr, "Error: Could not generate output path");
        free(source);
        freeChunk(vm, &chunk);
        return 70;
    }

    printf("Compiling %s to %s...\n", path, outputPath);

    // serializeChunk();

    free(source);
    freeChunk(vm, &chunk);
    printf("Compilation successful.\n");
    return 0;
}

int dumpScript(VM* vm, const char* path){
    return dumpScriptWithOpts(vm, path, NULL);
}

int dumpScriptWithOpts(VM* vm, const char* path, const CompileOpts* opts){
    char* source;
    int error = readScript(path, &source);
    if(error != 0){
        fprintf(stderr, "Could not read file '%s': %s.\n", path, strerror(error));
        return EXIT_FAILURE;
    }

    InterpreterStatus status;
    ObjectFunc* func = compileSource(vm, source, path, opts, &status);

    free(source);

    if(func == NULL){
        return status == VM_COMPILE_ERROR ? 65 : EXIT_FAILURE;
    }

    dasmFunction(func, vm->curGlobal);
    return 0;
}
