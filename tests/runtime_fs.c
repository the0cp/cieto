#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#include <cieto.h>

static int expectRuntimeError(const char* name, const char* source,
                              const char* expectedError){
    CieVM* vm = cie_vm_create();
    if(vm == NULL){
        fprintf(stderr, "%s: could not create Cieto VM.\n", name);
        return 1;
    }

    CieStatus status = cie_vm_eval(vm, source, name);
    const char* error = cie_vm_last_error(vm);
    int failed = status != CIE_STATUS_RUNTIME_ERROR || error == NULL ||
                 strstr(error, expectedError) == NULL;

    if(failed){
        fprintf(stderr, "%s: expected runtime error containing '%s', got: %s\n",
                name, expectedError,
                error != NULL ? error : cie_status_string(status));
    }

    cie_vm_destroy(vm);
    return failed;
}

int main(void){
    const char* testPath = "cieto_runtime_fs_test.tmp";
    const char* missingPath = "cieto_runtime_fs_missing_7b6126f0.tmp";
    const char* destPath = "cieto_runtime_fs_dest.tmp";
    int failed = 0;

    (void)remove(testPath);
    (void)remove(missingPath);

    failed += expectRuntimeError(
        "path_join_non_string.cies",
        "import \"path\"; path.join(1);",
        "path.join expects string arguments");

    failed += expectRuntimeError(
        "fs_open_missing.cies",
        "import \"fs\";\n"
        "fs.open(\"cieto_runtime_fs_missing_7b6126f0.tmp\", \"r\");\n",
        "Could not open file");

    failed += expectRuntimeError(
        "fs_closed_foreach.cies",
        "import \"fs\";\n"
        "var file = fs.open(\"cieto_runtime_fs_test.tmp\", \"w\");\n"
        "file.close();\n"
        "for (var line : file) {}\n",
        "Cannot iterate a closed file");

    failed += expectRuntimeError(
        "fs_foreach_read_error.cies",
        "import \"fs\";\n"
        "var file = fs.open(\"cieto_runtime_fs_test.tmp\", \"w\");\n"
        "for (var line : file) {}\n",
        "Could not read from file while iterating");

    failed += expectRuntimeError(
        "fs_iterator_read_error.cies",
        "import \"fs\";\n"
        "var file = fs.open(\"cieto_runtime_fs_test.tmp\", \"w\");\n"
        "var iterator = iter(file);\n"
        "iterator.advance();\n",
        "Could not read from file while iterating");

    failed += expectRuntimeError(
        "fs_file_write_error.cies",
        "import \"fs\";\n"
        "fs.write(\"cieto_runtime_fs_test.tmp\", \"seed\");\n"
        "var file = fs.open(\"cieto_runtime_fs_test.tmp\", \"r\");\n"
        "file.write(\"not writable\");\n",
        "Could not write all content to file");

    failed += expectRuntimeError(
        "fs_file_read_error.cies",
        "import \"fs\";\n"
        "var file = fs.open(\"cieto_runtime_fs_test.tmp\", \"w\");\n"
        "file.read();\n",
        "Could not read file");

    failed += expectRuntimeError(
        "fs_file_read_line_error.cies",
        "import \"fs\";\n"
        "var file = fs.open(\"cieto_runtime_fs_test.tmp\", \"w\");\n"
        "file.readLine();\n",
        "Could not read line from file");

    failed += expectRuntimeError(
        "fs_stat_missing.cies",
        "import \"fs\"; fs.stat(\"cieto_runtime_fs_missing_7b6126f0.tmp\");",
        "Could not stat file");
    failed += expectRuntimeError(
        "fs_stat_null_byte.cies",
        "import \"fs\"; fs.stat(\"cieto_runtime_fs_test.tmp\\0extra\");",
        "without null bytes");
    failed += expectRuntimeError(
        "fs_copy_missing.cies",
        "import \"fs\"; fs.copy(\"cieto_runtime_fs_missing_7b6126f0.tmp\", \"cieto_runtime_fs_dest.tmp\");",
        "Could not open copy source");
    failed += expectRuntimeError(
        "fs_copy_directory.cies",
        "import \"fs\"; fs.copy(\".\", \"cieto_runtime_fs_dest.tmp\");",
        "Could not");
    failed += expectRuntimeError(
        "fs_copy_bad_dest.cies",
        "import \"fs\"; fs.copy(\"cieto_runtime_fs_test.tmp\", \"cieto_runtime_fs_dest.tmp\\0x\");",
        "without null bytes");
    failed += expectRuntimeError(
        "fs_move_missing.cies",
        "import \"fs\"; fs.move(\"cieto_runtime_fs_missing_7b6126f0.tmp\", \"cieto_runtime_fs_dest.tmp\");",
        "Could not move");
    failed += expectRuntimeError(
        "fs_move_bad_dest.cies",
        "import \"fs\"; fs.move(\"cieto_runtime_fs_test.tmp\", 1);",
        "expects string paths");
    failed += expectRuntimeError(
        "fs_copy_bad_arity.cies",
        "import \"fs\"; fs.copy(\"cieto_runtime_fs_test.tmp\");",
        "fs.copy expects");

    FILE* dest = fopen(destPath, "rb");
    if(dest){
        fclose(dest);
        fprintf(stderr, "Expected no destination after invalid copy or move.\n");
        return 1;
    }

    const char* paths[] = {testPath, destPath};
    const char* expected[] = {"seed", "keep"};
    for(int i = 0; i < 2; i++){
        FILE* file = fopen(paths[i], "wb");
        if(!file){
            return 1;
        }
        fputs(expected[i], file);
        if(fclose(file) != 0){
            return 1;
        }
    }

    failed += expectRuntimeError(
        "fs_copy_same.cies",
        "import \"fs\"; fs.copy(\"cieto_runtime_fs_test.tmp\", \"./cieto_runtime_fs_test.tmp\");",
        "Could not copy");
    failed += expectRuntimeError(
        "fs_move_same.cies",
        "import \"fs\"; fs.move(\"cieto_runtime_fs_test.tmp\", \"./cieto_runtime_fs_test.tmp\");",
        "Could not move");
    // Some test volumes cannot create hard links.
#ifdef _WIN32
    int linked = CreateHardLinkA(missingPath, testPath, NULL);
#else
    int linked = link(testPath, missingPath) == 0;
#endif
    if(linked){
        failed += expectRuntimeError(
            "fs_copy_hard_link.cies",
            "import \"fs\"; fs.copy(\"cieto_runtime_fs_test.tmp\", \"cieto_runtime_fs_missing_7b6126f0.tmp\");",
            "Could not copy");
        failed += expectRuntimeError(
            "fs_move_hard_link.cies",
            "import \"fs\"; fs.move(\"cieto_runtime_fs_test.tmp\", \"cieto_runtime_fs_missing_7b6126f0.tmp\");",
            "Could not move");
        if(remove(missingPath) != 0){
            failed++;
        }
    }
    failed += expectRuntimeError(
        "fs_copy_existing.cies",
        "import \"fs\"; fs.copy(\"cieto_runtime_fs_test.tmp\", \"cieto_runtime_fs_dest.tmp\");",
        "Could not copy");
    failed += expectRuntimeError(
        "fs_move_existing.cies",
        "import \"fs\"; fs.move(\"cieto_runtime_fs_test.tmp\", \"cieto_runtime_fs_dest.tmp\");",
        "Could not move");

    for(int i = 0; i < 2; i++){
        char bytes[5];
        FILE* file = fopen(paths[i], "rb");
        if(!file || fread(bytes, 1, sizeof(bytes), file) != 4 || memcmp(bytes, expected[i], 4) != 0){
            fprintf(stderr, "Failed copy or move changed '%s'.\n", paths[i]);
            failed++;
        }
        if(file){
            fclose(file);
        }
    }

    (void)remove(destPath);
    (void)remove(testPath);
    (void)remove(missingPath);

    return failed == 0 ? 0 : 1;
}
