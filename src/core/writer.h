#ifndef CIETO_WRITER_H
#define CIETO_WRITER_H

#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>

typedef void (*WriterFunc)(const char* text, size_t length, void* userData);

typedef struct Writer{
    WriterFunc write;
    void* userData;
} Writer;

Writer fileWriter(FILE* stream);
bool flushStdout(void);
void writerW(Writer* writer, const char* text, size_t length);
void writerWCString(Writer* writer, const char* text);
void writerWFormat(Writer* writer, const char* format, ...);

#endif // CIETO_WRITER_H
