#ifndef CIETO_DEBUG_H
#define CIETO_DEBUG_H

#include "chunk.h"
#include "global_env.h"

typedef struct ObjectFunc ObjectFunc;

void dasmChunk(Chunk* chunk, const char* name, GlobalEnv* globals);
void dasmInstruction(Chunk* chunk, int offset, GlobalEnv* globals);

void dasmFunction(ObjectFunc* func, GlobalEnv* globals);

#endif  // CIETO_DEBUG_H
