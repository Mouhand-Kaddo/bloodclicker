#include "permission.h"
#include "ei.h"
#include "patience.h"
#include "portal.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define REMOTE "org.freedesktop.portal.RemoteDesktop"
#define KEYBOARD_AND_POINTER 3u
#define POINTER 2u
#define UNTIL_TAKEN_BACK 2u
#define FIRST_VERSION_WITH_EI 2u
#define MILLISECOND 1000000ull
#define LOOK_AGAIN_NS (2000 * MILLISECOND)
#define DEVICE_PATIENCE_NS (5000 * MILLISECOND)
#define LATE_DEVICE_NS (1000 * MILLISECOND)
#define SETTLE_PATIENCE_NS (1000 * MILLISECOND)
#define SIGNAL_LOOK_NS (100 * MILLISECOND)
#define LOOK_MS 250
#define TOKEN_BYTES 256

enum state { UNKNOWN, IMPOSSIBLE, NOT_ASKED, ASKING, GIVEN, REFUSED, LOST };

static pthread_mutex_t permission_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;

static struct {
    enum state state;
    uint64_t looked_ns;
} self;

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static void wait_for_change(uint64_t patience_ns) {
    uint64_t until = now_ns() + patience_ns;
    struct timespec at = {.tv_sec = (time_t)(until / 1000000000ull), .tv_nsec = (long)(until % 1000000000ull)};
    pthread_cond_clockwait(&changed, &permission_lock, CLOCK_MONOTONIC, &at);
}

static void become(enum state state) {
    pthread_mutex_lock(&permission_lock);
    self.state = state;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&permission_lock);
}

static bool settings_folder(char *path, size_t size, bool make) {
    const char *base = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    bool has_base = base && *base == '/';
    if (!has_base && (!home || *home != '/')) return false;
    int written = has_base ? snprintf(path, size, "%s", base) : snprintf(path, size, "%s/.config", home);
    if (written < 0 || (size_t)written >= size) return false;
    if (make) mkdir(path, 0700);
    int added = snprintf(path + written, size - (size_t)written, "/bloodclicker");
    if (added < 0 || (size_t)added >= size - (size_t)written) return false;
    if (make) mkdir(path, 0700);
    return true;
}

static int open_settings_folder(bool make) {
    char path[4096];
    return settings_folder(path, sizeof path, make) ? open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC) : -1;
}

static void recall_token(char token[TOKEN_BYTES]) {
    *token = 0;
    int folder = open_settings_folder(false);
    int file = folder >= 0 ? openat(folder, "desktop-permission", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK) : -1;
    ssize_t size = file >= 0 ? read(file, token, TOKEN_BYTES - 1) : 0;
    token[size > 0 ? size : 0] = 0;
    for (const char *at = token; *at; at++)
        if (*at < '!' || *at > '~') *token = 0;
    if (file >= 0) close(file);
    if (folder >= 0) close(folder);
}

static void remember_token(const char *token) {
    int folder = open_settings_folder(*token != 0);
    if (folder < 0) return;
    unlinkat(folder, "desktop-permission.new", 0);
    int file = *token ? openat(folder, "desktop-permission.new", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600) : -1;
    bool is_written = file >= 0 && write(file, token, strlen(token)) == (ssize_t)strlen(token);
    if (file >= 0) is_written = close(file) == 0 && is_written;
    if (is_written) renameat(folder, "desktop-permission.new", folder, "desktop-permission");
    else unlinkat(folder, "desktop-permission", 0);
    close(folder);
}

static bool select_devices(struct bus *bus, const char *session) {
    char token[TOKEN_BYTES];
    recall_token(token);
    struct packet body = {0};
    struct reader results;
    struct request request = portal_new_request(bus);
    put_text(&body, session);
    size_t options = begin_array(&body, 8);
    put_text_option(&body, "handle_token", request.token);
    put_u32_option(&body, "types", KEYBOARD_AND_POINTER);
    put_u32_option(&body, "persist_mode", UNTIL_TAKEN_BACK);
    if (*token) put_text_option(&body, "restore_token", token);
    end_array(&body, options, 8);
    uint32_t answer = portal_ask(bus, REMOTE, "SelectDevices", "oa{sv}", &body, &request, &results);
    drop_packet(&body);
    return answer == PORTAL_YES;
}

static uint32_t start_session(struct bus *bus, const char *session) {
    struct packet body = {0};
    struct reader results;
    struct request request = portal_new_request(bus);
    put_text(&body, session);
    put_text(&body, "");
    size_t options = begin_array(&body, 8);
    put_text_option(&body, "handle_token", request.token);
    end_array(&body, options, 8);
    uint32_t answer = portal_ask(bus, REMOTE, "Start", "osa{sv}", &body, &request, &results);
    drop_packet(&body);
    if (answer != PORTAL_YES) return answer;
    char token[TOKEN_BYTES] = "";
    uint32_t devices = 0;
    find_text_option(results, "restore_token", token, sizeof token);
    remember_token(token);
    return find_u32_option(results, "devices", &devices) && devices & POINTER ? PORTAL_YES : PORTAL_NO;
}

static int connect_to_ei(struct bus *bus, const char *session) {
    struct packet body = {0};
    struct heard reply;
    put_text(&body, session);
    end_array(&body, begin_array(&body, 8), 8);
    bool is_connected = bus_ask(bus, (struct call){PORTAL, PORTAL_PATH, REMOTE, "ConnectToEIS", "oa{sv}"}, &body, &reply, (int)(DEVICE_PATIENCE_NS / MILLISECOND));
    drop_packet(&body);
    int fd = bus_take_fd(bus);
    if (is_connected || fd < 0) return fd;
    close(fd);
    return -1;
}

static bool is_still_open(struct bus *bus) {
    struct heard heard;
    enum bus_news news;
    while ((news = bus_hear(bus, &heard, 0)) == BUS_HEARD) continue;
    return news != BUS_GONE && !bus->is_deserted;
}

static void keep_open(struct bus *bus) {
    uint64_t begun = now_ns();
    bool is_open = true;
    while (is_open) {
        pthread_mutex_lock(&permission_lock);
        is_open = ei_hear();
        uint64_t waited = now_ns() - begun;
        bool is_ready = ei_is_whole() || (waited > LATE_DEVICE_NS && ei_can_click());
        if (is_open && is_ready && self.state == ASKING) self.state = GIVEN;
        if (self.state == ASKING && waited > DEVICE_PATIENCE_NS) is_open = false;
        int fd = ei_fd();
        pthread_cond_broadcast(&changed);
        pthread_mutex_unlock(&permission_lock);
        if (!is_open || !is_still_open(bus)) break;
        struct pollfd sources[] = {{.fd = fd, .events = POLLIN}, {.fd = bus->fd, .events = POLLIN}};
        poll(sources, 2, LOOK_MS);
    }
    pthread_mutex_lock(&permission_lock);
    ei_end();
    pthread_mutex_unlock(&permission_lock);
}

static int wait_for_turn(void) {
    int folder = open_settings_folder(true);
    while (folder >= 0 && flock(folder, LOCK_EX) != 0 && errno == EINTR) continue;
    return folder;
}

static enum state use_permission(struct bus *bus) {
    char session[200] = "";
    if (!bus_open(bus)) return LOST;
    portal_register(bus);
    if (!portal_create_session(bus, REMOTE, session, sizeof session)) return LOST;
    int turn = wait_for_turn();
    uint32_t answer = select_devices(bus, session) ? start_session(bus, session) : PORTAL_FAILED;
    if (turn >= 0) close(turn);
    if (answer != PORTAL_YES) {
        portal_close_session(bus, session);
        return answer == PORTAL_NO ? REFUSED : LOST;
    }
    int fd = connect_to_ei(bus, session);
    pthread_mutex_lock(&permission_lock);
    bool has_begun = ei_begin(fd);
    pthread_mutex_unlock(&permission_lock);
    if (has_begun) keep_open(bus);
    portal_close_session(bus, session);
    return LOST;
}

static void *hold_permission(void *unused) {
    struct bus bus;
    enum state state = use_permission(&bus);
    bus_close(&bus);
    become(state);
    return unused;
}

static void begin_asking(void) {
    sigset_t all, before;
    pthread_t thread;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &before);
    self.state = pthread_create(&thread, NULL, hold_permission, NULL) == 0 ? ASKING : LOST;
    pthread_sigmask(SIG_SETMASK, &before, NULL);
    if (self.state == ASKING) pthread_detach(thread);
}

static bool is_offered(void) {
    struct bus bus;
    bool offers = bus_open(&bus) && (portal_number(&bus, REMOTE, "AvailableDeviceTypes") & POINTER) && portal_number(&bus, REMOTE, "version") >= FIRST_VERSION_WITH_EI;
    bus_close(&bus);
    return offers;
}

bool permission_is_possible(void) {
    pthread_mutex_lock(&permission_lock);
    bool is_unclear = self.state == UNKNOWN || (self.state == IMPOSSIBLE && now_ns() - self.looked_ns > LOOK_AGAIN_NS);
    if (is_unclear) {
        self.state = is_offered() ? NOT_ASKED : IMPOSSIBLE;
        self.looked_ns = now_ns();
    }
    bool is_possible = self.state != IMPOSSIBLE && self.state != REFUSED;
    pthread_mutex_unlock(&permission_lock);
    return is_possible;
}

bool permission_was_refused(void) {
    pthread_mutex_lock(&permission_lock);
    bool was_refused = self.state == REFUSED;
    pthread_mutex_unlock(&permission_lock);
    return was_refused;
}

void permission_ask(bool anew) {
    pthread_mutex_lock(&permission_lock);
    if (self.state == NOT_ASKED || (anew && self.state == LOST)) begin_asking();
    patience_begin();
    while (self.state == ASKING && !patience_is_over()) wait_for_change(SIGNAL_LOOK_NS);
    pthread_mutex_unlock(&permission_lock);
}

bool permission_is_given(void) {
    pthread_mutex_lock(&permission_lock);
    bool is_given = self.state == GIVEN;
    pthread_mutex_unlock(&permission_lock);
    return is_given;
}

bool permission_press_button(uint32_t code, bool down) {
    pthread_mutex_lock(&permission_lock);
    bool is_sent = self.state == GIVEN && ei_press_button(code, down);
    pthread_mutex_unlock(&permission_lock);
    return is_sent;
}

bool permission_press_key(uint32_t code, bool down) {
    pthread_mutex_lock(&permission_lock);
    bool is_sent = self.state == GIVEN && ei_press_key(code, down);
    pthread_mutex_unlock(&permission_lock);
    return is_sent;
}

bool permission_point_at(int32_t x, int32_t y) {
    pthread_mutex_lock(&permission_lock);
    bool is_sent = self.state == GIVEN && ei_point_at(x, y);
    pthread_mutex_unlock(&permission_lock);
    return is_sent;
}

void permission_settle(void) {
    pthread_mutex_lock(&permission_lock);
    uint64_t begun = now_ns();
    uint64_t asked = self.state == GIVEN ? ei_ask_settled() : 0;
    while (asked && self.state == GIVEN && !ei_has_settled(asked) && now_ns() - begun < SETTLE_PATIENCE_NS) wait_for_change(SIGNAL_LOOK_NS);
    pthread_mutex_unlock(&permission_lock);
}
