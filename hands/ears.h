#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

bool ears_open(pid_t server);
bool ears_hear_keys(void);
bool ears_are_lost(void);
void ears_listen_for(uint32_t code);
bool ears_can_hear_start_key(void);
void ears_give_back(pid_t server, const uint8_t *bound, const char *inputs);
bool ears_know_pointer(void);
bool ears_is_down(uint32_t code);
bool ears_pointer(int32_t *x, int32_t *y);
bool ears_is_over_self(void);
bool ears_has_focus(void);
void ears_note_move(void);
void ears_close(void);
