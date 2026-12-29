#include <stdio.h>
#include <string.h>

#include <cieto.h>

static int testScript(CieVM* vm){
    CieModule* nested;
    CieValue value;
    if(cie_vm_import(vm, "module_cases/main.cies", &nested) != CIE_STATUS_OK ||
       cie_module_get(nested, "value", &value) != CIE_STATUS_OK ||
       value.type != CIE_VALUE_NUMBER || value.as.number != 42){
        fprintf(stderr, "Nested module import lost its relative path.\n");
        return 1;
    }

    CieModule* math;
    CieModule* same;
    CieValue args[] = {cie_value_number(20), cie_value_number(22)};
    if(cie_vm_import(vm, "math_lib.cies", &math) != CIE_STATUS_OK ||
       cie_vm_import(vm, "./math_lib.cies", &same) != CIE_STATUS_OK || math != same ||
       cie_module_get(math, "PI", &value) != CIE_STATUS_OK ||
       value.type != CIE_VALUE_NUMBER || value.as.number != 3.14159 ||
       cie_vm_call(vm, "add", 2, args, NULL) != CIE_STATUS_RUNTIME_ERROR ||
       cie_vm_eval(vm, "math_lib.PI;", NULL) != CIE_STATUS_RUNTIME_ERROR){
        fprintf(stderr, "Expected one cached module with its own namespace.\n");
        return 1;
    }

    int left = 20;
    CieHandle* add;
    if(cie_module_call(math, "add", CIE_ARGS(cie_value_number(left++), cie_value_number(22)), &value)
           != CIE_STATUS_OK || left != 21 || value.type != CIE_VALUE_NUMBER || value.as.number != 42 ||
       cie_module_get(math, "add", &value) != CIE_STATUS_UNSUPPORTED_TYPE ||
       cie_module_get_rooted(math, "add", &add) != CIE_STATUS_OK){
        fprintf(stderr, "Expected a callable module member and single evaluation of arguments.\n");
        return 1;
    }

    // A direct call sees the current binding. The handle keeps the old function.
    if(cie_vm_eval(vm,
        "import \"math_lib.cies\"; import \"gc\";\n"
        "math_lib.add = func(a, b){ return a - b; };\n"
        "math_lib.PI = \"a\\0b\"; gc.collect();", NULL) != CIE_STATUS_OK ||
       cie_module_call(math, "add", 2, args, &value) != CIE_STATUS_OK ||
       value.type != CIE_VALUE_NUMBER || value.as.number != -2 ||
       cie_handle_call(add, 2, args, &value) != CIE_STATUS_OK ||
       value.type != CIE_VALUE_NUMBER || value.as.number != 42 ||
       cie_module_get(math, "PI", &value) != CIE_STATUS_OK ||
       value.type != CIE_VALUE_STRING || value.as.string.length != 3 ||
       memcmp(value.as.string.data, "a\0b", 3) != 0){
        fprintf(stderr, "C and script imports should share state across GC.\n");
        return 1;
    }
    cie_handle_release(add);
    return 0;
}

static int testNative(CieVM* vm){
    CieModule* json;
    CieModule* gc;
    CieHandle* list;
    CieValue value;
    char* names[] = {"", "two words", "same", "same"};
    const char* expected = "[\"\",\"two words\",\"same\",\"same\"]";
    if(cie_vm_import(vm, "json", &json) != CIE_STATUS_OK ||
       cie_vm_import(vm, "gc", &gc) != CIE_STATUS_OK ||
       cie_module_call(json, "encode", CIE_ARGS(cie_argv(4, names)), &value) != CIE_STATUS_OK ||
       value.type != CIE_VALUE_STRING || strcmp(value.as.string.data, expected) != 0 ||
       cie_module_call_rooted(json, "decode", 1, &value, &list) != CIE_STATUS_OK ||
       cie_module_call(gc, "collect", 0, NULL, NULL) != CIE_STATUS_OK ||
       cie_module_call(json, "encode", CIE_ARGS(cie_ref(list)), &value) != CIE_STATUS_OK ||
       value.type != CIE_VALUE_STRING || strcmp(value.as.string.data, expected) != 0){
        fprintf(stderr, "Native module did not preserve list contents.\n");
        return 1;
    }
    cie_handle_release(list);

    CieModule* file;
    if(cie_vm_import(vm, "./gc", &file) != CIE_STATUS_RUNTIME_ERROR || file != NULL ||
       cie_module_call(gc, "collect", 0, NULL, NULL) != CIE_STATUS_OK){
        fprintf(stderr, "A script path must not resolve to the cached native module.\n");
        return 1;
    }

    char* bad[] = {"first", NULL};
    if(cie_module_call(json, "encode", CIE_ARGS(cie_argv(2, bad)), NULL) != CIE_STATUS_INVALID_ARGUMENT ||
       cie_module_call(json, "encode", CIE_ARGS(cie_argv(1, NULL)), NULL) != CIE_STATUS_INVALID_ARGUMENT ||
       cie_module_call(json, "encode", CIE_ARGS(cie_argv(-1, NULL)), NULL) != CIE_STATUS_INVALID_ARGUMENT ||
       cie_module_call(json, "encode", CIE_ARGS(cie_argv(0, NULL)), &value) != CIE_STATUS_OK ||
       value.type != CIE_VALUE_STRING || strcmp(value.as.string.data, "[]") != 0 ||
       cie_module_call(json, "encode", CIE_ARGS(cie_str(NULL)), &value) != CIE_STATUS_OK ||
       value.type != CIE_VALUE_STRING || strcmp(value.as.string.data, "null") != 0){
        fprintf(stderr, "Unexpected argv or nullable string behavior.\n");
        return 1;
    }
    return 0;
}

static int testErrors(CieVM* vm){
    CieModule* module;
    CieValue value;
    if(cie_vm_import(vm, "module_cases/syntax_error.cies", &module) != CIE_STATUS_COMPILE_ERROR ||
       module != NULL || !cie_vm_last_error(vm) || !strstr(cie_vm_last_error(vm), "syntax_error.cies")){
        fprintf(stderr, "Expected a compile diagnostic identifying the module.\n");
        return 1;
    }
    if(cie_vm_import(vm, "", &module) != CIE_STATUS_INVALID_ARGUMENT || module != NULL ||
       cie_vm_import(vm, "not_a_module.cies", &module) != CIE_STATUS_RUNTIME_ERROR || module != NULL ||
       cie_vm_import(vm, "module_cases/broken.cies", &module) != CIE_STATUS_RUNTIME_ERROR ||
       module != NULL || !cie_vm_last_error(vm) || !strstr(cie_vm_last_error(vm), "Division by zero")){
        fprintf(stderr, "Expected the original initialization error.\n");
        return 1;
    }
    if(cie_vm_import(vm, "module_cases/broken.cies", &module) != CIE_STATUS_RUNTIME_ERROR ||
       module != NULL || cie_vm_import(vm, "process_child_error.cies", &module) != CIE_STATUS_RUNTIME_ERROR ||
       module != NULL || cie_vm_eval(vm, "import \"module_cases/broken.cies\";", NULL) != CIE_STATUS_RUNTIME_ERROR){
        fprintf(stderr, "A failed initializer was treated as a successful import.\n");
        return 1;
    }

    CieHandle* member;
    if(cie_vm_import(vm, "math_lib.cies", &module) != CIE_STATUS_OK ||
       cie_module_get_rooted(module, "missing", &member) != CIE_STATUS_RUNTIME_ERROR || member != NULL ||
       !cie_vm_last_error(vm) || !strstr(cie_vm_last_error(vm), "missing") ||
       cie_module_call(module, "PI", 0, NULL, NULL) != CIE_STATUS_RUNTIME_ERROR ||
       cie_module_get(NULL, "PI", &value) != CIE_STATUS_INVALID_ARGUMENT ||
       cie_module_get(module, "PI", NULL) != CIE_STATUS_INVALID_ARGUMENT ||
       cie_module_call_rooted(module, "add", 0, NULL, NULL) != CIE_STATUS_INVALID_ARGUMENT ||
       cie_module_get(module, "PI", &value) != CIE_STATUS_OK || cie_vm_last_error(vm) != NULL){
        fprintf(stderr, "Module access did not recover after invalid calls.\n");
        return 1;
    }
    return 0;
}

int main(void){
    CieVM* vm = cie_vm_create();
    if(vm == NULL) return 1;
    int failed = testScript(vm) || testNative(vm) || testErrors(vm);
    if(failed && cie_vm_last_error(vm)) fprintf(stderr, "%s\n", cie_vm_last_error(vm));
    cie_vm_destroy(vm);
    return failed;
}
