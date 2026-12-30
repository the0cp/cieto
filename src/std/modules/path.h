#ifndef CIETO_MODULES_PATH_H
#define CIETO_MODULES_PATH_H

#include "vm.h"

#ifdef _WIN32
    #define PATH_SEP '\\'
#else
    #define PATH_SEP '/'
#endif

static inline bool isPathSep(char c){
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

void initPathModule(VM* vm, ObjectModule* module);

#endif
