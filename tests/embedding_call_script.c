#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cieto.h>

static void hostAdd(CieCall* call, void* userData) {
    (void)userData;

    if(cie_call_arg_count(call) != 2){
        cie_call_error(call, "hostAdd() expects exactly two arguments.");
        return;
    }

    double left;
    double right;

    if(!cie_call_get_number(call, 0, &left) ||
       !cie_call_get_number(call, 1, &right)){
        cie_call_error(call, "hostAdd() expects two numbers.");
        return;
    }

    cie_call_return_number(call, left + right);
}

static void hostNaN(CieCall* call, void* userData) {
    cie_call_return_number(call, *(const double*)userData);
}

static int reportFailure(CieVM* vm, const char* operation,
                         CieStatus status) {
    const char* error = cie_vm_last_error(vm);

    fprintf(stderr, "%s failed: %s\n", operation,
            error != NULL ? error : cie_status_string(status));

    return 1;
}

static int runTest(CieVM* vm) {
    CieStatus status =
        cie_vm_register_native(vm, "hostAdd", hostAdd, NULL);

    if(status != CIE_STATUS_OK){
        return reportFailure(vm, "Registering hostAdd", status);
    }

    const char* source =
        "func add(a, b) {\n"
        "    return a + b;\n"
        "}\n"
        "\n"
        "func calculate(a, b) {\n"
        "    return hostAdd(a, b) * 2;\n"
        "}\n"
        "\n"
        "func echoString(value) {\n"
        "    return value;\n"
        "}\n"
        "\n"
        "func firstString(first, second) {\n"
        "    return first;\n"
        "}\n"
        "\n"
        "func returnList() {\n"
        "    return [1, 2, 3];\n"
        "}\n"
        "\n"
        "func failCall() {\n"
        "    return hostAdd(\"invalid\", 1);\n"
        "}\n"
        "\n"
        "var notCallable = 42;\n";

    status = cie_vm_eval(vm, source, "embedding_call_script.cies");

    if(status != CIE_STATUS_OK){
        return reportFailure(vm, "Loading Cieto functions", status);
    }

    CieValue addArgs[] = {
        cie_value_number(20),
        cie_value_number(22)
    };

    CieValue result;
    status = cie_vm_call(vm, "add", 2, addArgs, &result);

    if(status != CIE_STATUS_OK){
        return reportFailure(vm, "Calling add", status);
    }

    if(result.type != CIE_VALUE_NUMBER || result.as.number != 42.0){
        fprintf(stderr, "Expected add() to return 42.\n");
        return 1;
    }

    printf("Cieto add result: %.14g\n", result.as.number);

    CieValue calculateArgs[] = {
        cie_value_number(10),
        cie_value_number(11)
    };

    status = cie_vm_call(vm, "calculate", 2, calculateArgs, &result);

    if(status != CIE_STATUS_OK){
        return reportFailure(vm, "Calling calculate", status);
    }

    if(result.type != CIE_VALUE_NUMBER || result.as.number != 42.0){
        fprintf(stderr, "Expected calculate() to return 42.\n");
        return 1;
    }

    printf("C -> Cieto -> C result: %.14g\n", result.as.number);

    // This quiet NaN has the same bits as the VM's internal null tag.
    uint64_t bits = UINT64_C(0x7ffc000000000001);
    double number;
    memcpy(&number, &bits, sizeof(number));
    CieValue echoed;
    if(cie_vm_register_native(vm, "hostNaN", hostNaN, &number) != CIE_STATUS_OK ||
       cie_vm_call(vm, "echoString", CIE_ARGS(cie_num(number)), &echoed) != CIE_STATUS_OK ||
       cie_vm_call(vm, "hostNaN", 0, NULL, &result) != CIE_STATUS_OK ||
       echoed.type != CIE_VALUE_NUMBER || !isnan(echoed.as.number) ||
       result.type != CIE_VALUE_NUMBER || !isnan(result.as.number)){
        fprintf(stderr, "A NaN argument or native result changed type.\n");
        return 1;
    }

    const char stringBytes[] = {'C', 'i', 'e', '\0', 't', 'o'};
    CieValue stringArg = cie_value_string(stringBytes, sizeof(stringBytes));
    CieValue stringResult;
    status = cie_vm_call(vm, "echoString", 1, &stringArg, &stringResult);

    if(status != CIE_STATUS_OK){
        return reportFailure(vm, "Calling echoString", status);
    }

    if(stringResult.type != CIE_VALUE_STRING ||
       stringResult.as.string.length != sizeof(stringBytes) ||
       memcmp(stringResult.as.string.data, stringBytes, sizeof(stringBytes)) != 0){
        fprintf(stderr, "String argument or result did not preserve its bytes.\n");
        return 1;
    }

    status = cie_vm_eval(vm, "import \"gc\"; gc.collect();\n", "embedding_result_gc.cies");

    if(status != CIE_STATUS_OK ||
       memcmp(stringResult.as.string.data, stringBytes, sizeof(stringBytes)) != 0){
        fprintf(stderr, "Borrowed string result did not survive garbage collection.\n");
        return 1;
    }

    CieValue emptyString = cie_value_string(NULL, 0);
    status = cie_vm_call(vm, "echoString", 1, &emptyString, &stringResult);

    if(status != CIE_STATUS_OK ||
       stringResult.type != CIE_VALUE_STRING ||
       stringResult.as.string.length != 0){
        fprintf(stderr, "Empty string argument was not accepted.\n");
        return 1;
    }

    CieValue invalidString = cie_value_string(NULL, 1);
    status = cie_vm_call(vm, "echoString", 1, &invalidString, &result);

    if(status != CIE_STATUS_INVALID_ARGUMENT){
        fprintf(stderr, "Expected a null string argument to be rejected.\n");
        return 1;
    }

    status = cie_vm_call(vm, "returnList", 0, NULL, &result);

    if(status != CIE_STATUS_UNSUPPORTED_TYPE || result.type != CIE_VALUE_OTHER){
        fprintf(stderr, "Expected collection results to remain unsupported.\n");
        return 1;
    }

    const size_t largeLength = 6 * 1024 * 1024;
    char* firstLarge = malloc(largeLength);
    char* secondLarge = malloc(largeLength);

    if(firstLarge == NULL || secondLarge == NULL){
        free(firstLarge);
        free(secondLarge);
        fprintf(stderr, "Could not allocate GC rooting test strings.\n");
        return 1;
    }

    memset(firstLarge, 'a', largeLength);
    memset(secondLarge, 'b', largeLength);
    firstLarge[largeLength - 1] = 'x';

    CieValue largeArgs[] = {
        cie_value_string(firstLarge, largeLength),
        cie_value_string(secondLarge, largeLength)
    };
    CieValue largeResult = cie_value_null();
    status = cie_vm_call(vm, "firstString", 2, largeArgs, &largeResult);

    if(status != CIE_STATUS_OK ||
       largeResult.type != CIE_VALUE_STRING ||
       largeResult.as.string.length != largeLength ||
       memcmp(largeResult.as.string.data, firstLarge, largeLength) != 0){
        free(firstLarge);
        free(secondLarge);
        return reportFailure(vm, "Calling firstString under GC pressure", status);
    }

    free(firstLarge);
    free(secondLarge);

    status = cie_vm_call(vm, "missingFunction", 0, NULL, &result);

    if(status != CIE_STATUS_RUNTIME_ERROR){
        fprintf(stderr, "Expected missing function call to fail.\n");
        return 1;
    }

    const char* error = cie_vm_last_error(vm);

    if(error == NULL || strstr(error, "not defined") == NULL){
        fprintf(stderr, "Unexpected missing-function error: %s\n",
                error != NULL ? error : "<none>");
        return 1;
    }

    printf("Captured missing function error: %s\n", error);

    status = cie_vm_call(vm, "notCallable", 0, NULL, &result);

    if(status != CIE_STATUS_RUNTIME_ERROR){
        fprintf(stderr, "Expected non-callable global to fail.\n");
        return 1;
    }

    error = cie_vm_last_error(vm);

    if(error == NULL || strstr(error, "Can only call") == NULL){
        fprintf(stderr, "Unexpected non-callable error: %s\n",
                error != NULL ? error : "<none>");
        return 1;
    }

    printf("Captured non-callable error: %s\n", error);

    status = cie_vm_call(vm, "failCall", 0, NULL, &result);

    if(status != CIE_STATUS_RUNTIME_ERROR){
        fprintf(stderr, "Expected failCall() to produce a runtime error.\n");
        return 1;
    }

    error = cie_vm_last_error(vm);

    if(error == NULL || strstr(error, "expects two numbers") == NULL){
        fprintf(stderr, "Unexpected nested callback error: %s\n",
                error != NULL ? error : "<none>");
        return 1;
    }

    printf("Captured nested callback error: %s\n", error);

    /*
     * Verify that the VM remains usable after a failed host-triggered call.
    */
    status = cie_vm_call(vm, "add", 2, addArgs, &result);

    if(status != CIE_STATUS_OK){
        return reportFailure(vm, "Calling add after recovery", status);
    }

    if(result.type != CIE_VALUE_NUMBER || result.as.number != 42.0){
        fprintf(stderr, "Expected recovered add() to return 42.\n");
        return 1;
    }

    printf("VM recovered after failed call: %.14g\n", result.as.number);

    status = cie_vm_eval(
        vm,
        "import \"cieto_missing_module_63d8c5f1.cies\";\n",
        "missing_import.cies"
    );
    error = cie_vm_last_error(vm);

    if(status != CIE_STATUS_RUNTIME_ERROR || error == NULL ||
       strstr(error, "cieto_missing_module_63d8c5f1.cies") == NULL){
        fprintf(stderr, "Unexpected missing-module result: %s\n",
                error != NULL ? error : cie_status_string(status));
        return 1;
    }

    enum { TOO_MANY_ARGS = 20000 };
    CieValue* manyArgs = malloc(sizeof(*manyArgs) * TOO_MANY_ARGS);
    if(manyArgs == NULL){
        fprintf(stderr, "Could not allocate stack-overflow test arguments.\n");
        return 1;
    }

    for(int i = 0; i < TOO_MANY_ARGS; i++){
        manyArgs[i] = cie_value_null();
    }

    status = cie_vm_call(vm, "add", TOO_MANY_ARGS, manyArgs, &result);
    free(manyArgs);
    error = cie_vm_last_error(vm);

    if(status != CIE_STATUS_RUNTIME_ERROR || error == NULL ||
       strstr(error, "Stack overflow") == NULL){
        fprintf(stderr, "Unexpected stack-overflow result: %s\n",
                error != NULL ? error : cie_status_string(status));
        return 1;
    }

    status = cie_vm_call(vm, "add", 2, addArgs, &result);
    if(status != CIE_STATUS_OK || result.type != CIE_VALUE_NUMBER ||
       result.as.number != 42.0){
        return reportFailure(vm, "Calling add after VM recovery", status);
    }

    const struct {
        const char* source;
        const char* expectedError;
    } iteratorErrors[] = {
        {"iter();\n", "iter expects exactly one argument"},
        {"var advanceIt = iter([1]); advanceIt.advance(1);\n", "iterator.advance expects no arguments"},
        {"var currentIt = iter([1]); currentIt.current();\n", "iterator.current is unavailable"},
    };

    for(size_t i = 0; i < sizeof(iteratorErrors) / sizeof(iteratorErrors[0]); i++){
        status = cie_vm_eval(vm, iteratorErrors[i].source, "iterator_error.cies");
        error = cie_vm_last_error(vm);

        if(status != CIE_STATUS_RUNTIME_ERROR || error == NULL ||
           strstr(error, iteratorErrors[i].expectedError) == NULL){
            fprintf(stderr, "Unexpected iterator API result: %s\n",
                    error != NULL ? error : cie_status_string(status));
            return 1;
        }
    }

    return 0;
}

int main(void) {
    CieVM* vm = cie_vm_create();

    if(vm == NULL){
        fprintf(stderr, "Could not create Cieto VM.\n");
        return 1;
    }

    int exitCode = runTest(vm);
    cie_vm_destroy(vm);
    return exitCode;
}
