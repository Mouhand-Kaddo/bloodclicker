#pragma once
#include <stdatomic.h>
#include <stdint.h>
#include <sys/types.h>

#define KEPT_CODES 768
#define KEPT_BINDINGS 320
#define KEPT_INPUT_BYTES 16384

struct notes {
    _Atomic uint8_t held[KEPT_CODES];
    _Atomic uint8_t bound[KEPT_BINDINGS];
    _Atomic uint8_t bound_in_kde[KEPT_BINDINGS];
    char inputs[KEPT_INPUT_BYTES];
    _Atomic uint32_t x_proof_of_life;
    pid_t owner;
};

struct notes *keeper_notes(void);
void keeper_begin(void);
void keeper_end(void);
