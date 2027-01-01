#include "writer.h"

#include <stdarg.h>
#include <string.h>

#ifdef _WIN32
#include <io.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#endif

static void writeToFile(const char* text, size_t length, void* stream){
    fwrite(text, 1, length, stream);
}

Writer fileWriter(FILE* stream){
    return (Writer){writeToFile, stream};
}

bool flushStdout(void){
    if(fflush(stdout) == 0 && !ferror(stdout)) return true;

    // A parent can deliberately launch the CLI without a stdout stream.
#ifdef _WIN32
    if(_fileno(stdout) < 0) return true;
#else
    if(fcntl(STDOUT_FILENO, F_GETFD) == -1 && errno == EBADF) return true;
#endif
    fputs("Could not write to stdout.\n", stderr);
    return false;
}

void writerW(Writer* writer, const char* text, size_t length){
    if(writer == NULL || writer->write == NULL || text == NULL || length == 0){
        return;
    }

    writer->write(text, length, writer->userData);
}

void writerWCString(Writer* writer, const char* text){
    if(text == NULL){
        return;
    }

    writerW(writer, text, strlen(text));
}

void writerWFormat(Writer* writer, const char* format, ...){
    if(writer == NULL || writer->write == NULL || format == NULL){
        return;
    }

    char buffer[256];

    va_list args;
    va_start(args, format);
    int length = vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);

    if(length < 0){
        return;
    }

    if((size_t)length >= sizeof(buffer)){
        length = (int)sizeof(buffer) - 1;
    }

    writerW(writer, buffer, (size_t)length);
}
