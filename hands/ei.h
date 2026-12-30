#pragma once
#include <stdbool.h>
#include <stdint.h>

bool ei_begin(int fd);
void ei_end(void);
int ei_fd(void);
bool ei_hear(void);
bool ei_is_whole(void);
bool ei_can_click(void);
bool ei_can_point(void);
bool ei_press_button(uint32_t code, bool down);
bool ei_press_key(uint32_t code, bool down);
bool ei_point_at(int32_t x, int32_t y);
uint64_t ei_ask_settled(void);
bool ei_has_settled(uint64_t asked);
