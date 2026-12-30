#pragma once
#include <stdbool.h>
#include <stdint.h>

bool permission_is_possible(void);
bool permission_was_refused(void);
void permission_ask(bool anew);
bool permission_is_given(void);
bool permission_press_button(uint32_t code, bool down);
bool permission_press_key(uint32_t code, bool down);
bool permission_point_at(int32_t x, int32_t y);
void permission_settle(void);
