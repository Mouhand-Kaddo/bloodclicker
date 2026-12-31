#pragma once
#include <stddef.h>
#include <stdint.h>

enum {
    BLOODCLICKER_CLICKS = 1,
    BLOODCLICKER_HEARS_KEYS = 2,
    BLOODCLICKER_KNOWS_POINTER = 4,
    BLOODCLICKER_MOVES_POINTER = 8,
    BLOODCLICKER_IS_WAYLAND = 16,
    BLOODCLICKER_WAS_REFUSED = 32,
    BLOODCLICKER_HEARS_ANY_KEY = 64,
    BLOODCLICKER_KEY_IS_TAKEN = 128,
    BLOODCLICKER_KEY_IS_UNHEARD = 256,
    BLOODCLICKER_KEY_IS_DENIED = 512,
    BLOODCLICKER_KEY_IS_MOVED = 1024,
    BLOODCLICKER_KEY_NEEDS_INSTALL = 2048,
};

uint32_t bloodclicker_powers(void);
void bloodclicker_get_ready(void);
int32_t bloodclicker_send(uint32_t code, uint32_t down);
int32_t bloodclicker_move(int32_t x, int32_t y);
int32_t bloodclicker_pointer(int32_t *x, int32_t *y);
int32_t bloodclicker_is_down(uint32_t code);
int32_t bloodclicker_screens(int32_t *numbers, size_t room);
void bloodclicker_listen_for(uint32_t code, uint32_t modifiers);
void bloodclicker_stop_waiting(void);
int32_t bloodclicker_is_over_self(void);
int32_t bloodclicker_has_focus(void);
int32_t bloodclicker_was_nudged(void);
int32_t bloodclicker_nudge(void);
