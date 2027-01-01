#ifndef CIETO_COMPILER_H
#define CIETO_COMPILER_H

#include "vm.h"
#include "scanner.h"
#include "diagnostic.h"
#include "common.h"

#define REG_MAX (MASK_A + 1)
#define UPVAL_MAX (MASK_B + 1)
#define ARG_MAX (MASK_B - 1)
#define LOOP_MAX 16
#define CASE_MAX 32

typedef struct{
    Token name;
    int depth;
    int reg;
}Local;

typedef struct{
    Scanner scanner;
    const char* code;
    const char* srcName;
    Token pre;  // Previous token
    Token cur;  // Current token
    Token next;
    bool hasNext;
    bool hadError;  // Flag to indicate if there was a compilation error
    bool panic; // Flag to indicate if we are in panic mode
}Parser;

typedef struct{
    int start;
    int scopeDepth;
    int breakJump;
    int continueJump;
    int breakCnt;
}Loop;

typedef struct{
    uint8_t index;  // pointing to local or upvalue
    bool isLocal;   // T: local; F: upvalue
}Upvalue;

typedef struct Compiler{
    struct Compiler* enclosing;  // Enclosing compiler for nested functions
    Parser parser;
    VM* vm;
    GlobalEnv* globals;   // point to defining module's global env for global access
    Local locals[REG_MAX];
    int localCnt;
    Upvalue upvalues[UPVAL_MAX];
    int upvalueCnt;
    int scopeDepth;
    Loop loops[LOOP_MAX];
    int loopCnt;
    int freeReg;
    int maxRegSlots;
    FuncType type;
    CompileOpts opts;
    DiagSink diag;
    ObjectFunc* func;
}Compiler;

typedef enum{
    EXPR_VOID,
    EXPR_NULL,
    EXPR_TRUE,
    EXPR_FALSE,
    EXPR_K,
    EXPR_NUM,
    EXPR_LOCAL,
    EXPR_UPVAL,
    EXPR_GLOBAL,
    EXPR_INDEX,
    EXPR_PROP,
    EXPR_TBD,   // relocatable instruction result
    EXPR_REG,
    EXPR_CALL,
}ExprType;

typedef struct{
    ExprType type;
    union{
        struct{
            int index;
            int aux;
        }loc;
        double num;
    }data;
}ExprDesc;

ObjectFunc* compile(VM* vm, const char* code, const char* srcName);
ObjectFunc* compileWithOpts(VM* vm, const char* code, const char* srcName, const CompileOpts* opts);
ObjectFunc* compileWithDiag(
    VM* vm,
    const char* code,
    const char* srcName,
    const CompileOpts* opts,
    const DiagSink* diag
);
void markCompilerRoots(VM* vm);

#endif // CIETO_COMPILER_H
