#include "keynames.h"

#include <linux/input-event-codes.h>

static const struct key_name NAMES[KEY_NAME_CODES] = {
    [KEY_F1] = {0x1000030, "F1"},
    [KEY_F2] = {0x1000031, "F2"},
    [KEY_F3] = {0x1000032, "F3"},
    [KEY_F4] = {0x1000033, "F4"},
    [KEY_F5] = {0x1000034, "F5"},
    [KEY_F6] = {0x1000035, "F6"},
    [KEY_F7] = {0x1000036, "F7"},
    [KEY_F8] = {0x1000037, "F8"},
    [KEY_F9] = {0x1000038, "F9"},
    [KEY_F10] = {0x1000039, "F10"},
    [KEY_F11] = {0x100003a, "F11"},
    [KEY_F12] = {0x100003b, "F12"},
};

struct key_name name_of_key(uint32_t code) { return code < KEY_NAME_CODES ? NAMES[code] : (struct key_name){0}; }
