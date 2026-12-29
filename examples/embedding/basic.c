#include <stdio.h>

#include <cieto.h>

int main(void){
    CieVM* vm = cie_vm_create();

    if(vm == NULL){
        fprintf(stderr, "Could not create Cieto VM.\n");
        return 1;
    }

    CieStatus status = cie_vm_eval(vm,
        "var name = \"Cieto\";\n"
        "print(\"Hello from ${name}!\");\n",
        "<basic>"
    );

    cie_vm_report_error(vm, status);
    cie_vm_destroy(vm);
    return status == CIE_STATUS_OK ? 0 : 1;
}
