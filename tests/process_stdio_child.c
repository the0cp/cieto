#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

static int writeBlock(FILE* stream, char byte, size_t size){
    char block[4096];
    memset(block, byte, sizeof(block));

    while(size > 0){
        size_t chunk = size < sizeof(block) ? size : sizeof(block);
        if(fwrite(block, 1, chunk, stream) != chunk){
            return 1;
        }
        size -= chunk;
    }

    return fflush(stream) == 0 ? 0 : 1;
}

static int copyInput(void){
    char block[4096];
    size_t size;

    while((size = fread(block, 1, sizeof(block), stdin)) > 0){
        if(fwrite(block, 1, size, stdout) != size){
            return 1;
        }
    }

    return ferror(stdin) || fflush(stdout) != 0;
}

int main(int argc, char** argv){
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
#endif

    const char* mode = argc > 1 ? argv[1] : "echo";
    if(strcmp(mode, "exit127") == 0){
        return 127;
    }
    if(strcmp(mode, "close") == 0){
        return 0;
    }
    if(strcmp(mode, "close-delay-exit") == 0){
        fclose(stdout);
        fclose(stderr);
#ifdef _WIN32
        Sleep(60);
#else
        usleep(60000);
#endif
        return 7;
    }
    if(strcmp(mode, "sleep") == 0 || strcmp(mode, "write-sleep") == 0){
        if(strcmp(mode, "write-sleep") == 0 && writeBlock(stdout, 'x', 1) != 0){
            return 1;
        }
#ifdef _WIN32
        Sleep(5000);
#else
        sleep(5);
#endif
        return 0;
    }
    if(strcmp(mode, "linger") == 0){
#ifdef _WIN32
        Sleep(5000);
        return 0;
#else
        // Leave the process group before the parent exits and Cieto cleans it up.
        int ready[2];
        if(pipe(ready) != 0){
            return 1;
        }
        pid_t child = fork();
        if(child < 0){
            return 1;
        }
        if(child == 0){
            close(ready[0]);
            if(setsid() < 0 || write(ready[1], "1", 1) != 1){
                _exit(1);
            }
            close(ready[1]);
            sleep(5);
            _exit(0);
        }
        close(ready[1]);
        char byte;
        return read(ready[0], &byte, 1) == 1 ? 0 : 1;
#endif
    }
    if(strcmp(mode, "write") == 0){
        const char* prefix = argc > 2 ? argv[2] : "process child";
        if(fputs(prefix, stdout) == EOF || fputs(" stdout\n", stdout) == EOF ||
            fputs(prefix, stderr) == EOF || fputs(" stderr\n", stderr) == EOF){
            return 1;
        }
        return fflush(stdout) != 0 || fflush(stderr) != 0;
    }
    if(strcmp(mode, "duplex") == 0 && writeBlock(stderr, 'x', 128 * 1024) != 0){
        return 1;
    }
    if(strcmp(mode, "echo") != 0 && strcmp(mode, "duplex") != 0){
        return 2;
    }

    return copyInput();
}
