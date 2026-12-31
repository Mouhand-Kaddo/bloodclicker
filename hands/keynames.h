#pragma once
#include <stdint.h>

#define KEY_NAME_CODES 256

struct key_name {
    uint32_t qt;
    const char *xkb;
};

struct key_name name_of_key(uint32_t code);
