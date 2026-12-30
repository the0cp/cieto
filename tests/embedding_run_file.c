#include "embedding_test.h"

int main(void){
    const char* path = "module_cases/run_file.cies";
    char* args[] = {"--help", "", "two words", "a\"b"};
    // A nonzero code above 255 distinguishes the script result from a process status.
    int code = cie_run_file(path, 4, args);
    CHECK(code == 298);

    char* invalid[] = {"valid", NULL};
    CHECK(cie_run_file(NULL, 0, NULL) == 2);
    CHECK(cie_run_file("", 0, NULL) == 2);
    CHECK(cie_run_file(path, -1, args) == 2);
    CHECK(cie_run_file(path, 1, NULL) == 2);
    CHECK(cie_run_file(path, 2, invalid) == 2);

    CHECK(cie_run_file("not_a_module.cies", 0, NULL) == 2);
    CHECK(cie_run_file("module_cases/syntax_error.cies", 0, NULL) == 2);
    CHECK(cie_run_file("process_child_error.cies", 0, NULL) == 2);

    CHECK(cie_run_file(path, 0, NULL) == 0);
    CHECK(cie_run_file(path, 4, args) == 298);
    return 0;
}
