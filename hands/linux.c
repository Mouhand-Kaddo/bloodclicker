#include "linux.h"
#include "ears.h"
#include "keeper.h"
#include "patience.h"
#include "permission.h"
#include "program.h"
#include "shortcuts.h"
#include "wayland.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>
#include <xcb/xcb.h>
#include <xcb/xcbext.h>
#include <xcb/xtest.h>

#define DEVICE_NAME "Bloodclicker"
#define FIRST_KEYS 0xfffffffeull
#define MAX_DEVICES 1024
#define CODES (KEY_MAX + 1)
#define KEY_BYTES (CODES / 8)
#define X_KEY_OFFSET 8
#define X_BACK_BUTTON 8
#define X_FORWARD_BUTTON 9
#define X_QUERY_DEVICE_POINTER 40
#define X_MAIN_POINTER 2
#define X_SELECT_EVENTS 46
#define X_QUERY_INPUT_VERSION 47
#define X_GENERIC_EVENT 35
#define X_RAW_KEY_PRESS 13
#define X_RAW_BUTTON_PRESS 15
#define X_ALL_MAIN_DEVICES 1
#define FIRST_BUTTON BTN_LEFT
#define LAST_BUTTON BTN_EXTRA
#define X_QUERY_RANDR 0
#define X_GET_MONITORS 42
#define RANDR_MAJOR 1
#define RANDR_WITH_MONITORS 5
#define RESCAN_NS 1000000000ull
#define TEND_NS 100000000ull
#define FOCUS_AGE_NS 2000000ull
#define STATE_AGE_NS 1000000ull
#define SHORTEST_PRESS_NS 40000000ull
#define DEVICE_READY_NS 300000000l
#define LISTENER_PATIENCE_NS 5000000000ull
#define LISTENER_LOOK_NS 20000000l

struct device {
    bool open;
    bool keyboard;
    bool is_behind;
    bool is_hidden_keyboard;
    int fd;
    struct timespec judged;
    uint8_t held[KEY_BYTES];
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static sem_t noticed;
static atomic_uint noticed_signals;
static const int LEAVING_SIGNALS[] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGPIPE};
static const int PAUSING_SIGNALS[] = {SIGTSTP, SIGTTIN, SIGTTOU};
static xcb_extension_t xinput = {.name = "XInputExtension"};
static xcb_extension_t randr = {.name = "RANDR"};

static struct {
    bool ready;
    bool leaving;
    bool wayland;
    bool xtest;
    bool lost_xtest;
    xcb_connection_t *x;
    xcb_window_t root;
    xcb_atom_t pid_atom;
    bool knows_side_buttons;
    uint8_t button_meanings[256];
    int button_count;
    struct area desktop;
    struct area screens[MAX_SCREENS];
    int screen_count;
    bool knows_monitors;
    uint64_t tended_ns;
    int buttons;
    int pointer;
    int pointer_width;
    int pointer_height;
    int32_t pointed_x;
    int32_t pointed_y;
    struct device devices[MAX_DEVICES];
    int device_end;
    bool has_hidden_keyboard;
    uint64_t scanned_ns;
    uint64_t state_ns;
    uint64_t focus_ns;
    bool has_focus;
    bool start_key_leaves_desktop;
    uint8_t keys[KEY_BYTES];
    uint64_t seen_ns[CODES];
    bool pressed_by_us[CODES];
    struct notes *notes;
    int nudges;
    struct timespec nudged;
} self = {.buttons = -1, .pointer = -1, .nudges = -1};

_Static_assert(CODES == KEPT_CODES, "every code can be noted");

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static bool same_time(struct timespec a, struct timespec b) {
    return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
}

static bool is_set(const char *name) {
    const char *value = getenv(name);
    return value && *value;
}

static bool has_bit(const uint8_t *bits, unsigned code) {
    return code < CODES && (bits[code / 8] >> (code % 8) & 1);
}

static void set_bit(uint8_t *bits, unsigned code) {
    bits[code / 8] |= (uint8_t)(1u << (code % 8));
}

static bool is_button(uint32_t code) {
    return code >= FIRST_BUTTON && code <= LAST_BUTTON;
}

static int32_t nearest(int64_t value, int32_t least, int32_t most) { return (int32_t)(value < least ? least : value > most ? most : value); }

static bool on_x11(void) {
    return self.x && !self.wayland;
}

static bool needs_permission(void) {
    return self.wayland && self.buttons < 0 && !wayland_clicks();
}

static bool nudge_path(char *path, size_t size) {
    const char *folder = getenv("XDG_RUNTIME_DIR");
    if (!folder || *folder != '/') return false;
    int written = snprintf(path, size, "%s/bloodclicker.toggle", folder);
    return written > 0 && (size_t)written < size;
}

static int finish_device(int fd) {
    struct uinput_setup setup = {.id = {.bustype = BUS_VIRTUAL, .vendor = 0x1209, .product = 0xb10d, .version = 1}, .name = DEVICE_NAME};
    if (ioctl(fd, UI_DEV_SETUP, &setup) == 0 && ioctl(fd, UI_DEV_CREATE) == 0) return fd;
    close(fd);
    return -1;
}

static int make_buttons(void) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_EVBIT, EV_REL);
    ioctl(fd, UI_SET_RELBIT, REL_X);
    ioctl(fd, UI_SET_RELBIT, REL_Y);
    for (int code = KEY_ESC; code <= KEY_COMPOSE; code++) ioctl(fd, UI_SET_KEYBIT, code);
    for (int code = KEY_F13; code <= KEY_F24; code++) ioctl(fd, UI_SET_KEYBIT, code);
    for (int code = FIRST_BUTTON; code <= LAST_BUTTON; code++) ioctl(fd, UI_SET_KEYBIT, code);
    return finish_device(fd);
}

static int make_pointer(int width, int height) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    for (int code = FIRST_BUTTON; code <= LAST_BUTTON; code++) ioctl(fd, UI_SET_KEYBIT, code);
    ioctl(fd, UI_SET_EVBIT, EV_ABS);
    struct uinput_abs_setup across = {.code = ABS_X, .absinfo = {.maximum = width - 1}};
    struct uinput_abs_setup down = {.code = ABS_Y, .absinfo = {.maximum = height - 1}};
    ioctl(fd, UI_ABS_SETUP, &across);
    ioctl(fd, UI_ABS_SETUP, &down);
    return finish_device(fd);
}

static void read_button_meanings(void) {
    xcb_get_pointer_mapping_reply_t *mapping = xcb_get_pointer_mapping_reply(self.x, xcb_get_pointer_mapping(self.x), NULL);
    self.button_count = mapping ? xcb_get_pointer_mapping_map_length(mapping) : 0;
    if (mapping) memcpy(self.button_meanings, xcb_get_pointer_mapping_map(mapping), (size_t)self.button_count);
    free(mapping);
}

static void note_press(uint32_t code, uint64_t at_ns) {
    if (code < CODES && !self.pressed_by_us[code]) self.seen_ns[code] = at_ns;
}

static uint32_t code_of_x_button(uint32_t button) {
    switch (button <= (uint32_t)self.button_count && button ? self.button_meanings[button - 1] : 0) {
        case XCB_BUTTON_INDEX_1: return BTN_LEFT;
        case XCB_BUTTON_INDEX_2: return BTN_MIDDLE;
        case XCB_BUTTON_INDEX_3: return BTN_RIGHT;
        case X_BACK_BUTTON: return BTN_SIDE;
        case X_FORWARD_BUTTON: return BTN_EXTRA;
        default: return CODES;
    }
}

static void note_x_press(const xcb_ge_generic_event_t *event) {
    struct {
        uint8_t type;
        uint8_t extension;
        uint16_t sequence;
        uint32_t length;
        uint16_t kind;
        uint16_t device;
        uint32_t time;
        uint32_t detail;
    } raw;
    memcpy(&raw, event, sizeof raw);
    if (raw.kind == X_RAW_KEY_PRESS) note_press(raw.detail - X_KEY_OFFSET, now_ns());
    if (raw.kind == X_RAW_BUTTON_PRESS) note_press(code_of_x_button(raw.detail), now_ns());
}

static void watch_x_presses(void) {
    static const xcb_protocol_request_t ask_version = {.count = 2, .ext = &xinput, .opcode = X_QUERY_INPUT_VERSION};
    static const xcb_protocol_request_t select = {.count = 2, .ext = &xinput, .opcode = X_SELECT_EVENTS, .isvoid = 1};
    struct {
        uint32_t header;
        uint16_t major;
        uint16_t minor;
    } version = {.major = 2, .minor = 2};
    struct iovec parts[4] = {[2] = {.iov_base = &version, .iov_len = sizeof version}};
    void *reply = xcb_wait_for_reply(self.x, xcb_send_request(self.x, XCB_REQUEST_CHECKED, parts + 2, &ask_version), NULL);
    if (!reply) return;
    free(reply);
    struct {
        uint32_t header;
        uint32_t window;
        uint16_t mask_count;
        uint16_t unused;
        uint16_t device;
        uint16_t mask_words;
        uint32_t mask;
    } wanted = {.window = self.root, .mask_count = 1, .device = X_ALL_MAIN_DEVICES, .mask_words = 1, .mask = 1u << X_RAW_KEY_PRESS | 1u << X_RAW_BUTTON_PRESS};
    struct iovec asked[4] = {[2] = {.iov_base = &wanted, .iov_len = sizeof wanted}};
    xcb_send_request(self.x, 0, asked + 2, &select);
}

static void read_x_events(void) {
    bool buttons_changed = false;
    for (xcb_generic_event_t *event; (event = xcb_poll_for_event(self.x)); free(event)) {
        bool mapping = (event->response_type & 0x7f) == XCB_MAPPING_NOTIFY;
        if (event->response_type == X_GENERIC_EVENT) note_x_press((const xcb_ge_generic_event_t *)event);
        if (mapping && ((xcb_mapping_notify_event_t *)event)->request == XCB_MAPPING_POINTER) buttons_changed = true;
    }
    if (buttons_changed) read_button_meanings();
}

static bool has_monitors(void) {
    static const xcb_protocol_request_t shape = {.count = 2, .ext = &randr, .opcode = X_QUERY_RANDR};
    const xcb_query_extension_reply_t *facts = xcb_get_extension_data(self.x, &randr);
    if (!facts || !facts->present) return false;
    struct {
        uint32_t header;
        uint32_t major;
        uint32_t minor;
    } request = {.major = RANDR_MAJOR, .minor = RANDR_WITH_MONITORS};
    struct iovec parts[4] = {[2] = {.iov_base = &request, .iov_len = sizeof request}};
    struct {
        uint32_t header[2];
        uint32_t major;
        uint32_t minor;
    } *reply = xcb_wait_for_reply(self.x, xcb_send_request(self.x, XCB_REQUEST_CHECKED, parts + 2, &shape), NULL);
    bool has = reply && (reply->major > RANDR_MAJOR || (reply->major == RANDR_MAJOR && reply->minor >= RANDR_WITH_MONITORS));
    free(reply);
    return has;
}

static int read_monitors(struct area *screens, int room) {
    static const xcb_protocol_request_t shape = {.count = 2, .ext = &randr, .opcode = X_GET_MONITORS};
    struct {
        uint32_t header;
        uint32_t window;
        uint8_t only_active;
        uint8_t unused[3];
    } request = {.window = self.root, .only_active = 1};
    struct monitor {
        uint32_t name;
        uint8_t primary;
        uint8_t automatic;
        uint16_t output_count;
        int16_t x;
        int16_t y;
        uint16_t width;
        uint16_t height;
        uint32_t millimetres[2];
    };
    struct iovec parts[4] = {[2] = {.iov_base = &request, .iov_len = sizeof request}};
    struct {
        uint32_t header;
        uint32_t words;
        uint32_t timestamp;
        uint32_t count;
        uint32_t rest[4];
    } *reply = xcb_wait_for_reply(self.x, xcb_send_request(self.x, XCB_REQUEST_CHECKED, parts + 2, &shape), NULL);
    if (!reply) return 0;
    const uint8_t *at = (const uint8_t *)(reply + 1), *end = at + (size_t)reply->words * 4;
    int count = 0;
    for (uint32_t i = 0; i < reply->count && count < room && (size_t)(end - at) >= sizeof(struct monitor); i++) {
        struct monitor monitor;
        memcpy(&monitor, at, sizeof monitor);
        size_t size = sizeof monitor + (size_t)monitor.output_count * 4;
        if (size > (size_t)(end - at)) break;
        at += size;
        if (monitor.width && monitor.height) screens[count++] = (struct area){monitor.x, monitor.y, monitor.x + monitor.width, monitor.y + monitor.height};
    }
    free(reply);
    return count;
}

static void open_x(void) {
    int preferred = 0;
    xcb_connection_t *x = xcb_connect(NULL, &preferred);
    if (xcb_connection_has_error(x)) {
        xcb_disconnect(x);
        return;
    }
    xcb_screen_iterator_t screens = xcb_setup_roots_iterator(xcb_get_setup(x));
    while (preferred-- > 0 && screens.rem > 1) xcb_screen_next(&screens);
    self.x = x;
    self.root = screens.data->root;
    if (self.wayland) return;
    uint32_t proof_of_life = xcb_generate_id(x);
    xcb_create_pixmap(x, 1, proof_of_life, self.root, 1, 1);
    self.notes->x_proof_of_life = proof_of_life;
    const xcb_query_extension_reply_t *test = xcb_get_extension_data(x, &xcb_test_id);
    const xcb_query_extension_reply_t *input = xcb_get_extension_data(x, &xinput);
    self.xtest = test && test->present;
    self.knows_side_buttons = input && input->present;
    xcb_intern_atom_reply_t *atom = xcb_intern_atom_reply(x, xcb_intern_atom(x, 0, 11, "_NET_WM_PID"), NULL);
    if (atom) self.pid_atom = atom->atom;
    free(atom);
    read_button_meanings();
    self.knows_monitors = has_monitors();
    if (self.knows_side_buttons) watch_x_presses();
}

static void measure_desktop(void) {
    if (self.x && xcb_connection_has_error(self.x)) {
        xcb_disconnect(self.x);
        self.x = NULL;
        self.lost_xtest |= self.xtest;
        self.xtest = false;
    }
    if (self.wayland && wayland_open()) {
        ears_open(wayland_server());
        wayland_tend();
        int count = wayland_screens(self.screens, MAX_SCREENS);
        if (count > 0) self.screen_count = count;
        if (wayland_area(&self.desktop)) return;
    }
    if (!self.x && is_set("DISPLAY")) open_x();
    if (!self.x) return;
    xcb_get_geometry_reply_t *root = xcb_get_geometry_reply(self.x, xcb_get_geometry(self.x, self.root), NULL);
    if (root) {
        self.desktop = (struct area){.right = root->width, .bottom = root->height};
        int count = self.knows_monitors ? read_monitors(self.screens, MAX_SCREENS) : 0;
        if (count == 0) self.screens[0] = self.desktop;
        self.screen_count = count > 0 ? count : 1;
    }
    free(root);
}

static void make_devices(void) {
    if (self.xtest || self.lost_xtest || self.leaving || wayland_clicks()) return;
    int width = self.desktop.right - self.desktop.left;
    int height = self.desktop.bottom - self.desktop.top;
    bool made = false;
    if (self.buttons < 0) {
        self.buttons = make_buttons();
        made = self.buttons >= 0;
    }
    bool fits = self.pointer >= 0 && self.pointer_width == width && self.pointer_height == height;
    if (self.buttons >= 0 && width > 0 && !fits) {
        if (self.pointer >= 0) close(self.pointer);
        self.pointer = make_pointer(width, height);
        self.pointer_width = width;
        self.pointer_height = height;
        self.pointed_x = self.pointed_y = -1;
        made = true;
    }
    if (made) nanosleep(&(struct timespec){.tv_nsec = DEVICE_READY_NS}, NULL);
}

static bool emit(int fd, const struct input_event *events, size_t count) {
    ssize_t size = (ssize_t)(count * sizeof *events);
    return write(fd, events, (size_t)size) == size;
}

static bool point_at(int32_t x, int32_t y) {
    const struct input_event events[] = {
        {.type = EV_ABS, .code = ABS_X, .value = x}, {.type = EV_ABS, .code = ABS_Y, .value = y}, {.type = EV_SYN, .code = SYN_REPORT}};
    return emit(self.pointer, events, 3);
}

static uint8_t x_meaning(uint32_t code) {
    switch (code) {
        case BTN_LEFT: return XCB_BUTTON_INDEX_1;
        case BTN_MIDDLE: return XCB_BUTTON_INDEX_2;
        case BTN_RIGHT: return XCB_BUTTON_INDEX_3;
        case BTN_SIDE: return X_BACK_BUTTON;
        default: return X_FORWARD_BUTTON;
    }
}

static uint8_t x_button(uint32_t code) {
    uint8_t meaning = x_meaning(code);
    for (int i = 0; i < self.button_count; i++)
        if (self.button_meanings[i] == meaning) return (uint8_t)(i + 1);
    return 0;
}

static uint8_t x_detail(uint32_t code) {
    uint32_t detail = is_button(code) ? x_button(code) : code + X_KEY_OFFSET;
    return detail <= xcb_get_setup(self.x)->max_keycode ? (uint8_t)detail : 0;
}

static bool press_on_x(uint32_t code, bool down) {
    bool button = is_button(code);
    uint8_t detail = self.notes->held[code];
    if (detail == 0) return false;
    uint8_t type = button ? (down ? XCB_BUTTON_PRESS : XCB_BUTTON_RELEASE) : (down ? XCB_KEY_PRESS : XCB_KEY_RELEASE);
    xcb_test_fake_input(self.x, type, detail, XCB_CURRENT_TIME, XCB_NONE, 0, 0, 0);
    return xcb_flush(self.x) > 0;
}

static bool press(uint32_t code, bool down) {
    if (code >= CODES) return false;
    if (self.xtest) return press_on_x(code, down);
    if (self.wayland && self.buttons < 0) wayland_open();
    if (wayland_clicks()) return is_button(code) ? wayland_press_button(code, down) : wayland_press_key(code, down);
    if (needs_permission()) return is_button(code) ? permission_press_button(code, down) : permission_press_key(code, down);
    int fd = is_button(code) && self.pointer >= 0 ? self.pointer : self.buttons;
    const struct input_event events[] = {{.type = EV_KEY, .code = (uint16_t)code, .value = down}, {.type = EV_SYN, .code = SYN_REPORT}};
    return fd >= 0 && emit(fd, events, 2);
}

static bool was_let_go_by_desktop(uint32_t code) {
    if (code >= CODES || self.buttons >= 0) return false;
    return self.wayland ? !wayland_clicks() && !permission_is_given() : !self.x || xcb_connection_has_error(self.x);
}

static bool hold(uint32_t code) {
    if (code >= CODES) return false;
    if (self.xtest || wayland_clicks()) keeper_begin();
    self.notes->held[code] = self.xtest ? x_detail(code) : 1;
    self.pressed_by_us[code] = true;
    if (press(code, true)) return true;
    self.notes->held[code] = 0;
    return false;
}

static bool release(uint32_t code) {
    if (code >= CODES) return false;
    if (self.notes->held[code] && !press(code, false) && !was_let_go_by_desktop(code)) return false;
    self.notes->held[code] = 0;
    return true;
}

static void release_everything(void) {
    if (!self.ready) return;
    for (unsigned code = 0; code < CODES; code++) release(code);
    if (self.xtest) free(xcb_get_input_focus_reply(self.x, xcb_get_input_focus(self.x), NULL));
    if (self.wayland) {
        wayland_settle();
        permission_settle();
    }
}

static void let_go(void) {
    self.leaving = true;
    release_everything();
    ears_close();
    shortcuts_close();
    keeper_end();
}

__attribute__((destructor)) static void let_go_at_exit(void) {
    pthread_mutex_lock(&lock);
    let_go();
    pthread_mutex_unlock(&lock);
}

static void note_signal(int signal) {
    int before = errno;
    atomic_fetch_or(&noticed_signals, 1u << signal);
    sem_post(&noticed);
    errno = before;
}

static void take_over(int signal) {
    struct sigaction current;
    struct sigaction wanted = {.sa_handler = note_signal, .sa_flags = SA_RESTART};
    if (sigaction(signal, NULL, &current) == 0 && current.sa_handler == SIG_DFL) sigaction(signal, &wanted, NULL);
}

static void leave_by(int number) {
    pthread_mutex_lock(&lock);
    let_go();
    pthread_mutex_unlock(&lock);
    signal(number, SIG_DFL);
    kill(getpid(), number);
}

static void pause_by(int number) {
    sigset_t only;
    sigemptyset(&only);
    sigaddset(&only, number);
    pthread_mutex_lock(&lock);
    release_everything();
    signal(number, SIG_DFL);
    pthread_sigmask(SIG_UNBLOCK, &only, NULL);
    raise(number);
    pthread_sigmask(SIG_BLOCK, &only, NULL);
    take_over(number);
    pthread_mutex_unlock(&lock);
}

static int first_of(unsigned signals, const int *wanted, size_t count) {
    for (size_t i = 0; i < count; i++)
        if (signals & 1u << wanted[i]) return wanted[i];
    return 0;
}

static void *let_go_at_signals(void *unused) {
    while (true) {
        while (sem_wait(&noticed) != 0) continue;
        unsigned signals = atomic_exchange(&noticed_signals, 0);
        int leaving = first_of(signals, LEAVING_SIGNALS, sizeof LEAVING_SIGNALS / sizeof *LEAVING_SIGNALS);
        int pausing = first_of(signals, PAUSING_SIGNALS, sizeof PAUSING_SIGNALS / sizeof *PAUSING_SIGNALS);
        if (leaving) {
            leave_by(leaving);
            return unused;
        }
        if (pausing) pause_by(pausing);
    }
}

static void watch_signals(void) {
    if (sem_init(&noticed, 0, 0) != 0) return;
    sigset_t all, before;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &before);
    pthread_t thread;
    bool watching = pthread_create(&thread, NULL, let_go_at_signals, NULL) == 0;
    pthread_sigmask(SIG_SETMASK, &before, NULL);
    if (!watching) return;
    pthread_detach(thread);
    for (size_t i = 0; i < sizeof LEAVING_SIGNALS / sizeof *LEAVING_SIGNALS; i++) take_over(LEAVING_SIGNALS[i]);
    for (size_t i = 0; i < sizeof PAUSING_SIGNALS / sizeof *PAUSING_SIGNALS; i++) take_over(PAUSING_SIGNALS[i]);
}

static void open_ears(void);

static void get_ready(void) {
    if (self.ready) return;
    self.ready = true;
    self.notes = keeper_notes();
    self.wayland = is_set("WAYLAND_DISPLAY");
    watch_signals();
    measure_desktop();
    make_devices();
    open_ears();
}

static bool read_fact(const char *device, const char *fact, char *text, size_t size) {
    char path[320];
    snprintf(path, sizeof path, "/sys/class/input/%s/device/%s", device, fact);
    FILE *file = fopen(path, "re");
    bool is_read = file && fgets(text, (int)size, file);
    if (file) fclose(file);
    if (is_read) text[strcspn(text, "\n")] = 0;
    return is_read;
}

static bool is_keyboard_of_somebody(const char *device) {
    char title[80], kinds[256];
    if (!read_fact(device, "name", title, sizeof title) || strcmp(title, DEVICE_NAME) == 0) return false;
    if (!read_fact(device, "capabilities/key", kinds, sizeof kinds)) return false;
    const char *last = strrchr(kinds, ' ');
    return (strtoull(last ? last + 1 : kinds, NULL, 16) & FIRST_KEYS) == FIRST_KEYS;
}

static void judge_device(int folder, const char *name, struct device *device) {
    int fd = openat(folder, name, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    device->is_hidden_keyboard = fd < 0 && is_keyboard_of_somebody(name);
    if (fd < 0) return;
    char title[80] = "";
    uint8_t kinds[KEY_BYTES] = {0};
    ioctl(fd, EVIOCGNAME(sizeof title - 1), title);
    bool presses = strcmp(title, DEVICE_NAME) != 0 && ioctl(fd, EVIOCGBIT(EV_KEY, sizeof kinds), kinds) > 0;
    bool useful = false;
    ioctl(fd, EVIOCSCLOCKID, &(int){CLOCK_MONOTONIC});
    for (unsigned code = KEY_ESC; presses && code <= LAST_BUTTON; code++) useful |= (code < BTN_MISC || is_button(code)) && has_bit(kinds, code);
    if (useful) *device = (struct device){.open = true, .is_behind = true, .keyboard = has_bit(kinds, KEY_A), .fd = fd, .judged = device->judged};
    else close(fd);
}

static void scan_devices(void) {
    DIR *folder = opendir("/dev/input");
    if (!folder) return;
    bool has_hidden_keyboard = false;
    for (struct dirent *entry; (entry = readdir(folder));) {
        unsigned number;
        struct stat facts;
        if (sscanf(entry->d_name, "event%u", &number) != 1 || number >= MAX_DEVICES) continue;
        if (fstatat(dirfd(folder), entry->d_name, &facts, 0) != 0) continue;
        struct device *device = &self.devices[number];
        if (device->open) continue;
        if (!same_time(device->judged, facts.st_ctim)) judge_device(dirfd(folder), entry->d_name, device);
        device->judged = facts.st_ctim;
        has_hidden_keyboard |= device->is_hidden_keyboard;
        if (device->open && (int)number >= self.device_end) self.device_end = (int)number + 1;
    }
    closedir(folder);
    self.has_hidden_keyboard = has_hidden_keyboard;
}

static bool read_device(struct device *device) {
    struct input_event events[32];
    ssize_t size;
    while ((size = read(device->fd, events, sizeof events)) > 0) {
        for (size_t at = 0; at < (size_t)size / sizeof *events; at++) {
            const struct input_event *event = &events[at];
            if (event->type == EV_SYN && event->code == SYN_DROPPED) device->is_behind = true;
            if (event->type != EV_KEY || event->code >= CODES) continue;
            uint8_t bit = (uint8_t)(1 << event->code % 8);
            if (event->value) device->held[event->code / 8] |= bit;
            else device->held[event->code / 8] &= (uint8_t)~bit;
            if (event->value == 1) note_press(event->code, (uint64_t)event->input_event_sec * 1000000000ull + (uint64_t)event->input_event_usec * 1000ull);
        }
    }
    if (size == 0 || (errno != EAGAIN && errno != EINTR)) return false;
    if (!device->is_behind) return true;
    memset(device->held, 0, sizeof device->held);
    device->is_behind = false;
    return ioctl(device->fd, EVIOCGKEY(sizeof device->held), device->held) >= 0;
}

static void read_devices(uint64_t now) {
    if (self.scanned_ns == 0 || now - self.scanned_ns > RESCAN_NS) {
        scan_devices();
        self.scanned_ns = now;
    }
    for (int i = 0; i < self.device_end; i++) {
        struct device *device = &self.devices[i];
        if (!device->open) continue;
        if (!read_device(device)) {
            close(device->fd);
            *device = (struct device){0};
            continue;
        }
        for (size_t at = 0; at < KEY_BYTES; at++) self.keys[at] |= device->held[at];
    }
}

static unsigned ask_side_buttons(void) {
    static const xcb_protocol_request_t shape = {.count = 2, .ext = &xinput, .opcode = X_QUERY_DEVICE_POINTER};
    struct {
        uint8_t extension;
        uint8_t opcode;
        uint16_t length;
        uint32_t window;
        uint16_t device;
        uint16_t unused;
    } request = {.window = self.root, .device = X_MAIN_POINTER};
    struct iovec parts[4] = {[2] = {.iov_base = &request, .iov_len = sizeof request}};
    return xcb_send_request(self.x, XCB_REQUEST_CHECKED, parts + 2, &shape);
}

static void read_side_buttons(unsigned asked) {
    struct {
        uint8_t kind;
        uint8_t unused;
        uint16_t sequence;
        uint32_t length;
        uint32_t windows[2];
        int32_t places[4];
        uint8_t same_screen;
        uint8_t unused_too;
        uint16_t button_words;
        uint32_t modifiers[4];
        uint8_t group[4];
        uint32_t buttons;
    } *reply = xcb_wait_for_reply(self.x, asked, NULL);
    if (reply && reply->button_words > 0) {
        if (reply->buttons >> X_BACK_BUTTON & 1) set_bit(self.keys, BTN_SIDE);
        if (reply->buttons >> X_FORWARD_BUTTON & 1) set_bit(self.keys, BTN_EXTRA);
    }
    free(reply);
}

static void read_x(void) {
    read_x_events();
    xcb_query_keymap_cookie_t ask_keys = xcb_query_keymap(self.x);
    xcb_query_pointer_cookie_t ask_pointer = xcb_query_pointer(self.x, self.root);
    unsigned asked = self.knows_side_buttons ? ask_side_buttons() : 0;
    xcb_query_keymap_reply_t *keys = xcb_query_keymap_reply(self.x, ask_keys, NULL);
    xcb_query_pointer_reply_t *pointer = xcb_query_pointer_reply(self.x, ask_pointer, NULL);
    if (asked) read_side_buttons(asked);
    for (unsigned code = X_KEY_OFFSET; keys && code < 256; code++)
        if (keys->keys[code / 8] >> (code % 8) & 1) set_bit(self.keys, code - X_KEY_OFFSET);
    const struct { uint16_t mask; unsigned code; } buttons[] = {
        {XCB_BUTTON_MASK_1, BTN_LEFT}, {XCB_BUTTON_MASK_2, BTN_MIDDLE}, {XCB_BUTTON_MASK_3, BTN_RIGHT}};
    for (size_t i = 0; pointer && i < sizeof buttons / sizeof *buttons; i++)
        if (pointer->mask & buttons[i].mask) set_bit(self.keys, buttons[i].code);
    free(keys);
    free(pointer);
}

static bool hears_a_keyboard(void) {
    if (self.has_hidden_keyboard) return false;
    for (int i = 0; i < self.device_end; i++)
        if (self.devices[i].open && self.devices[i].keyboard) return true;
    return false;
}

static void open_ears(void) {
    if (!self.wayland || ears_hear_keys()) return;
    scan_devices();
    if (!hears_a_keyboard()) shortcuts_open();
}

static bool is_start_key_answered(void) { return !self.wayland || ears_hear_keys() || hears_a_keyboard() || shortcuts_are_answered(); }

static void get_permission(bool anew) {
    bool asks_to_click = needs_permission();
    if (asks_to_click ? !permission_is_possible() || (permission_is_given() && shortcuts_are_answered()) : is_start_key_answered()) return;
    pthread_mutex_unlock(&lock);
    if (shortcuts_wait_for_answer() && asks_to_click && shortcuts_start_key() == KEY_IS_HEARD) permission_ask(anew);
    if (asks_to_click && permission_is_given()) shortcuts_wait_for_answer();
    pthread_mutex_lock(&lock);
}

static enum start_key judge_start_key(void) {
    if (self.start_key_leaves_desktop) return KEY_IS_UNHEARD;
    if (!self.wayland || hears_a_keyboard()) return KEY_IS_HEARD;
    if (ears_hear_keys()) return ears_can_hear_start_key() ? KEY_IS_HEARD : KEY_IS_UNHEARD;
    return shortcuts_start_key();
}

static bool lost_its_ears(void) { return self.wayland && (ears_are_lost() || shortcuts_are_lost()) && !hears_a_keyboard(); }

static bool can_be_stopped(void) {
    if (judge_start_key() != KEY_IS_HEARD) return false;
    if (!lost_its_ears()) return true;
    uint64_t begun = now_ns();
    patience_begin();
    while (lost_its_ears() && now_ns() - begun < LISTENER_PATIENCE_NS && !patience_is_over()) {
        if (ears_are_lost() && wayland_open()) ears_open(wayland_server());
        pthread_mutex_unlock(&lock);
        nanosleep(&(struct timespec){.tv_nsec = LISTENER_LOOK_NS}, NULL);
        pthread_mutex_lock(&lock);
    }
    return !lost_its_ears();
}

uint32_t bloodclicker_powers(void) {
    pthread_mutex_lock(&lock);
    get_ready();
    if (self.wayland) measure_desktop();
    make_devices();
    scan_devices();
    open_ears();
    shortcuts_look_at_start_key();
    bool may_ask = needs_permission() && permission_is_possible();
    bool x11 = on_x11() && !xcb_connection_has_error(self.x);
    uint32_t powers = 0;
    if ((self.xtest && x11) || wayland_clicks() || self.buttons >= 0 || may_ask) powers |= BLOODCLICKER_CLICKS;
    bool hears_any_key = x11 || ears_hear_keys() || hears_a_keyboard();
    if (hears_any_key) powers |= BLOODCLICKER_HEARS_ANY_KEY;
    if (hears_any_key || shortcuts_hear_keys()) powers |= BLOODCLICKER_HEARS_KEYS;
    if (x11 || ears_know_pointer()) powers |= BLOODCLICKER_KNOWS_POINTER;
    if (x11 || wayland_clicks() || self.pointer >= 0 || may_ask) powers |= BLOODCLICKER_MOVES_POINTER;
    if (self.wayland) powers |= BLOODCLICKER_IS_WAYLAND;
    if (needs_permission() && permission_was_refused()) powers |= BLOODCLICKER_WAS_REFUSED;
    static const uint32_t VERDICTS[] = {[KEY_IS_TAKEN] = BLOODCLICKER_KEY_IS_TAKEN, [KEY_IS_UNHEARD] = BLOODCLICKER_KEY_IS_UNHEARD,
        [KEY_IS_DENIED] = BLOODCLICKER_KEY_IS_DENIED, [KEY_IS_MOVED] = BLOODCLICKER_KEY_IS_MOVED,
        [KEY_NEEDS_INSTALL] = BLOODCLICKER_KEY_NEEDS_INSTALL};
    powers |= VERDICTS[judge_start_key()];
    pthread_mutex_unlock(&lock);
    return powers;
}

void bloodclicker_get_ready(void) {
    pthread_mutex_lock(&lock);
    get_ready();
    shortcuts_look_again();
    get_permission(true);
    pthread_mutex_unlock(&lock);
}

int32_t bloodclicker_send(uint32_t code, uint32_t down) {
    pthread_mutex_lock(&lock);
    get_ready();
    bool may_press = down && can_be_stopped();
    if (may_press) get_permission(false);
    may_press = may_press && is_start_key_answered() && judge_start_key() == KEY_IS_HEARD;
    bool sent = !self.leaving && (down ? may_press && hold(code) : release(code));
    pthread_mutex_unlock(&lock);
    return sent;
}

int32_t bloodclicker_move(int32_t x, int32_t y) {
    pthread_mutex_lock(&lock);
    get_ready();
    bool moved = false;
    if (on_x11()) {
        xcb_warp_pointer(self.x, XCB_NONE, self.root, 0, 0, 0, 0, (int16_t)nearest(x, INT16_MIN, INT16_MAX), (int16_t)nearest(y, INT16_MIN, INT16_MAX));
        moved = xcb_flush(self.x) > 0;
    } else if (wayland_clicks()) {
        moved = wayland_point_at(x, y);
        ears_note_move();
    } else if (needs_permission()) {
        get_permission(false);
        moved = permission_point_at(x, y);
    } else if (self.pointer >= 0) {
        x = nearest((int64_t)x - self.desktop.left, 0, self.pointer_width - 1);
        y = nearest((int64_t)y - self.desktop.top, 0, self.pointer_height - 1);
        bool kernel_would_ignore_it = x == self.pointed_x && y == self.pointed_y;
        moved = (!kernel_would_ignore_it || point_at(x > 0 ? x - 1 : 1, y)) && point_at(x, y);
        self.pointed_x = x;
        self.pointed_y = y;
    }
    pthread_mutex_unlock(&lock);
    return moved;
}

int32_t bloodclicker_pointer(int32_t *x, int32_t *y) {
    pthread_mutex_lock(&lock);
    get_ready();
    bool known = false;
    if (on_x11()) {
        xcb_query_pointer_reply_t *at = xcb_query_pointer_reply(self.x, xcb_query_pointer(self.x, self.root), NULL);
        if (at) {
            *x = at->root_x;
            *y = at->root_y;
            known = true;
        }
        free(at);
    } else if (self.wayland) {
        known = ears_pointer(x, y);
    }
    pthread_mutex_unlock(&lock);
    return known;
}

int32_t bloodclicker_is_down(uint32_t code) {
    pthread_mutex_lock(&lock);
    get_ready();
    uint64_t now = now_ns();
    if (self.wayland && now - self.tended_ns > TEND_NS) {
        self.tended_ns = now;
        wayland_tend();
    }
    if (now - self.state_ns > STATE_AGE_NS) {
        bool has_looked_away = now - self.state_ns > SHORTEST_PRESS_NS;
        self.state_ns = now;
        memset(self.keys, 0, sizeof self.keys);
        if (on_x11()) read_x();
        if (has_looked_away) memset(self.seen_ns, 0, sizeof self.seen_ns);
        read_devices(now);
    }
    bool was_just_pressed = code < CODES && self.seen_ns[code] && now < self.seen_ns[code] + SHORTEST_PRESS_NS;
    bool down = was_just_pressed || has_bit(self.keys, code) || (self.wayland && (ears_is_down(code) || shortcuts_is_down(code)));
    pthread_mutex_unlock(&lock);
    return down;
}

int32_t bloodclicker_screens(int32_t *numbers, size_t room) {
    pthread_mutex_lock(&lock);
    get_ready();
    measure_desktop();
    make_devices();
    int32_t count = 0;
    for (; count < self.screen_count && (size_t)count * 4 + 4 <= room; count++) memcpy(numbers + count * 4, &self.screens[count], sizeof *self.screens);
    pthread_mutex_unlock(&lock);
    return count;
}

void bloodclicker_listen_for(uint32_t code, uint32_t modifiers) {
    bool is_f_key = (code >= KEY_F1 && code <= KEY_F10) || code == KEY_F11 || code == KEY_F12;
    pthread_mutex_lock(&lock);
    self.start_key_leaves_desktop = is_f_key && modifiers & SHORTCUT_CTRL && modifiers & SHORTCUT_ALT;
    pthread_mutex_unlock(&lock);
    ears_listen_for(code);
    shortcuts_listen_for(code, modifiers);
}

void bloodclicker_stop_waiting(void) {
    patience_stop();
}

static bool is_ours(xcb_window_t window) {
    xcb_get_property_reply_t *pid = xcb_get_property_reply(
        self.x, xcb_get_property(self.x, 0, window, self.pid_atom, XCB_ATOM_CARDINAL, 0, 1), NULL);
    bool ours = pid && xcb_get_property_value_length(pid) == 4 && runs_this_program((pid_t)*(uint32_t *)xcb_get_property_value(pid));
    free(pid);
    return ours;
}

static bool is_pointer_over_ours(void) {
    for (xcb_window_t window = self.root; window;) {
        xcb_query_pointer_reply_t *at = xcb_query_pointer_reply(self.x, xcb_query_pointer(self.x, window), NULL);
        window = at ? at->child : XCB_NONE;
        free(at);
        if (window && is_ours(window)) return true;
    }
    return false;
}

static bool is_ours_or_inside_ours(xcb_window_t window) {
    while (window && window != self.root) {
        if (is_ours(window)) return true;
        xcb_query_tree_reply_t *place = xcb_query_tree_reply(self.x, xcb_query_tree(self.x, window), NULL);
        window = place ? place->parent : XCB_NONE;
        free(place);
    }
    return false;
}

int32_t bloodclicker_is_over_self(void) {
    pthread_mutex_lock(&lock);
    get_ready();
    bool ours = self.wayland ? ears_is_over_self() : self.x && self.pid_atom && is_pointer_over_ours();
    pthread_mutex_unlock(&lock);
    return ours;
}

int32_t bloodclicker_has_focus(void) {
    pthread_mutex_lock(&lock);
    get_ready();
    uint64_t now = now_ns();
    if (self.wayland) {
        self.has_focus = ears_has_focus();
    } else if (self.x && self.pid_atom && now - self.focus_ns > FOCUS_AGE_NS) {
        self.focus_ns = now;
        xcb_get_input_focus_reply_t *focus = xcb_get_input_focus_reply(self.x, xcb_get_input_focus(self.x), NULL);
        bool follows_pointer = focus && focus->focus == XCB_INPUT_FOCUS_POINTER_ROOT;
        self.has_focus = follows_pointer ? is_pointer_over_ours() : focus && is_ours_or_inside_ours(focus->focus);
        free(focus);
    }
    bool has_focus = self.has_focus;
    pthread_mutex_unlock(&lock);
    return has_focus;
}

static bool is_listening(struct stat *facts) {
    if (self.nudges >= 0 && fstat(self.nudges, facts) == 0 && facts->st_nlink > 0) return true;
    if (self.nudges >= 0) close(self.nudges);
    char path[512];
    self.nudges = nudge_path(path, sizeof path) ? open(path, O_RDONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600) : -1;
    if (self.nudges >= 0 && flock(self.nudges, LOCK_SH) == 0 && fstat(self.nudges, facts) == 0) self.nudged = facts->st_mtim;
    return false;
}

int32_t bloodclicker_was_nudged(void) {
    pthread_mutex_lock(&lock);
    struct stat facts;
    bool nudged = is_listening(&facts) && !same_time(facts.st_mtim, self.nudged);
    if (nudged) self.nudged = facts.st_mtim;
    pthread_mutex_unlock(&lock);
    return nudged;
}

int32_t bloodclicker_nudge(void) {
    char path[512];
    if (!nudge_path(path, sizeof path)) return 0;
    int fd = open(path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return 0;
    bool heard = flock(fd, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK;
    bool told = heard && futimens(fd, NULL) == 0;
    close(fd);
    return told;
}
