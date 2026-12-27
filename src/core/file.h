#ifndef FILE_H
#define FILE_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vm.h"

int readScript(const char* path, char** source);
int runScript(VM* vm, const char* path);
int runScriptWithOpts(VM* vm, const char* path, const CompileOpts* opts);
int buildScript(VM* vm, const char* path);
int dumpScript(VM* vm, const char* path);
int dumpScriptWithOpts(VM* vm, const char* path, const CompileOpts* opts);

#endif // FILE_H
