#include "embedding_test.h"

typedef struct{
    int calls;
    double value;
}Record;

static void hostRecord(CieCall* call, void* userData){
    Record* record = userData;
    if(cie_call_arg_count(call) != 1){
        cie_call_error(call, "hostRecord() expects exactly one argument.");
        return;
    }
    if(!cie_call_get_number(call, 0, &record->value)){
        cie_call_error(call, "hostRecord() expects a number.");
        return;
    }
    record->calls++;
    cie_call_return_bool(call, true);
}

static int runTest(CieVM* vm){
    int addCalls = 0;
    Record record = {0};
    CHECK_STATUS(cie_vm_register_native(vm, "hostAdd", hostAdd, &addCalls), CIE_STATUS_OK);
    CHECK_STATUS(cie_vm_register_native(vm, "hostRecord", hostRecord, &record), CIE_STATUS_OK);

    const char* source =
        "var result = hostAdd(20, 22);\n"
        "hostRecord(result);\n";
    CHECK_STATUS(cie_vm_eval(vm, source, "embedding_native_function.cies"), CIE_STATUS_OK);
    CHECK(addCalls == 1);
    CHECK(record.calls == 1);
    CHECK(record.value == 42);

    CHECK_STATUS(cie_vm_eval(vm, "hostAdd(\"invalid\", 1);\n", "embedding_native_error.cies"),
                 CIE_STATUS_RUNTIME_ERROR);
    CHECK(errorContains(vm, "expects two numbers"));

    const char* nested =
        "var nestedResult = hostAdd(10, 5);\n"
        "hostRecord(hostAdd(nestedResult, 27));\n";
    CHECK_STATUS(cie_vm_eval(vm, nested, "embedding_nested_native_function.cies"), CIE_STATUS_OK);
    CHECK(addCalls == 3);
    CHECK(record.calls == 2);
    CHECK(record.value == 42);
    return 0;
}

int main(void){
    return runWithVM(runTest);
}
