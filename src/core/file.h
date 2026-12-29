#ifndef FILE_H
#define FILE_H

#include "diagnostic.h"
#include "vm.h"

int readScript(const char* path, char** source);
InterpreterStatus runScript(VM* vm, const char* path, const CompileOpts* opts);
InterpreterStatus compileScript(
    VM* vm, const char* path, const CompileOpts* opts, const DiagSink* diag, ObjectFunc** result
);

#endif // FILE_H
