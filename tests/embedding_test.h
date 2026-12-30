#ifndef CIETO_EMBEDDING_TEST_H
#define CIETO_EMBEDDING_TEST_H

#include <stdio.h>
#include <string.h>

#include <cieto.h>

// These checks run in Release builds too. Each API call must run exactly once.
#define CHECK(expr) do { \
    if(!(expr)){ \
        fprintf(stderr, "%s:%d: %s failed\n", __FILE__, __LINE__, #expr); \
        return 1; \
    } \
} while(0)

#define CHECK_STATUS(expr, expected) do { \
    CieStatus actual_ = (expr); \
    if(actual_ != (expected)){ \
        fprintf(stderr, "%s:%d: %s returned %s, expected %s\n", __FILE__, __LINE__, \
                #expr, cie_status_string(actual_), #expected); \
        return 1; \
    } \
} while(0)

static inline bool errorContains(CieVM* vm, const char* text){
    const char* error = cie_vm_last_error(vm);
    return error && strstr(error, text);
}

// Both directions of the embedding tests use this callback. The counter is optional.
static inline void hostAdd(CieCall* call, void* userData){
    if(cie_call_arg_count(call) != 2){
        cie_call_error(call, "hostAdd() expects exactly two arguments.");
        return;
    }
    double left, right;
    if(!cie_call_get_number(call, 0, &left) || !cie_call_get_number(call, 1, &right)){
        cie_call_error(call, "hostAdd() expects two numbers.");
        return;
    }
    int* calls = userData;
    if(calls) (*calls)++;
    cie_call_return_number(call, left + right);
}

static inline int runWithVM(int (*test)(CieVM*)){
    CieVM* vm = cie_vm_create();
    CHECK(vm != NULL);
    int failed = test(vm);
    if(failed && cie_vm_last_error(vm)){
        fprintf(stderr, "Last VM error: %s\n", cie_vm_last_error(vm));
    }
    cie_vm_destroy(vm);
    return failed;
}

#endif
