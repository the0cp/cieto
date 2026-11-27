#include <stdint.h>
#include <stdio.h>

#ifdef _WIN32
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

int main(int argc, char** argv){
    if(argc != 4){
        return 2;
    }

#ifdef _WIN32
    _close(0);
    _close(1);
    _close(2);
    SetStdHandle(STD_INPUT_HANDLE, NULL);
    SetStdHandle(STD_OUTPUT_HANDLE, NULL);
    SetStdHandle(STD_ERROR_HANDLE, NULL);

    const char* childArgs[] = {argv[1], argv[2], argv[3], NULL};
    intptr_t result = _spawnv(_P_WAIT, argv[1], childArgs);
    return result < 0 ? 125 : (int)result;
#else
    close(STDIN_FILENO);
    close(STDOUT_FILENO);
    close(STDERR_FILENO);

    char* const childArgs[] = {argv[1], argv[2], argv[3], NULL};
    execv(argv[1], childArgs);
    return 125;
#endif
}
