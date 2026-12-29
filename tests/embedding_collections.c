#include <math.h>
#include <stdio.h>
#include <string.h>

#include <cieto.h>

static int testCollections(CieVM* vm){
    const char* source =
        "import \"gc\";\n"
        "func report(prefix){\n"
        "    var checks = [null, {code = 127, text = prefix + \"\\0z\"}];\n"
        "    var data = {checks = checks, true: 1, 1: false, null: null};\n"
        "    data[prefix + \"\\0b\"] = 23;\n"
        "    return data;\n"
        "}\n";

    CieHandle* report;
    if(cie_vm_eval(vm, source, "<collections>") != CIE_STATUS_OK ||
       cie_vm_call_rooted(vm, "report", CIE_ARGS(cie_str("a")), &report) != CIE_STATUS_OK){
        return 1;
    }

    int count;
    CieValue value;
    if(cie_size(report, &count) != CIE_STATUS_OK || count != 5 ||
       cie_get(report, CIE_ARGS(cie_str("checks"), cie_num(-1), cie_str("code")), &value)
           != CIE_STATUS_OK || value.type != CIE_VALUE_NUMBER || value.as.number != 127 ||
       cie_get(report, CIE_ARGS(cie_str("checks")), &value) != CIE_STATUS_UNSUPPORTED_TYPE){
        fprintf(stderr, "Expected a nested scalar and a list that requires a handle.\n");
        return 1;
    }

    // Concatenation produces a non-interned key with an embedded null.
    if(cie_get(report, CIE_ARGS(cie_strn("a\0b!", 3)), &value) != CIE_STATUS_OK ||
       value.type != CIE_VALUE_NUMBER || value.as.number != 23 ||
       cie_get(report, CIE_ARGS(cie_bool(true)), &value) != CIE_STATUS_OK ||
       value.type != CIE_VALUE_NUMBER || value.as.number != 1 ||
       cie_get(report, CIE_ARGS(cie_num(1)), &value) != CIE_STATUS_OK ||
       value.type != CIE_VALUE_BOOL || value.as.boolean){
        fprintf(stderr, "Map lookup lost key bytes or mixed up booleans and numbers.\n");
        return 1;
    }

    CieHandle* missing = report;
    if(cie_get_rooted(report, CIE_ARGS(cie_str("a")), &missing) != CIE_STATUS_NOT_FOUND ||
       missing != NULL || cie_get(report, CIE_ARGS(cie_null()), &value) != CIE_STATUS_OK ||
       value.type != CIE_VALUE_NULL || cie_vm_last_error(vm) != NULL){
        fprintf(stderr, "A stored null must remain readable after a missing key.\n");
        return 1;
    }

    if(cie_get(report, 0, NULL, &value) != CIE_STATUS_INVALID_ARGUMENT ||
       cie_get(report, CIE_ARGS(cie_ref(report)), &value) != CIE_STATUS_INVALID_ARGUMENT ||
       cie_get(report, CIE_ARGS(cie_num(0x1p63)), &value) != CIE_STATUS_INVALID_ARGUMENT ||
       cie_get(report, CIE_ARGS(cie_null()), NULL) != CIE_STATUS_INVALID_ARGUMENT){
        fprintf(stderr, "Invalid path, key or output accepted.\n");
        return 1;
    }

    CieHandle* checks;
    if(cie_vm_eval(vm, "gc.threshold(0);", "<threshold>") != CIE_STATUS_OK ||
       cie_get_rooted(report, CIE_ARGS(cie_str("checks")), &checks) != CIE_STATUS_OK){
        return 1;
    }
    cie_handle_release(report);
    if(cie_vm_eval(vm, "gc.collect();", "<collect>") != CIE_STATUS_OK ||
       cie_size(checks, &count) != CIE_STATUS_OK || count != 2 ||
       cie_get(checks, CIE_ARGS(cie_num(-2)), &value) != CIE_STATUS_OK ||
       value.type != CIE_VALUE_NULL){
        fprintf(stderr, "Lost the retained list or its first element after releasing the map.\n");
        return 1;
    }

    if(cie_get(checks, CIE_ARGS(cie_num(-3)), &value) != CIE_STATUS_NOT_FOUND ||
       cie_get(checks, CIE_ARGS(cie_num(0.5)), &value) != CIE_STATUS_INVALID_ARGUMENT ||
       cie_get(checks, CIE_ARGS(cie_num(INFINITY)), &value) != CIE_STATUS_INVALID_ARGUMENT ||
       cie_get(checks, CIE_ARGS(cie_num(0), cie_str("code")), &value) != CIE_STATUS_UNSUPPORTED_TYPE){
        fprintf(stderr, "Expected distinct invalid index, missing element and scalar traversal errors.\n");
        return 1;
    }

    CieHandle* scalar;
    if(cie_get_rooted(checks, CIE_ARGS(cie_num(0)), &scalar) != CIE_STATUS_OK ||
       cie_size(scalar, &count) != CIE_STATUS_UNSUPPORTED_TYPE ||
       cie_get(scalar, CIE_ARGS(cie_num(0)), &value) != CIE_STATUS_UNSUPPORTED_TYPE){
        fprintf(stderr, "A rooted null should not act as a collection.\n");
        return 1;
    }
    cie_handle_release(scalar);

    if(cie_get(checks, CIE_ARGS(cie_num(1), cie_str("text")), &value) != CIE_STATUS_OK ||
       value.type != CIE_VALUE_STRING || value.as.string.length != 3){
        return 1;
    }
    cie_handle_release(checks);
    if(cie_vm_eval(vm, "gc.collect();", "<collect>") != CIE_STATUS_OK ||
       memcmp(value.as.string.data, "a\0z", 3) != 0){
        fprintf(stderr, "A borrowed string did not survive release and GC.\n");
        return 1;
    }
    return 0;
}

int main(void){
    CieVM* vm = cie_vm_create();
    if(vm == NULL) return 1;
    int failed = testCollections(vm);
    if(failed && cie_vm_last_error(vm)) fprintf(stderr, "%s\n", cie_vm_last_error(vm));
    cie_vm_destroy(vm);
    return failed;
}
