#include "embedding_test.h"

typedef struct Buffer{
    char data[1024];
    size_t length;
    CieVM* vm;
    CieStatus reentry;
}Buffer;

static void bufferWrite(const char* text, size_t length, void* userData){
    Buffer* buffer = (Buffer*)userData;

    if(buffer->vm && buffer->length == 0){
        buffer->reentry = cie_vm_eval(buffer->vm, "1;", "<callback>");
    }
    if(buffer->length + length >= sizeof(buffer->data)){
        length = sizeof(buffer->data) - buffer->length - 1;
    }

    memcpy(buffer->data + buffer->length, text, length);
    buffer->length += length;
    buffer->data[buffer->length] = '\0';
}

static CieStatus runSequence(CieVM* vm){
    CIE_TRY(cie_vm_eval(vm, "print(1);", NULL));
    CIE_TRY(cie_vm_call(vm, "missing", 0, NULL, NULL));
    return cie_vm_eval(vm, "print(2);", NULL);
}

static int runTest(CieVM* vm){
    Buffer out = {0};
    Buffer err = {.vm = vm};

    cie_vm_set_output(vm, bufferWrite, &out);
    cie_vm_set_error_output(vm, bufferWrite, &err);

    CieStatus status = cie_vm_eval(vm,
        "var output = print;\n"
        "output(\"hello\");\n"
        "print(42);\n"
        "print([1, true, null]);\n",
        "<output_test>"
    );
    CHECK_STATUS(status, CIE_STATUS_OK);
    CHECK(strcmp(out.data, "hello\n42\n[1, true, null]\n") == 0);

    status = cie_vm_eval(vm,
        "func divide(n) {\n"
        "    return 1 / n;\n"
        "}\n"
        "func outer() { return divide(0); }\n"
        "outer();\n",
        "nested.cies"
    );
    CHECK_STATUS(status, CIE_STATUS_RUNTIME_ERROR);
    CHECK_STATUS(err.reentry, CIE_STATUS_RUNTIME_ERROR);
    CHECK(errorContains(vm, "Division by zero"));
    CHECK(!errorContains(vm, "nested.cies"));
    CHECK(strstr(err.data, "Division by zero\n"
                           "  at nested.cies:2 in divide\n"
                           "  at nested.cies:4 in outer\n"
                           "  at nested.cies:5\n"));
    size_t emitted = err.length;
    cie_vm_report_error(vm, status);
    CHECK(err.length == emitted);

    err.length = 0;
    err.data[0] = '\0';
    status = cie_vm_eval(vm, "var value = ;\n", "<compile_error>");
    CHECK_STATUS(status, CIE_STATUS_COMPILE_ERROR);
    CHECK(strstr(err.data, "<compile_error>, line 1:13"));
    CHECK(errorContains(vm, "Expect expression"));
    emitted = err.length;
    cie_vm_report_error(vm, status);
    CHECK(err.length == emitted);

    out.length = err.length = 0;
    status = runSequence(vm);
    CHECK_STATUS(status, CIE_STATUS_RUNTIME_ERROR);
    CHECK(strcmp(out.data, "1\n") == 0);
    CHECK(err.length == 0);
    cie_vm_report_error(vm, status);
    cie_vm_report_error(vm, status);
    CHECK_STATUS(err.reentry, CIE_STATUS_RUNTIME_ERROR);
    CHECK(errorContains(vm, "missing"));
    CHECK(strcmp(err.data, "Global function 'missing' is not defined.\n") == 0);

    err.length = 0;
    status = cie_vm_eval(vm, NULL, NULL);
    cie_vm_report_error(vm, status);
    CHECK_STATUS(status, CIE_STATUS_INVALID_ARGUMENT);
    CHECK(err.length > 0);
    CHECK(strstr(err.data, "missing") == NULL);

    emitted = err.length;
    status = cie_vm_eval(vm, "print(3);", NULL);
    cie_vm_report_error(vm, status);
    CHECK_STATUS(status, CIE_STATUS_OK);
    CHECK(err.length == emitted);
    CHECK(cie_vm_last_error(vm) == NULL);
    CHECK(strcmp(out.data, "1\n3\n") == 0);

    err.length = 0;
    err.reentry = CIE_STATUS_OK;
    status = cie_vm_eval(vm, "import \"io\"; io.eprint([1, true]); io.stdin.close();", NULL);
    CHECK_STATUS(status, CIE_STATUS_OK);
    CHECK_STATUS(err.reentry, CIE_STATUS_RUNTIME_ERROR);
    CHECK(strcmp(err.data, "[1, true]\n") == 0);
    CHECK(strcmp(out.data, "1\n3\n") == 0);
    CHECK(cie_vm_last_error(vm) == NULL);
    return 0;
}

int main(void){
    return runWithVM(runTest);
}
