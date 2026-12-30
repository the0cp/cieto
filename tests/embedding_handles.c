#include "embedding_test.h"

static void tryReentry(CieCall* call, void* userData){
    CieVM* vm = userData;
    CieStatus nested = cie_vm_call(vm, "collect", 0, NULL, NULL);
    CieStatus eval = cie_vm_eval(vm, "1 + 1;", "<nested>");
    CieStatus registration = cie_vm_register_native(vm, "nested", tryReentry, vm);
    CieModule* module;
    CieStatus importStatus = cie_vm_import(vm, "gc", &module);
    cie_call_return_bool(call, nested == CIE_STATUS_RUNTIME_ERROR &&
        eval == CIE_STATUS_RUNTIME_ERROR && registration == CIE_STATUS_RUNTIME_ERROR &&
        importStatus == CIE_STATUS_RUNTIME_ERROR && module == NULL);
}

static int testHandles(CieVM* vm, CieVM* other, const char* child){
    const char* source =
        "import \"gc\";\n"
        "import \"process\";\n"
        "func collect(){ gc.collect(); }\n"
        "func identity(x){ return x; }\n"
        "func pipeline(tool){\n"
        "    var r = process.pipeline([[tool, \"echo\"], [tool, \"echo\"]],\n"
        "        {stdin = \"a\\0b\", timeout = 5});\n"
        "    gc.threshold(0);\n"
        "    return r;\n"
        "}\n"
        "class Box { Value = 0; }\n"
        "func counter(n){ return func(step){\n"
        "    n += step; var box = Box(); box.Value = n; return box;\n"
        "}; }\n"
        "func readBox(box){ return box.Value; }\n"
        "var saved = null;\n"
        "func capture(){ var n = 42; saved = func(unused){ return n; }; 1(); }\n"
        "func takeSaved(){ var f = saved; saved = null; return f; }\n";

    CHECK_STATUS(cie_vm_eval(vm, source, "<handles>"), CIE_STATUS_OK);
    CHECK_STATUS(cie_vm_eval(other, "func second(a, b){ return b; }", "<other>"), CIE_STATUS_OK);

    CieHandle* report;
    CHECK_STATUS(cie_vm_call_rooted(vm, "pipeline", CIE_ARGS(cie_str(child)), &report), CIE_STATUS_OK);

    CieValue arg = cie_ref(report);
    CieHandle* stages;
    CieHandle* output;
    CHECK_STATUS(cie_get_rooted(report, CIE_ARGS(cie_str("stages")), &stages), CIE_STATUS_OK);
    CHECK_STATUS(cie_get_rooted(report, CIE_ARGS(cie_str("stdout")), &output), CIE_STATUS_OK);

    CieHandle* failed = report;
    CieValue args[] = {cie_value_string("first", 5), arg};
    CHECK_STATUS(cie_vm_call_rooted(other, "second", 2, args, &failed), CIE_STATUS_INVALID_ARGUMENT);
    CHECK(failed == NULL);
    CHECK_STATUS(cie_vm_call(other, "second", 2, args, NULL), CIE_STATUS_INVALID_ARGUMENT);
    args[1] = cie_ref(NULL);
    CHECK_STATUS(cie_vm_call(other, "second", 2, args, NULL), CIE_STATUS_INVALID_ARGUMENT);
    args[1] = cie_value_null();
    CHECK_STATUS(cie_vm_call(other, "second", 2, args, NULL), CIE_STATUS_OK);

    CHECK_STATUS(cie_handle_call(report, 0, NULL, NULL), CIE_STATUS_RUNTIME_ERROR);
    CHECK_STATUS(cie_handle_call(NULL, 0, NULL, NULL), CIE_STATUS_INVALID_ARGUMENT);
    CHECK_STATUS(cie_vm_call_rooted(vm, "collect", 0, NULL, NULL), CIE_STATUS_INVALID_ARGUMENT);

    cie_handle_release(report);
    int count;
    CieValue result;
    CHECK_STATUS(cie_vm_call(vm, "collect", 0, NULL, NULL), CIE_STATUS_OK);
    CHECK_STATUS(cie_size(stages, &count), CIE_STATUS_OK);
    CHECK(count == 2);
    CHECK_STATUS(cie_get(stages, CIE_ARGS(cie_num(-1), cie_str("code")), &result), CIE_STATUS_OK);
    CHECK(result.type == CIE_VALUE_NUMBER && result.as.number == 0);

    arg = cie_value_number(40);
    CieHandle* counter;
    CHECK_STATUS(cie_vm_call_rooted(vm, "counter", 1, &arg, &counter), CIE_STATUS_OK);
    arg = cie_ref(output);
    CHECK_STATUS(cie_vm_call(vm, "identity", 1, &arg, &result), CIE_STATUS_OK);
    CHECK(result.type == CIE_VALUE_STRING && result.as.string.length == 3);
    cie_handle_release(output);  // Middle of the root list.
    CHECK_STATUS(cie_vm_eval(vm, "gc.collect();", "<collect>"), CIE_STATUS_OK);
    CHECK(memcmp(result.as.string.data, "a\0b", 3) == 0);

    CieValue step = cie_value_number(1);
    failed = counter;
    CHECK_STATUS(cie_handle_call_rooted(counter, 0, NULL, &failed), CIE_STATUS_RUNTIME_ERROR);
    CHECK(failed == NULL);
    for(int i = 1; i <= 2; i++){
        CieHandle* box;
        CHECK_STATUS(cie_handle_call_rooted(counter, 1, &step, &box), CIE_STATUS_OK);
        arg = cie_ref(box);
        CHECK_STATUS(cie_vm_call(vm, "collect", 0, NULL, NULL), CIE_STATUS_OK);
        CHECK_STATUS(cie_vm_call(vm, "readBox", 1, &arg, &result), CIE_STATUS_OK);
        CHECK(result.type == CIE_VALUE_NUMBER && result.as.number == 40 + i);
        cie_handle_release(box);
    }
    cie_handle_release(counter);
    cie_handle_release(NULL);

    // The captured local and the following argument use the same stack slot.
    arg = cie_value_number(7);
    CieHandle* saved;
    CHECK_STATUS(cie_vm_call(vm, "capture", 0, NULL, NULL), CIE_STATUS_RUNTIME_ERROR);
    CHECK_STATUS(cie_vm_call_rooted(vm, "takeSaved", 0, NULL, &saved), CIE_STATUS_OK);
    CHECK_STATUS(cie_vm_call(vm, "collect", 0, NULL, NULL), CIE_STATUS_OK);
    CHECK_STATUS(cie_handle_call(saved, 1, &arg, &result), CIE_STATUS_OK);
    CHECK(result.type == CIE_VALUE_NUMBER && result.as.number == 42);
    cie_handle_release(saved);

    CHECK_STATUS(cie_vm_register_native(vm, "tryReentry", tryReentry, vm), CIE_STATUS_OK);
    CHECK_STATUS(cie_vm_call(vm, "tryReentry", 0, NULL, &result), CIE_STATUS_OK);
    CHECK(result.type == CIE_VALUE_BOOL && result.as.boolean);
    CHECK(cie_vm_last_error(vm) == NULL);

    // Leave stages live so the sanitizer suite also checks VM teardown.
    return 0;
}

int main(int argc, char** argv){
    if(argc != 2) return 1;
    CieVM* vm = cie_vm_create();
    CieVM* other = cie_vm_create();
    int failed = !vm || !other || testHandles(vm, other, argv[1]);
    if(failed && cie_vm_last_error(vm)){
        fprintf(stderr, "%s\n", cie_vm_last_error(vm));
    }
    cie_vm_destroy(other);
    cie_vm_destroy(vm);
    return failed;
}
