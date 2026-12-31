#include "patience.h"

#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <time.h>

#define LONGEST_NS 120000000000ull

static atomic_bool is_stopped;
static uint64_t begun_ns;

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static bool has_unread_signal(void) {
    static const int ENDING_SIGNALS[] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT};
    sigset_t unread;
    if (sigpending(&unread) != 0) return false;
    for (size_t i = 0; i < sizeof ENDING_SIGNALS / sizeof *ENDING_SIGNALS; i++)
        if (sigismember(&unread, ENDING_SIGNALS[i]) == 1) return true;
    return false;
}

void patience_begin(void) {
    begun_ns = now_ns();
    is_stopped = false;
}

bool patience_is_over(void) { return is_stopped || has_unread_signal() || now_ns() - begun_ns > LONGEST_NS; }

void patience_stop(void) { is_stopped = true; }
