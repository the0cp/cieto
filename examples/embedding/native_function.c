#include <stdio.h>

#include <cieto.h>

static void hostAdd(CieCall* call, void* userData){
    (void)userData;

    double left;
    double right;

    if(!cie_call_get_number(call, 0, &left) || !cie_call_get_number(call, 1, &right)){
        cie_call_error(call, "hostAdd() expects two numbers.");
        return;
    }

    cie_call_return_number(call, left + right);
}

static CieStatus run(CieVM* vm){
    CIE_TRY(cie_vm_register_native(vm, "hostAdd", hostAdd, NULL));
    return cie_vm_eval(vm, "print(hostAdd(20, 22));", "<native_function>");
}

int main(void){
    CieVM* vm = cie_vm_create();
    if(vm == NULL){
        fprintf(stderr, "Could not create Cieto VM.\n");
        return 1;
    }

    CieStatus status = run(vm);
    cie_vm_report_error(vm, status);
    cie_vm_destroy(vm);
    return status == CIE_STATUS_OK ? 0 : 1;
}
