#include "embedding_test.h"

static int testScript(CieVM* vm){
    CieModule* nested;
    CieValue value;
    CHECK_STATUS(cie_vm_import(vm, "module_cases/main.cies", &nested), CIE_STATUS_OK);
    CHECK_STATUS(cie_module_get(nested, "value", &value), CIE_STATUS_OK);
    CHECK(value.type == CIE_VALUE_NUMBER && value.as.number == 42);

    CieModule* math;
    CieModule* same;
    CieValue args[] = {cie_value_number(20), cie_value_number(22)};
    CHECK_STATUS(cie_vm_import(vm, "math_lib.cies", &math), CIE_STATUS_OK);
    CHECK_STATUS(cie_vm_import(vm, "./math_lib.cies", &same), CIE_STATUS_OK);
    CHECK(math == same);
    CHECK_STATUS(cie_module_get(math, "PI", &value), CIE_STATUS_OK);
    CHECK(value.type == CIE_VALUE_NUMBER && value.as.number == 3.14159);
    CHECK_STATUS(cie_vm_call(vm, "add", 2, args, NULL), CIE_STATUS_RUNTIME_ERROR);
    CHECK_STATUS(cie_vm_eval(vm, "math_lib.PI;", NULL), CIE_STATUS_RUNTIME_ERROR);

    int left = 20;
    CieHandle* add;
    CHECK_STATUS(cie_module_call(math, "add", CIE_ARGS(cie_num(left++), cie_num(22)), &value), CIE_STATUS_OK);
    CHECK(left == 21);
    CHECK(value.type == CIE_VALUE_NUMBER && value.as.number == 42);
    CHECK_STATUS(cie_module_get(math, "add", &value), CIE_STATUS_UNSUPPORTED_TYPE);
    CHECK_STATUS(cie_module_get_rooted(math, "add", &add), CIE_STATUS_OK);

    // A direct call sees the current binding. The handle keeps the old function.
    const char* replace =
        "import \"math_lib.cies\"; import \"gc\";\n"
        "math_lib.add = func(a, b){ return a - b; };\n"
        "math_lib.PI = \"a\\0b\"; gc.collect();";
    CHECK_STATUS(cie_vm_eval(vm, replace, NULL), CIE_STATUS_OK);
    CHECK_STATUS(cie_module_call(math, "add", 2, args, &value), CIE_STATUS_OK);
    CHECK(value.type == CIE_VALUE_NUMBER && value.as.number == -2);
    CHECK_STATUS(cie_handle_call(add, 2, args, &value), CIE_STATUS_OK);
    CHECK(value.type == CIE_VALUE_NUMBER && value.as.number == 42);
    CHECK_STATUS(cie_module_get(math, "PI", &value), CIE_STATUS_OK);
    CHECK(value.type == CIE_VALUE_STRING && value.as.string.length == 3);
    CHECK(memcmp(value.as.string.data, "a\0b", 3) == 0);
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
    CHECK_STATUS(cie_vm_import(vm, "json", &json), CIE_STATUS_OK);
    CHECK_STATUS(cie_vm_import(vm, "gc", &gc), CIE_STATUS_OK);
    CHECK_STATUS(cie_module_call(json, "encode", CIE_ARGS(cie_argv(4, names)), &value), CIE_STATUS_OK);
    CHECK(value.type == CIE_VALUE_STRING);
    CHECK(strcmp(value.as.string.data, expected) == 0);
    CHECK_STATUS(cie_module_call_rooted(json, "decode", 1, &value, &list), CIE_STATUS_OK);
    CHECK_STATUS(cie_module_call(gc, "collect", 0, NULL, NULL), CIE_STATUS_OK);
    CHECK_STATUS(cie_module_call(json, "encode", CIE_ARGS(cie_ref(list)), &value), CIE_STATUS_OK);
    CHECK(value.type == CIE_VALUE_STRING);
    CHECK(strcmp(value.as.string.data, expected) == 0);
    cie_handle_release(list);

    CieModule* file;
    CHECK_STATUS(cie_vm_import(vm, "./gc", &file), CIE_STATUS_RUNTIME_ERROR);
    CHECK(file == NULL);
    CHECK_STATUS(cie_module_call(gc, "collect", 0, NULL, NULL), CIE_STATUS_OK);

    char* bad[] = {"first", NULL};
    CHECK_STATUS(cie_module_call(json, "encode", CIE_ARGS(cie_argv(2, bad)), NULL), CIE_STATUS_INVALID_ARGUMENT);
    CHECK_STATUS(cie_module_call(json, "encode", CIE_ARGS(cie_argv(1, NULL)), NULL), CIE_STATUS_INVALID_ARGUMENT);
    CHECK_STATUS(cie_module_call(json, "encode", CIE_ARGS(cie_argv(-1, NULL)), NULL), CIE_STATUS_INVALID_ARGUMENT);
    CHECK_STATUS(cie_module_call(json, "encode", CIE_ARGS(cie_argv(0, NULL)), &value), CIE_STATUS_OK);
    CHECK(value.type == CIE_VALUE_STRING);
    CHECK(strcmp(value.as.string.data, "[]") == 0);
    CHECK_STATUS(cie_module_call(json, "encode", CIE_ARGS(cie_str(NULL)), &value), CIE_STATUS_OK);
    CHECK(value.type == CIE_VALUE_STRING);
    CHECK(strcmp(value.as.string.data, "null") == 0);
    return 0;
}

static int testErrors(CieVM* vm){
    CieModule* module;
    CieValue value;
    CHECK_STATUS(cie_vm_import(vm, "module_cases/syntax_error.cies", &module), CIE_STATUS_COMPILE_ERROR);
    CHECK(module == NULL);
    CHECK(errorContains(vm, "syntax_error.cies"));

    CHECK_STATUS(cie_vm_import(vm, "", &module), CIE_STATUS_INVALID_ARGUMENT);
    CHECK(module == NULL);
    CHECK_STATUS(cie_vm_import(vm, "not_a_module.cies", &module), CIE_STATUS_RUNTIME_ERROR);
    CHECK(module == NULL);
    CHECK_STATUS(cie_vm_import(vm, "module_cases/broken.cies", &module), CIE_STATUS_RUNTIME_ERROR);
    CHECK(module == NULL);
    CHECK(errorContains(vm, "Division by zero"));

    // A failed initializer must not become a cache hit.
    CHECK_STATUS(cie_vm_import(vm, "module_cases/broken.cies", &module), CIE_STATUS_RUNTIME_ERROR);
    CHECK(module == NULL);
    CHECK_STATUS(cie_vm_import(vm, "process_child_error.cies", &module), CIE_STATUS_RUNTIME_ERROR);
    CHECK(module == NULL);
    CHECK_STATUS(cie_vm_eval(vm, "import \"module_cases/broken.cies\";", NULL), CIE_STATUS_RUNTIME_ERROR);

    CieHandle* member;
    CHECK_STATUS(cie_vm_import(vm, "math_lib.cies", &module), CIE_STATUS_OK);
    CHECK_STATUS(cie_module_get_rooted(module, "missing", &member), CIE_STATUS_RUNTIME_ERROR);
    CHECK(member == NULL);
    CHECK(errorContains(vm, "missing"));
    CHECK_STATUS(cie_module_call(module, "PI", 0, NULL, NULL), CIE_STATUS_RUNTIME_ERROR);
    CHECK_STATUS(cie_module_get(NULL, "PI", &value), CIE_STATUS_INVALID_ARGUMENT);
    CHECK_STATUS(cie_module_get(module, "PI", NULL), CIE_STATUS_INVALID_ARGUMENT);
    CHECK_STATUS(cie_module_call_rooted(module, "add", 0, NULL, NULL), CIE_STATUS_INVALID_ARGUMENT);
    CHECK_STATUS(cie_module_get(module, "PI", &value), CIE_STATUS_OK);
    CHECK(cie_vm_last_error(vm) == NULL);
    return 0;
}

static int runTest(CieVM* vm){
    return testScript(vm) || testNative(vm) || testErrors(vm);
}

int main(void){
    return runWithVM(runTest);
}
