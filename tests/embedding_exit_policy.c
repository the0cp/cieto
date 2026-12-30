#include "embedding_test.h"

static int runTest(CieVM* vm){
    const char* source =
        "import \"os\";\n"
        "os.exit(7);\n"
        "print(\"This line must not execute.\");\n";
    CHECK_STATUS(cie_vm_eval(vm, source, "embedding_exit_policy.cies"), CIE_STATUS_RUNTIME_ERROR);
    CHECK(errorContains(vm, "disabled"));
    return 0;
}

int main(void){
    return runWithVM(runTest);
}
