#include <cieto.h>

int main(int argc, char** argv){
    return cie_run_file("examples/checks/run.cies", argc - 1, argv + 1);
}
