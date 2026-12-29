#include <stdio.h>

#include <cieto.h>

int main(void){
    const char* path = "module_cases/run_file.cies";
    char* args[] = {"--help", "", "two words", "a\"b"};
    // A nonzero code above 255 distinguishes the script result from a process status.
    int code = cie_run_file(path, 4, args);
    if(code != 298){
        fprintf(stderr, "Expected exit code 298 from a nested script call, got %d.\n", code);
        return 1;
    }

    char* invalid[] = {"valid", NULL};
    if(cie_run_file(NULL, 0, NULL) != 2 || cie_run_file("", 0, NULL) != 2 ||
       cie_run_file(path, -1, args) != 2 || cie_run_file(path, 1, NULL) != 2 ||
       cie_run_file(path, 2, invalid) != 2){
        fprintf(stderr, "Invalid file arguments should fail before executing the script.\n");
        return 1;
    }

    if(cie_run_file("not_a_module.cies", 0, NULL) != 2 ||
       cie_run_file("module_cases/syntax_error.cies", 0, NULL) != 2 ||
       cie_run_file("process_child_error.cies", 0, NULL) != 2){
        fprintf(stderr, "Expected file, compile and runtime errors to return 2.\n");
        return 1;
    }

    if(cie_run_file(path, 0, NULL) != 0 || cie_run_file(path, 4, args) != 298){
        fprintf(stderr, "The next run should have fresh arguments and module state.\n");
        return 1;
    }
    return 0;
}
