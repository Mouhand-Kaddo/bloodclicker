#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#include "own.h"

enum { PATH_CHARS = 1024 };

static bool path_of(HANDLE process, wchar_t *path) {
    DWORD room = PATH_CHARS;
    return QueryFullProcessImageNameW(process, 0, path, &room);
}

static void drop_extension(wchar_t *path) {
    wchar_t *dot = wcsrchr(path, L'.');
    if (dot && !wcschr(dot, L'\\')) *dot = 0;
}

static bool runs_this_program(DWORD id) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
    if (!process) return false;
    wchar_t theirs[PATH_CHARS], ours[PATH_CHARS];
    bool known = path_of(process, theirs) && path_of(GetCurrentProcess(), ours);
    CloseHandle(process);
    if (!known) return false;
    drop_extension(theirs);
    drop_extension(ours);
    return lstrcmpiW(theirs, ours) == 0;
}

int32_t bloodclicker_is_own_window(uint64_t window) {
    static _Thread_local DWORD last_id;
    static _Thread_local bool last_answer;
    DWORD id = 0;
    if (!window || !GetWindowThreadProcessId((HWND)(uintptr_t)window, &id)) return 0;
    if (id == GetCurrentProcessId()) return 1;
    if (id != last_id) {
        last_answer = runs_this_program(id);
        last_id = id;
    }
    return last_answer;
}
