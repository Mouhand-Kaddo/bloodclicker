#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>

#include "screens.h"

struct search {
    int32_t left_over;
    RECT found;
};

static BOOL CALLBACK count_down(HMONITOR monitor, HDC canvas, RECT *area, LPARAM hidden) {
    (void)monitor;
    (void)canvas;
    struct search *search = (struct search *)hidden;
    search->found = *area;
    return search->left_over-- > 0;
}

int32_t bloodclicker_screen(int32_t number, int32_t *left, int32_t *top, int32_t *right, int32_t *bottom) {
    struct search search = {.left_over = number};
    EnumDisplayMonitors(NULL, NULL, count_down, (LPARAM)&search);
    *left = search.found.left;
    *top = search.found.top;
    *right = search.found.right;
    *bottom = search.found.bottom;
    return search.left_over < 0;
}
