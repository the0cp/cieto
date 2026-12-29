#include <stdio.h>

#include <cieto.h>

static CieStatus printFailures(CieVM* vm){
    const char* source =
        "func readReport(){\n"
        "    return {failed = [{name = \"lexer\"}, {name = \"parser\"}]};\n"
        "}\n";
    CIE_TRY(cie_vm_eval(vm, source, "<handles>"));

    CieHandle* report;
    CieHandle* failed;
    CIE_TRY(cie_vm_call_rooted(vm, "readReport", 0, NULL, &report));
    CIE_TRY(cie_get_rooted(report, CIE_ARGS(cie_str("failed")), &failed));
    cie_handle_release(report);

    int count;
    CIE_TRY(cie_size(failed, &count));
    for(int i = 0; i < count; i++){
        CieValue name;
        CIE_TRY(cie_get(failed, CIE_ARGS(cie_num(i), cie_str("name")), &name));
        if(name.type != CIE_VALUE_STRING){
            return CIE_STATUS_UNSUPPORTED_TYPE;
        }
        fwrite(name.as.string.data, 1, name.as.string.length, stdout);
        putchar('\n');
    }

    cie_handle_release(failed);
    return CIE_STATUS_OK;
}

int main(void){
    CieVM* vm = cie_vm_create();
    if(vm == NULL){
        fprintf(stderr, "Could not create Cieto VM.\n");
        return 1;
    }

    CieStatus status = printFailures(vm);
    cie_vm_report_error(vm, status);
    cie_vm_destroy(vm);
    return status == CIE_STATUS_OK ? 0 : 1;
}
