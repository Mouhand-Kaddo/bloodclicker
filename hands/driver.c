#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>

#include "driver.h"

static uint64_t in_ns(FILETIME time) {
    return (((uint64_t)time.dwHighDateTime << 32) | time.dwLowDateTime) * 100;
}

int32_t bloodclicker_has_amd_driver(void) {
    return GetModuleHandleW(L"amdxc64.dll") != NULL;
}

uint64_t bloodclicker_time_spent(void) {
    FILETIME begun, ended, kernel, user;
    return GetProcessTimes(GetCurrentProcess(), &begun, &ended, &kernel, &user) ? in_ns(kernel) + in_ns(user) : 0;
}
