#ifndef CIETO_HASHTABLE_H
#define CIETO_HASHTABLE_H

#include "common.h"
#include "value.h"

typedef struct ObjectString ObjectString;

typedef struct{
    Value key;
    Value value;
}Entry;

typedef struct{
    int count;
    int capacity;
    Entry* entries;
    uint64_t version;
}HashTable;

void initHashTable(HashTable* table);
void freeHashTable(VM* vm, HashTable* table);

bool tableGet(VM* vm, HashTable* table, Value key, Value* value);
bool tableSet(VM* vm, HashTable* table, Value key, Value value);
bool tableRemove(VM* vm, HashTable* table, Value key);
bool tableMerge(VM* vm, HashTable* from, HashTable* to);

static inline const Entry* tableNextEntry(const HashTable* table, int* cursor){
    // Skip runs of empty buckets with fewer loop branches during foreach.
    #pragma GCC unroll 4
    while(*cursor < table->capacity){
        const Entry* entry = &table->entries[(*cursor)++];
        if(!IS_EMPTY(entry->key)) return entry;
    }
    return NULL;
}

uint64_t hashString(const char* key, int len, uint64_t seed);
const Entry* tableFindString(VM* vm, const HashTable* table, const char* chars, int len, uint64_t hash);
void tableRemoveWhite(VM* vm, HashTable* table);
void markTable(VM* vm, HashTable* table);

#endif
