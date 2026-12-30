#include <math.h>

#include "embedding_test.h"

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
    CHECK_STATUS(cie_vm_eval(vm, source, "<collections>"), CIE_STATUS_OK);
    CHECK_STATUS(cie_vm_call_rooted(vm, "report", CIE_ARGS(cie_str("a")), &report), CIE_STATUS_OK);

    int count;
    CieValue value;
    CHECK_STATUS(cie_size(report, &count), CIE_STATUS_OK);
    CHECK(count == 5);
    CHECK_STATUS(cie_get(report, CIE_ARGS(cie_str("checks"), cie_num(-1), cie_str("code")), &value), CIE_STATUS_OK);
    CHECK(value.type == CIE_VALUE_NUMBER && value.as.number == 127);
    CHECK_STATUS(cie_get(report, CIE_ARGS(cie_str("checks")), &value), CIE_STATUS_UNSUPPORTED_TYPE);

    // Concatenation produces a non-interned key with an embedded null.
    CHECK_STATUS(cie_get(report, CIE_ARGS(cie_strn("a\0b!", 3)), &value), CIE_STATUS_OK);
    CHECK(value.type == CIE_VALUE_NUMBER && value.as.number == 23);
    CHECK_STATUS(cie_get(report, CIE_ARGS(cie_bool(true)), &value), CIE_STATUS_OK);
    CHECK(value.type == CIE_VALUE_NUMBER && value.as.number == 1);
    CHECK_STATUS(cie_get(report, CIE_ARGS(cie_num(1)), &value), CIE_STATUS_OK);
    CHECK(value.type == CIE_VALUE_BOOL);
    CHECK(!value.as.boolean);

    CieHandle* missing = report;
    CHECK_STATUS(cie_get_rooted(report, CIE_ARGS(cie_str("a")), &missing), CIE_STATUS_NOT_FOUND);
    CHECK(missing == NULL);
    CHECK_STATUS(cie_get(report, CIE_ARGS(cie_null()), &value), CIE_STATUS_OK);
    CHECK(value.type == CIE_VALUE_NULL);
    CHECK(cie_vm_last_error(vm) == NULL);

    CHECK_STATUS(cie_get(report, 0, NULL, &value), CIE_STATUS_INVALID_ARGUMENT);
    CHECK_STATUS(cie_get(report, CIE_ARGS(cie_ref(report)), &value), CIE_STATUS_INVALID_ARGUMENT);
    CHECK_STATUS(cie_get(report, CIE_ARGS(cie_num(0x1p63)), &value), CIE_STATUS_INVALID_ARGUMENT);
    CHECK_STATUS(cie_get(report, CIE_ARGS(cie_null()), NULL), CIE_STATUS_INVALID_ARGUMENT);

    CieHandle* checks;
    CHECK_STATUS(cie_vm_eval(vm, "gc.threshold(0);", "<threshold>"), CIE_STATUS_OK);
    CHECK_STATUS(cie_get_rooted(report, CIE_ARGS(cie_str("checks")), &checks), CIE_STATUS_OK);
    cie_handle_release(report);
    CHECK_STATUS(cie_vm_eval(vm, "gc.collect();", "<collect>"), CIE_STATUS_OK);
    CHECK_STATUS(cie_size(checks, &count), CIE_STATUS_OK);
    CHECK(count == 2);
    CHECK_STATUS(cie_get(checks, CIE_ARGS(cie_num(-2)), &value), CIE_STATUS_OK);
    CHECK(value.type == CIE_VALUE_NULL);

    CHECK_STATUS(cie_get(checks, CIE_ARGS(cie_num(-3)), &value), CIE_STATUS_NOT_FOUND);
    CHECK_STATUS(cie_get(checks, CIE_ARGS(cie_num(0.5)), &value), CIE_STATUS_INVALID_ARGUMENT);
    CHECK_STATUS(cie_get(checks, CIE_ARGS(cie_num(INFINITY)), &value), CIE_STATUS_INVALID_ARGUMENT);
    CHECK_STATUS(cie_get(checks, CIE_ARGS(cie_num(0), cie_str("code")), &value), CIE_STATUS_UNSUPPORTED_TYPE);

    CieHandle* scalar;
    CHECK_STATUS(cie_get_rooted(checks, CIE_ARGS(cie_num(0)), &scalar), CIE_STATUS_OK);
    CHECK_STATUS(cie_size(scalar, &count), CIE_STATUS_UNSUPPORTED_TYPE);
    CHECK_STATUS(cie_get(scalar, CIE_ARGS(cie_num(0)), &value), CIE_STATUS_UNSUPPORTED_TYPE);
    cie_handle_release(scalar);

    CHECK_STATUS(cie_get(checks, CIE_ARGS(cie_num(1), cie_str("text")), &value), CIE_STATUS_OK);
    CHECK(value.type == CIE_VALUE_STRING && value.as.string.length == 3);
    cie_handle_release(checks);
    CHECK_STATUS(cie_vm_eval(vm, "gc.collect();", "<collect>"), CIE_STATUS_OK);
    CHECK(memcmp(value.as.string.data, "a\0z", 3) == 0);
    return 0;
}

int main(void){
    return runWithVM(testCollections);
}
