#pragma once
#include <stdbool.h>
#include <stdint.h>

enum start_key { KEY_IS_HEARD, KEY_IS_TAKEN, KEY_IS_UNHEARD, KEY_IS_DENIED, KEY_IS_MOVED, KEY_NEEDS_INSTALL };
enum { SHORTCUT_CTRL = 1, SHORTCUT_ALT = 2, SHORTCUT_SHIFT = 4, SHORTCUT_SUPER = 8 };

bool shortcuts_open(void);
bool shortcuts_hear_keys(void);
bool shortcuts_are_lost(void);
enum start_key shortcuts_start_key(void);
void shortcuts_look_again(void);
void shortcuts_look_at_start_key(void);
bool shortcuts_is_down(uint32_t code);
void shortcuts_listen_for(uint32_t code, uint32_t modifiers);
bool shortcuts_are_answered(void);
bool shortcuts_wait_for_answer(void);
void shortcuts_give_back(const uint8_t *bound);
void shortcuts_close(void);
