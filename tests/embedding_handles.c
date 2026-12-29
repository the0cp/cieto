#include <stdio.h>
#include <string.h>

#include <cieto.h>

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

    if(cie_vm_eval(vm, source, "<handles>") != CIE_STATUS_OK ||
       cie_vm_eval(other, "func second(a, b){ return b; }", "<other>") != CIE_STATUS_OK){
        return 1;
    }

    CieHandle* report;
    if(cie_vm_call_rooted(vm, "pipeline", CIE_ARGS(cie_str(child)), &report) != CIE_STATUS_OK){
        return 1;
    }

    CieValue arg = cie_ref(report);
    CieHandle* stages;
    CieHandle* output;
    if(cie_get_rooted(report, CIE_ARGS(cie_str("stages")), &stages) != CIE_STATUS_OK ||
       cie_get_rooted(report, CIE_ARGS(cie_str("stdout")), &output) != CIE_STATUS_OK){
        return 1;
    }

    CieHandle* failed = report;
    CieValue args[] = {cie_value_string("first", 5), arg};
    if(cie_vm_call_rooted(other, "second", 2, args, &failed) != CIE_STATUS_INVALID_ARGUMENT ||
       failed != NULL || cie_vm_call(other, "second", 2, args, NULL) != CIE_STATUS_INVALID_ARGUMENT){
        fprintf(stderr, "A handle crossed VM boundaries.\n");
        return 1;
    }
    args[1] = cie_ref(NULL);
    if(cie_vm_call(other, "second", 2, args, NULL) != CIE_STATUS_INVALID_ARGUMENT){
        fprintf(stderr, "A null handle was accepted.\n");
        return 1;
    }
    args[1] = cie_value_null();
    if(cie_vm_call(other, "second", 2, args, NULL) != CIE_STATUS_OK){
        fprintf(stderr, "Invalid arguments left values on the stack.\n");
        return 1;
    }

    if(cie_handle_call(report, 0, NULL, NULL) != CIE_STATUS_RUNTIME_ERROR ||
       cie_handle_call(NULL, 0, NULL, NULL) != CIE_STATUS_INVALID_ARGUMENT ||
       cie_vm_call_rooted(vm, "collect", 0, NULL, NULL) != CIE_STATUS_INVALID_ARGUMENT){
        fprintf(stderr, "Unexpected invalid call status.\n");
        return 1;
    }

    cie_handle_release(report);
    int count;
    CieValue result;
    if(cie_vm_call(vm, "collect", 0, NULL, NULL) != CIE_STATUS_OK ||
       cie_size(stages, &count) != CIE_STATUS_OK || count != 2 ||
       cie_get(stages, CIE_ARGS(cie_num(-1), cie_str("code")), &result) != CIE_STATUS_OK ||
       result.type != CIE_VALUE_NUMBER || result.as.number != 0){
        fprintf(stderr, "Lost the pipeline stage list after releasing its parent.\n");
        return 1;
    }

    arg = cie_value_number(40);
    CieHandle* counter;
    if(cie_vm_call_rooted(vm, "counter", 1, &arg, &counter) != CIE_STATUS_OK){
        return 1;
    }
    arg = cie_ref(output);
    if(cie_vm_call(vm, "identity", 1, &arg, &result) != CIE_STATUS_OK ||
       result.type != CIE_VALUE_STRING || result.as.string.length != 3){
        fprintf(stderr, "Lost the binary pipeline output.\n");
        return 1;
    }
    cie_handle_release(output);  // Middle of the root list.
    if(cie_vm_eval(vm, "gc.collect();", "<collect>") != CIE_STATUS_OK ||
       memcmp(result.as.string.data, "a\0b", 3) != 0){
        fprintf(stderr, "Releasing a handle invalidated a borrowed string.\n");
        return 1;
    }

    CieValue step = cie_value_number(1);
    failed = counter;
    if(cie_handle_call_rooted(counter, 0, NULL, &failed) != CIE_STATUS_RUNTIME_ERROR || failed != NULL){
        fprintf(stderr, "Expected a failed call to return no handle.\n");
        return 1;
    }
    for(int i = 1; i <= 2; i++){
        CieHandle* box;
        if(cie_handle_call_rooted(counter, 1, &step, &box) != CIE_STATUS_OK){
            return 1;
        }
        arg = cie_ref(box);
        if(cie_vm_call(vm, "collect", 0, NULL, NULL) != CIE_STATUS_OK ||
           cie_vm_call(vm, "readBox", 1, &arg, &result) != CIE_STATUS_OK ||
           result.type != CIE_VALUE_NUMBER || result.as.number != 40 + i){
            fprintf(stderr, "Closure state or its instance result was lost.\n");
            return 1;
        }
        cie_handle_release(box);
    }
    cie_handle_release(counter);
    cie_handle_release(NULL);

    // The captured local and the following argument use the same stack slot.
    arg = cie_value_number(7);
    CieHandle* saved;
    if(cie_vm_call(vm, "capture", 0, NULL, NULL) != CIE_STATUS_RUNTIME_ERROR ||
       cie_vm_call_rooted(vm, "takeSaved", 0, NULL, &saved) != CIE_STATUS_OK ||
       cie_vm_call(vm, "collect", 0, NULL, NULL) != CIE_STATUS_OK ||
       cie_handle_call(saved, 1, &arg, &result) != CIE_STATUS_OK ||
       result.type != CIE_VALUE_NUMBER || result.as.number != 42){
        fprintf(stderr, "An escaping closure read a reused stack slot after an error.\n");
        return 1;
    }
    cie_handle_release(saved);

    if(cie_vm_register_native(vm, "tryReentry", tryReentry, vm) != CIE_STATUS_OK ||
       cie_vm_call(vm, "tryReentry", 0, NULL, &result) != CIE_STATUS_OK ||
       result.type != CIE_VALUE_BOOL || !result.as.boolean || cie_vm_last_error(vm) != NULL){
        fprintf(stderr, "Reentered a VM from a direct native call.\n");
        return 1;
    }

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
