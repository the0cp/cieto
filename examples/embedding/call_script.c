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

static CieStatus calculate(CieVM* vm, CieValue* result){
    CIE_TRY(cie_vm_register_native(vm, "hostAdd", hostAdd, NULL));
    CIE_TRY(cie_vm_eval(vm, "func calculate(a, b){ return hostAdd(a, b) * 2; }", "<call_script>"));
    return cie_vm_call(vm, "calculate", CIE_ARGS(cie_num(10), cie_num(11)), result);
}

int main(void){
    CieVM* vm = cie_vm_create();
    if(vm == NULL){
        fprintf(stderr, "Could not create Cieto VM.\n");
        return 1;
    }

    CieValue result;
    CieStatus status = calculate(vm, &result);
    if(status != CIE_STATUS_OK){
        cie_vm_report_error(vm, status);
    }else if(result.type != CIE_VALUE_NUMBER){
        fprintf(stderr, "Expected calculate() to return a number.\n");
        status = CIE_STATUS_UNSUPPORTED_TYPE;
    }else{
        printf("Result: %.14g\n", result.as.number);
    }
    cie_vm_destroy(vm);
    return status == CIE_STATUS_OK ? 0 : 1;
}
