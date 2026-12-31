#include <math.h>
#include <stdint.h>
#include <stdlib.h>

#include "embedding_test.h"

static void hostNaN(CieCall* call, void* userData){
    cie_call_return_number(call, *(const double*)userData);
}

static int runTest(CieVM* vm){
    CHECK_STATUS(cie_vm_register_native(vm, "hostAdd", hostAdd, NULL), CIE_STATUS_OK);
    const char* source =
        "func add(a, b){ return a + b; }\n"
        "func calculate(a, b){ return hostAdd(a, b) * 2; }\n"
        "func echoString(value){ return value; }\n"
        "func firstString(first, second){ return first; }\n"
        "func returnList(){ return [1, 2, 3]; }\n"
        "func failCall(){ return hostAdd(\"invalid\", 1); }\n"
        "var notCallable = 42;\n";
    CHECK_STATUS(cie_vm_eval(vm, source, "embedding_call_script.cies"), CIE_STATUS_OK);

    CieValue addArgs[] = {cie_value_number(20), cie_value_number(22)};
    CieValue result;
    CHECK_STATUS(cie_vm_call(vm, "add", 2, addArgs, &result), CIE_STATUS_OK);
    CHECK(result.type == CIE_VALUE_NUMBER && result.as.number == 42);
    CHECK_STATUS(cie_vm_call(vm, "calculate", CIE_ARGS(cie_num(10), cie_num(11)), &result), CIE_STATUS_OK);
    CHECK(result.type == CIE_VALUE_NUMBER && result.as.number == 42);

    // This quiet NaN has the same bits as the VM's internal null tag.
    uint64_t bits = UINT64_C(0x7ffc000000000001);
    double number;
    memcpy(&number, &bits, sizeof(number));
    CieValue echoed;
    CHECK_STATUS(cie_vm_register_native(vm, "hostNaN", hostNaN, &number), CIE_STATUS_OK);
    CHECK_STATUS(cie_vm_call(vm, "echoString", CIE_ARGS(cie_num(number)), &echoed), CIE_STATUS_OK);
    CHECK_STATUS(cie_vm_call(vm, "hostNaN", 0, NULL, &result), CIE_STATUS_OK);
    CHECK(echoed.type == CIE_VALUE_NUMBER && isnan(echoed.as.number));
    CHECK(result.type == CIE_VALUE_NUMBER && isnan(result.as.number));

    // Arithmetic quiets this signaling NaN, which used to turn the result into null.
    bits = UINT64_C(0x7ff4000000000001);
    memcpy(&number, &bits, sizeof(number));
    CHECK_STATUS(cie_vm_call(vm, "add", CIE_ARGS(cie_num(number), cie_num(1)), &result), CIE_STATUS_OK);
    CHECK(result.type == CIE_VALUE_NUMBER && isnan(result.as.number));

    const char stringBytes[] = {'C', 'i', 'e', '\0', 't', 'o'};
    CieValue stringArg = cie_value_string(stringBytes, sizeof(stringBytes));
    CieValue stringResult;
    CHECK_STATUS(cie_vm_call(vm, "echoString", 1, &stringArg, &stringResult), CIE_STATUS_OK);
    CHECK(stringResult.type == CIE_VALUE_STRING && stringResult.as.string.length == sizeof(stringBytes));
    CHECK(memcmp(stringResult.as.string.data, stringBytes, sizeof(stringBytes)) == 0);
    CHECK_STATUS(cie_vm_eval(vm, "import \"gc\"; gc.collect();\n", "embedding_result_gc.cies"), CIE_STATUS_OK);
    CHECK(memcmp(stringResult.as.string.data, stringBytes, sizeof(stringBytes)) == 0);

    CieValue emptyString = cie_value_string(NULL, 0);
    CHECK_STATUS(cie_vm_call(vm, "echoString", 1, &emptyString, &stringResult), CIE_STATUS_OK);
    CHECK(stringResult.type == CIE_VALUE_STRING && stringResult.as.string.length == 0);
    CieValue invalidString = cie_value_string(NULL, 1);
    CHECK_STATUS(cie_vm_call(vm, "echoString", 1, &invalidString, &result), CIE_STATUS_INVALID_ARGUMENT);
    CHECK_STATUS(cie_vm_call(vm, "returnList", 0, NULL, &result), CIE_STATUS_UNSUPPORTED_TYPE);
    CHECK(result.type == CIE_VALUE_OTHER);

    // Copying the second large argument can trigger GC while the first is on the VM stack.
    const size_t largeLength = 6 * 1024 * 1024;
    char* bytes = malloc(2 * largeLength);
    CHECK(bytes != NULL);
    memset(bytes, 'a', largeLength);
    memset(bytes + largeLength, 'b', largeLength);
    bytes[largeLength - 1] = 'x';
    CieValue largeArgs[] = {
        cie_value_string(bytes, largeLength),
        cie_value_string(bytes + largeLength, largeLength)
    };
    CieValue largeResult = cie_value_null();
    CieStatus status = cie_vm_call(vm, "firstString", 2, largeArgs, &largeResult);
    bool preserved = status == CIE_STATUS_OK && largeResult.type == CIE_VALUE_STRING &&
        largeResult.as.string.length == largeLength &&
        memcmp(largeResult.as.string.data, bytes, largeLength) == 0;
    free(bytes);
    CHECK_STATUS(status, CIE_STATUS_OK);
    CHECK(preserved);

    CHECK_STATUS(cie_vm_call(vm, "missingFunction", 0, NULL, &result), CIE_STATUS_RUNTIME_ERROR);
    CHECK(errorContains(vm, "not defined"));
    CHECK_STATUS(cie_vm_call(vm, "notCallable", 0, NULL, &result), CIE_STATUS_RUNTIME_ERROR);
    CHECK(errorContains(vm, "Can only call"));
    CHECK_STATUS(cie_vm_call(vm, "failCall", 0, NULL, &result), CIE_STATUS_RUNTIME_ERROR);
    CHECK(errorContains(vm, "expects two numbers"));
    CHECK_STATUS(cie_vm_call(vm, "add", 2, addArgs, &result), CIE_STATUS_OK);
    CHECK(result.type == CIE_VALUE_NUMBER && result.as.number == 42);

    CHECK_STATUS(cie_vm_eval(vm, "import \"cieto_missing_module_63d8c5f1.cies\";\n", "missing_import.cies"),
                 CIE_STATUS_RUNTIME_ERROR);
    CHECK(errorContains(vm, "cieto_missing_module_63d8c5f1.cies"));

    enum { TOO_MANY_ARGS = 20000 };
    CieValue* manyArgs = malloc(sizeof(*manyArgs) * TOO_MANY_ARGS);
    CHECK(manyArgs != NULL);
    for(int i = 0; i < TOO_MANY_ARGS; i++) manyArgs[i] = cie_value_null();
    status = cie_vm_call(vm, "add", TOO_MANY_ARGS, manyArgs, &result);
    free(manyArgs);
    CHECK_STATUS(status, CIE_STATUS_RUNTIME_ERROR);
    CHECK(errorContains(vm, "Stack overflow"));
    CHECK_STATUS(cie_vm_call(vm, "add", 2, addArgs, &result), CIE_STATUS_OK);
    CHECK(result.type == CIE_VALUE_NUMBER && result.as.number == 42);

    const struct {
        const char* source;
        const char* expectedError;
    } iteratorErrors[] = {
        {"iter();\n", "iter expects exactly one argument"},
        {"var advanceIt = iter([1]); advanceIt.advance(1);\n", "iterator.advance expects no arguments"},
        {"var currentIt = iter([1]); currentIt.current();\n", "iterator.current is unavailable"},
    };
    for(size_t i = 0; i < sizeof(iteratorErrors) / sizeof(iteratorErrors[0]); i++){
        CHECK_STATUS(cie_vm_eval(vm, iteratorErrors[i].source, "iterator_error.cies"), CIE_STATUS_RUNTIME_ERROR);
        CHECK(errorContains(vm, iteratorErrors[i].expectedError));
    }
    return 0;
}

int main(void){
    return runWithVM(runTest);
}
