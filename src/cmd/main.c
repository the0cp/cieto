#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "debug.h"
#include "vm.h"
#include "repl.h"
#include "file.h"
#include "utf8.h"
#include "version.h"

static void writeJsonString(const char* text){
    const char* end = text + strlen(text);
    putchar('"');
    while(text < end){
        unsigned char c = (unsigned char)*text;
        if(c >= 0x80){
            int width = utf8Width(text, end);
            if(width > 0){
                fwrite(text, 1, width, stdout);
                text += width;
                continue;
            }
            // A path or an offending source byte need not be valid UTF-8.
            fputs("\\ufffd", stdout);
        }else if(c < 0x20){
            printf("\\u%04x", (unsigned)c);
        }else{
            if(c == '"' || c == '\\') putchar('\\');
            putchar(c);
        }
        text++;
    }
    putchar('"');
}

static void writeJsonDiagnostic(const Diagnostic* diag, void* userData){
    (void)userData;
    const char* severity = diag->severity == DIAG_WARNING ? "warning" :
                           diag->severity == DIAG_NOTE ? "note" : "error";
    printf("{\"severity\":\"%s\",\"file\":", severity);
    writeJsonString(diag->srcName);
    printf(",\"line\":%u,\"column\":%u,\"message\":",
           (unsigned)diag->span.start.line, (unsigned)diag->span.start.column);
    writeJsonString(diag->message);
    puts("}");
}

static void printVersion(void){
    printf("Cieto %s\n", CIETO_VERSION);
}

static void printHelp(const char* programName){
    printf("Cieto %s\n", CIETO_VERSION);
    printf("\n");
    printf("A compact C-family scripting language and embeddable register-based virtual machine implemented entirely in C.\n");
    printf("\n");
    printf("Usage:\n");
    printf("  %s                         Start the REPL\n", programName);
    printf("  %s <file.cies> [args...]    Run a script\n", programName);
    printf("  %s run <file.cies> [args...] Run a script\n", programName);
    printf("  %s --unbuffered <file.cies> [args...] Write stdout immediately\n", programName);
    printf("  %s --no-opt <file.cies> [args...] Run a script without compiler optimizations\n", programName);
    printf("  %s --check [--json] [--no-opt] <file.cies>... Check scripts without running them\n", programName);
    printf("  %s --dump, -d <file.cies>   Compile and dump bytecode\n", programName);
    printf("  %s --no-opt --dump <file.cies> Compile and dump without compiler optimizations\n", programName);
    printf("  %s --help                  Show this help message\n", programName);
    printf("  %s --version               Show version information\n", programName);
    printf("\n");
    printf("Examples:\n");
    printf("  %s examples/tour.cies\n", programName);
    printf("  %s examples/argv_echo.cies hello world\n", programName);
}

int main(int argc, const char* argv[]){
    if(argc > 1 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)){
        printHelp(argv[0]);
        return 0;
    }
    if(argc > 1 && (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-v") == 0)){
        printVersion();
        return 0;
    }

    VM vm;
    if(argc == 1){
        if(!initVM(&vm, 0, NULL)){
            freeVM(&vm);
            return EXIT_FAILURE;
        }
        repl(&vm);
        freeVM(&vm);
        return 0;
    }

    enum { NONE, RUN, CHECK, DUMP } command = NONE;
    bool noOpt = false, unbuffered = false, json = false;
    int first = 1;
    for(; first < argc; first++){
        const char* arg = argv[first];
        if(strcmp(arg, "--no-opt") == 0){
            noOpt = true;
        }else if(strcmp(arg, "--unbuffered") == 0){
            unbuffered = true;
        }else if(command == CHECK && !json && strcmp(arg, "--json") == 0){
            json = true;
        }else if(command != NONE){
            break;
        }else if(strcmp(arg, "run") == 0){
            command = RUN;
        }else if(strcmp(arg, "--check") == 0){
            command = CHECK;
        }else if(strcmp(arg, "--dump") == 0 || strcmp(arg, "-d") == 0){
            command = DUMP;
        }else{
            break;
        }
    }

    bool check = command == CHECK;
    bool dump = command == DUMP;
    if(unbuffered && (check || dump)){
        fprintf(stderr, "--unbuffered requires a script to run.\n");
        return 64;
    }

    if(check){
        int i = first;
        while(i < argc && argv[i][0] != '-') i++;
        if(first == argc || i != argc){
            fprintf(stderr, "Usage: %s --check [--json] [--no-opt] <file.cies>...\n", argv[0]);
            return 64;
        }
    }
    if(dump && first + 1 != argc){
        printHelp(argv[0]);
        return 64;
    }
    if(first >= argc){
        fprintf(stderr, "Usage: %s [run] [script] [args...]\n", argv[0]);
        fprintf(stderr, "Try '%s --help' for more information.\n", argv[0]);
        return 64;
    }

    const CompileOpts disabled = {.foldConst = false, .eliminateMoves = false};
    const CompileOpts* opts = noOpt ? &disabled : NULL;
    if(!check && !dump){
#ifdef _WIN32
        // Read redirected bytes unchanged. Console input and C hosts keep their own mode.
        int input = _fileno(stdin);
        if(input >= 0 && !_isatty(input) && _setmode(input, _O_BINARY) == -1){
            fprintf(stderr, "Could not set stdin to binary mode.\n");
            return EXIT_FAILURE;
        }
#endif
        if(unbuffered && setvbuf(stdout, NULL, _IONBF, 0) != 0){
            fprintf(stderr, "Could not disable stdout buffering.\n");
            return EXIT_FAILURE;
        }
        if(!initVM(&vm, argc - first, argv + first)){
            freeVM(&vm);
            return EXIT_FAILURE;
        }
        InterpreterStatus status = runScript(&vm, argv[first], opts);
        freeVM(&vm);
        return status == VM_OK && flushStdout() ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    const DiagSink sink = {.emit = writeJsonDiagnostic};
    int code = EXIT_SUCCESS;
    for(int i = first; i < argc; i++){
        // The compiler reserves global slots even without executing the script.
        if(!initVM(&vm, 0, NULL)){
            freeVM(&vm);
            return EXIT_FAILURE;
        }
        ObjectFunc* func;
        InterpreterStatus status = compileScript(&vm, argv[i], opts, json ? &sink : NULL, &func);
        if(status == VM_OK){
            if(dump) dasmFunction(func, vm.curGlobal);
        }else if(status != VM_COMPILE_ERROR){
            code = EXIT_FAILURE;
        }else if(code == EXIT_SUCCESS){
            code = 65;
        }
        freeVM(&vm);
    }
    return code;
}
