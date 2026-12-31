#include "keeper.h"
#include "ears.h"
#include "shortcuts.h"
#include "wayland.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <xcb/xcb.h>
#include <xcb/xtest.h>

#define KEEPER_NAME "let-go-of-keys"
#define LIFELINE 3
#define NOTES 4
#define FIRST_SPARE_FD 16
#define MILLISECOND 1000000ull
#define LOOK_MS 200
#define RETRY_NS (20 * MILLISECOND)
#define DESKTOP_PATIENCE_NS (3000 * MILLISECOND)
#define LEAVE_PATIENCE_NS (200 * MILLISECOND)

extern char **environ;

static pthread_mutex_t keeper_lock = PTHREAD_MUTEX_INITIALIZER;
static struct notes unshared;

static struct {
    struct notes *notes;
    int notes_fd;
    int lifeline;
    pid_t keeper;
    bool is_over;
} self = {.notes_fd = -1, .lifeline = -1};

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static void rest(void) { nanosleep(&(struct timespec){.tv_nsec = (long)RETRY_NS}, NULL); }

static bool is_button(int code) { return code >= BTN_LEFT && code <= BTN_EXTRA; }

static bool holds_anything(const struct notes *notes) {
    for (int code = 0; code < KEPT_CODES; code++)
        if (notes->held[code]) return true;
    return false;
}

static bool has_bindings(const struct notes *notes) {
    for (int code = 0; code < KEPT_BINDINGS; code++)
        if (notes->bound[code] || notes->bound_in_kde[code]) return true;
    return false;
}

static bool is_stopped(pid_t process) {
    char path[32], facts[512];
    snprintf(path, sizeof path, "/proc/%d/stat", (int)process);
    int file = open(path, O_RDONLY | O_CLOEXEC);
    if (file < 0) return false;
    ssize_t size = read(file, facts, sizeof facts - 1);
    close(file);
    facts[size > 0 ? size : 0] = 0;
    const char *name_end = strrchr(facts, ')');
    return name_end && strncmp(name_end, ") T", 3) == 0;
}

static bool x_knows(xcb_connection_t *x, uint32_t drawable) {
    xcb_get_geometry_reply_t *reply = xcb_get_geometry_reply(x, xcb_get_geometry(x, drawable), NULL);
    bool is_known = reply != NULL;
    free(reply);
    return is_known;
}

static void let_go_on_x(const struct notes *notes, bool owner_is_gone) {
    xcb_connection_t *x = xcb_connect(NULL, NULL);
    uint64_t begun = now_ns();
    while (owner_is_gone && now_ns() - begun < DESKTOP_PATIENCE_NS && x_knows(x, notes->x_proof_of_life)) rest();
    for (int code = 0; code < KEPT_CODES; code++) {
        uint8_t detail = notes->held[code];
        if (detail) xcb_test_fake_input(x, is_button(code) ? XCB_BUTTON_RELEASE : XCB_KEY_RELEASE, detail, XCB_CURRENT_TIME, XCB_NONE, 0, 0, 0);
    }
    free(xcb_get_input_focus_reply(x, xcb_get_input_focus(x), NULL));
    xcb_disconnect(x);
}

static bool reach_wayland(void) {
    uint64_t begun = now_ns();
    while (!wayland_open()) {
        if (now_ns() - begun > DESKTOP_PATIENCE_NS) return false;
        rest();
    }
    return true;
}

static void let_go_on_wayland(const struct notes *notes) {
    if (!reach_wayland()) return;
    for (int code = 0; code < KEPT_CODES; code++) {
        if (!notes->held[code]) continue;
        if (is_button(code)) wayland_press_button((uint32_t)code, false);
        else wayland_press_key((uint32_t)code, false);
    }
    wayland_settle();
}

static void let_go(const struct notes *notes, bool owner_is_gone) {
    if (!holds_anything(notes)) return;
    if (notes->x_proof_of_life) let_go_on_x(notes, owner_is_gone);
    else let_go_on_wayland(notes);
}

static void give_back_bindings(const struct notes *notes) {
    uint8_t in_sway[KEPT_BINDINGS], in_kde[KEPT_BINDINGS];
    bool has_sway = false, has_kde = false;
    for (int code = 0; code < KEPT_BINDINGS; code++) {
        has_sway |= in_sway[code] = notes->bound[code];
        has_kde |= in_kde[code] = notes->bound_in_kde[code];
    }
    if (has_sway && reach_wayland()) ears_give_back(wayland_server(), in_sway, notes->inputs);
    if (has_kde) shortcuts_give_back(in_kde);
}

static void watch_over(const struct notes *notes) {
    struct pollfd lifeline = {.fd = LIFELINE, .events = POLLIN};
    bool has_let_go = false;
    while (true) {
        int ready = poll(&lifeline, 1, LOOK_MS);
        if (ready > 0 || (ready < 0 && errno != EINTR)) break;
        bool is_frozen = holds_anything(notes) && is_stopped(notes->owner);
        if (is_frozen && !has_let_go) let_go(notes, false);
        has_let_go = is_frozen;
    }
    let_go(notes, true);
    give_back_bindings(notes);
}

__attribute__((constructor)) static void be_the_keeper(int count, char **words) {
    struct stat facts;
    if (count != 1 || strcmp(words[0], KEEPER_NAME) != 0 || fstat(NOTES, &facts) != 0 || facts.st_size != sizeof(struct notes)) return;
    const struct notes *notes = mmap(NULL, sizeof *notes, PROT_READ, MAP_SHARED, NOTES, 0);
    if (notes == MAP_FAILED) _exit(1);
    prctl(PR_SET_NAME, KEEPER_NAME);
    const int signals[] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGPIPE, SIGTSTP, SIGTTIN, SIGTTOU, SIGUSR1, SIGUSR2, SIGALRM};
    for (size_t i = 0; i < sizeof signals / sizeof *signals; i++) signal(signals[i], SIG_IGN);
    watch_over(notes);
    _exit(0);
}

static struct notes *share_notes(void) {
    int fd = memfd_create("bloodclicker-notes", MFD_CLOEXEC);
    if (fd < 0) return &unshared;
    void *notes = ftruncate(fd, sizeof(struct notes)) == 0 ? mmap(NULL, sizeof(struct notes), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
    if (notes == MAP_FAILED) {
        close(fd);
        return &unshared;
    }
    self.notes_fd = fd;
    return notes;
}

static struct notes *open_notes(void) {
    if (!self.notes) {
        self.notes = share_notes();
        self.notes->owner = getpid();
    }
    return self.notes;
}

struct notes *keeper_notes(void) {
    pthread_mutex_lock(&keeper_lock);
    struct notes *notes = open_notes();
    pthread_mutex_unlock(&keeper_lock);
    return notes;
}

static pid_t spawn_keeper(int lifeline, int notes) {
    pid_t keeper = 0;
    posix_spawn_file_actions_t files;
    posix_spawnattr_t manner;
    sigset_t none, usual;
    sigemptyset(&none);
    sigfillset(&usual);
    if (posix_spawn_file_actions_init(&files) != 0) return 0;
    if (posix_spawnattr_init(&manner) == 0) {
        for (int fd = 0; fd < LIFELINE; fd++) posix_spawn_file_actions_addopen(&files, fd, "/dev/null", O_RDWR, 0);
        posix_spawn_file_actions_adddup2(&files, lifeline, LIFELINE);
        posix_spawn_file_actions_adddup2(&files, notes, NOTES);
        posix_spawn_file_actions_addclosefrom_np(&files, NOTES + 1);
        posix_spawnattr_setflags(&manner, POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
        posix_spawnattr_setsigmask(&manner, &none);
        posix_spawnattr_setsigdefault(&manner, &usual);
        if (posix_spawn(&keeper, "/proc/self/exe", &files, &manner, (char *[]){KEEPER_NAME, NULL}, environ) != 0) keeper = 0;
        posix_spawnattr_destroy(&manner);
    }
    posix_spawn_file_actions_destroy(&files);
    return keeper;
}

static bool has_keeper(void) { return self.keeper > 0 && waitpid(self.keeper, NULL, WNOHANG) == 0; }

static void hire_keeper(void) {
    open_notes();
    if (self.is_over || self.notes_fd < 0 || has_keeper()) return;
    if (self.lifeline >= 0) close(self.lifeline);
    self.lifeline = -1;
    self.keeper = 0;
    int ends[2];
    if (pipe2(ends, O_CLOEXEC) != 0) return;
    int far_end = fcntl(ends[0], F_DUPFD_CLOEXEC, FIRST_SPARE_FD);
    int notes = fcntl(self.notes_fd, F_DUPFD_CLOEXEC, FIRST_SPARE_FD);
    self.keeper = far_end >= 0 && notes >= 0 ? spawn_keeper(far_end, notes) : 0;
    if (far_end >= 0) close(far_end);
    if (notes >= 0) close(notes);
    close(ends[0]);
    if (self.keeper > 0) self.lifeline = ends[1];
    else close(ends[1]);
}

void keeper_begin(void) {
    pthread_mutex_lock(&keeper_lock);
    hire_keeper();
    pthread_mutex_unlock(&keeper_lock);
}

void keeper_end(void) {
    pthread_mutex_lock(&keeper_lock);
    self.is_over = true;
    if (self.lifeline >= 0) close(self.lifeline);
    self.lifeline = -1;
    uint64_t begun = now_ns();
    bool will_be_quick = self.notes && !holds_anything(self.notes) && !has_bindings(self.notes);
    while (will_be_quick && has_keeper() && now_ns() - begun < LEAVE_PATIENCE_NS) nanosleep(&(struct timespec){.tv_nsec = 1000000}, NULL);
    pthread_mutex_unlock(&keeper_lock);
}
