#include <stdio.h>
#include <string.h>

#include <cieto.h>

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

    if(status != CIE_STATUS_OK){
        fprintf(stderr, "Unexpected eval failure: %s\n", cie_status_string(status));
        return 1;
    }

    if(strcmp(out.data, "hello\n42\n[1, true, null]\n") != 0){
        fprintf(stderr, "Unexpected captured output: [%s]\n", out.data);
        return 1;
    }

    status = cie_vm_eval(vm,
        "func divide(n) {\n"
        "    return 1 / n;\n"
        "}\n"
        "func outer() { return divide(0); }\n"
        "outer();\n",
        "nested.cies"
    );

    if(status != CIE_STATUS_RUNTIME_ERROR){
        fprintf(stderr, "Expected runtime error, got %s.\n", cie_status_string(status));
        return 1;
    }

    const char* summary = cie_vm_last_error(vm);
    if(err.reentry != CIE_STATUS_RUNTIME_ERROR ||
       !summary || !strstr(summary, "Division by zero") || strstr(summary, "nested.cies") ||
       !strstr(err.data, "Division by zero\n"
                         "  at nested.cies:2 in divide\n"
                         "  at nested.cies:4 in outer\n"
                         "  at nested.cies:5\n")){
        fprintf(stderr, "Unexpected captured error: [%s]\n", err.data);
        return 1;
    }
    size_t emitted = err.length;
    cie_vm_report_error(vm, status);
    if(err.length != emitted){
        fprintf(stderr, "The host repeated a runtime diagnostic.\n");
        return 1;
    }

    err.length = 0;
    err.data[0] = '\0';
    status = cie_vm_eval(vm, "var value = ;\n", "<compile_error>");

    if(status != CIE_STATUS_COMPILE_ERROR){
        fprintf(stderr, "Expected compile error, got %s.\n", cie_status_string(status));
        return 1;
    }

    const char* lastError = cie_vm_last_error(vm);
    if(strstr(err.data, "<compile_error>, line 1:13") == NULL ||
       lastError == NULL || strstr(lastError, "Expect expression") == NULL){
        fprintf(stderr, "Unexpected compile diagnostic: [%s]\n", err.data);
        return 1;
    }

    printf("Captured output: %s", out.data);
    printf("Captured error: %s", err.data);

    emitted = err.length;
    cie_vm_report_error(vm, status);
    if(err.length != emitted){
        fprintf(stderr, "The host repeated a compiler diagnostic.\n");
        return 1;
    }

    out.length = err.length = 0;
    status = runSequence(vm);
    if(status != CIE_STATUS_RUNTIME_ERROR || strcmp(out.data, "1\n") != 0 || err.length != 0){
        fprintf(stderr, "Expected one evaluation and a stop at the first API error.\n");
        return 1;
    }
    cie_vm_report_error(vm, status);
    cie_vm_report_error(vm, status);
    summary = cie_vm_last_error(vm);
    if(err.reentry != CIE_STATUS_RUNTIME_ERROR || !summary || !strstr(summary, "missing") ||
       strcmp(err.data, "Global function 'missing' is not defined.\n") != 0){
        fprintf(stderr, "Reentry should preserve the original host diagnostic, got [%s].\n", err.data);
        return 1;
    }

    err.length = 0;
    status = cie_vm_eval(vm, NULL, NULL);
    cie_vm_report_error(vm, status);
    if(status != CIE_STATUS_INVALID_ARGUMENT || err.length == 0 || strstr(err.data, "missing") != NULL){
        fprintf(stderr, "Reporting an invalid argument reused a previous error.\n");
        return 1;
    }
    emitted = err.length;
    status = cie_vm_eval(vm, "print(3);", NULL);
    cie_vm_report_error(vm, status);
    if(status != CIE_STATUS_OK || err.length != emitted || cie_vm_last_error(vm) != NULL ||
       strcmp(out.data, "1\n3\n") != 0){
        fprintf(stderr, "A previous failure affected the next host operation.\n");
        return 1;
    }
    return 0;
}

int main(void){
    CieVM* vm = cie_vm_create();

    if(vm == NULL){
        fprintf(stderr, "Could not create Cieto VM.\n");
        return 1;
    }

    int exitCode = runTest(vm);
    cie_vm_destroy(vm);
    return exitCode;
}
