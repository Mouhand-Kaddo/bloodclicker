#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include "program.h"

bool runs_this_program(pid_t id) {
    if (id <= 0) return false;
    if (id == getpid()) return true;
    char path[32];
    struct stat theirs, ours;
    snprintf(path, sizeof path, "/proc/%d/exe", (int)id);
    return stat(path, &theirs) == 0 && stat("/proc/self/exe", &ours) == 0 && theirs.st_dev == ours.st_dev && theirs.st_ino == ours.st_ino;
}
