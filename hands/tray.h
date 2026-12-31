#pragma once
#include <stddef.h>
#include <stdint.h>

enum { BLOODCLICKER_ASK_OPEN = 1, BLOODCLICKER_ASK_GO = 2, BLOODCLICKER_ASK_QUIT = 4 };

int32_t bloodclicker_tray_begin(void);
int32_t bloodclicker_tray_show(int32_t shown, int32_t beating, const uint8_t *key, size_t key_length, const uint8_t *tip, size_t tip_length);
void bloodclicker_tray_say(const uint8_t *text, size_t length);
void bloodclicker_tray_alert(const uint8_t *text, size_t length);
uint32_t bloodclicker_tray_asked(void);
void bloodclicker_tray_end(void);
