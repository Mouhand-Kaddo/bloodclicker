#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { SHORTCUT_CTRL = 1, SHORTCUT_ALT = 2, SHORTCUT_SHIFT = 4, SHORTCUT_SUPER = 8 };

bool shortcuts_open(void);
bool shortcuts_hear_keys(void);
bool shortcuts_are_lost(void);
void shortcuts_accept_refusal(void);
bool shortcuts_is_down(uint32_t code);
void shortcuts_listen_for(uint32_t code, uint32_t modifiers);
bool shortcuts_are_answered(void);
bool shortcuts_wait_for_answer(void);
void shortcuts_give_back(const uint8_t *bound);
void shortcuts_close(void);
