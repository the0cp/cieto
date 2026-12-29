#include "file.h"
#include "compiler.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

    fclose(file);
    // The scanner treats NUL as end of input. Never accept just a prefix.
    if(memchr(content, '\0', size) != NULL){
        free(content);
        return EILSEQ;
    }
    content[size] = '\0';
    *source = content;
    return 0;
}

static char* loadSource(const char* path, const DiagSink* diag){
    char* source;
    int error = readScript(path, &source);
    if(error == 0){
        return source;
    }

    const char* reason = error == EILSEQ ? "NUL byte in script source" : strerror(error);
    if(diag != NULL && diag->emit != NULL){
        char message[VM_ERROR_MESSAGE_MAX];
        snprintf(message, sizeof(message), "Could not read file: %s.", reason);
        Diagnostic failure = {.severity = DIAG_ERROR, .srcName = path, .message = message};
        diag->emit(&failure, diag->userData);
    }else{
        fprintf(stderr, "Could not read file '%s': %s.\n", path, reason);
    }
    return NULL;
}

InterpreterStatus compileScript(
    VM* vm, const char* path, const CompileOpts* opts, const DiagSink* diag, ObjectFunc** result
){
    char* source = loadSource(path, diag);
    if(source == NULL){
        return VM_RUNTIME_ERROR;
    }

    jmp_buf errorTarget;
    jmp_buf* previousTarget = vm->errorTarget;
    vm->errorTarget = &errorTarget;
    if(setjmp(errorTarget) != 0){
        vm->errorTarget = previousTarget;
        recover(vm);
        free(source);
        return vm->errorStatus;
    }

    *result = compileWithDiag(vm, source, path, opts, diag);
    vm->errorTarget = previousTarget;
    free(source);
    return *result != NULL ? VM_OK : VM_COMPILE_ERROR;
}

InterpreterStatus runScript(VM* vm, const char* path, const CompileOpts* opts){
    char* source = loadSource(path, NULL);
    if(source == NULL){
        return VM_RUNTIME_ERROR;
    }

    InterpreterStatus status = interpretWithOpts(vm, source, path, opts);
    free(source);
    return status;
}
