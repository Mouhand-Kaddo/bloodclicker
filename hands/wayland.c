#include "wayland.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define PATIENCE_MS 1000
#define FARTHEST (1 << 20)
#define MESSAGE_WORDS 64
#define INBOX_BYTES 65536
#define DISPLAY_ID 1
#define KEYBOARD_CAPABILITY 2
#define KEYMAP_IS_TEXT 1
#define ANY_KEYMAP \
    "xkb_keymap { xkb_keycodes { include \"evdev+aliases(qwerty)\" }; xkb_types { include \"complete\" }; " \
    "xkb_compat { include \"complete\" }; xkb_symbols { include \"pc+us+inet(evdev)\" }; };"

enum { SYNC = 0, GET_REGISTRY = 1, BIND = 0, GET_KEYBOARD = 1, CREATE_DEVICE = 0, GET_XDG_OUTPUT = 1 };
enum { MOVE_TO = 1, BUTTON = 2, FRAME = 4, SET_KEYMAP = 0, KEY = 1, MODIFIERS = 2 };
enum { DISPLAY_ERROR = 0, GLOBAL_ADDED = 0, GLOBAL_REMOVED = 1, CAPABILITIES = 0, KEYMAP = 0, PLACE = 0, SIZE = 1 };

struct message {
    uint32_t words[MESSAGE_WORDS];
    size_t count;
    size_t begun;
};

struct output {
    uint32_t name;
    uint32_t id;
    uint32_t details;
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
};

static struct {
    int fd;
    pid_t server;
    uint32_t last_id;
    uint32_t registry;
    uint32_t awaited;
    uint32_t seat;
    uint32_t capabilities;
    uint32_t pointers;
    uint32_t pointer;
    uint32_t keyboards;
    uint32_t keyboard;
    uint32_t real_keyboard;
    uint32_t details;
    uint32_t modifiers;
    int keymap;
    uint32_t keymap_size;
    int arrived_fd;
    struct output outputs[MAX_SCREENS];
    int output_count;
    _Alignas(uint32_t) uint8_t inbox[INBOX_BYTES];
    size_t unread;
} wire = {.fd = -1, .keymap = -1, .arrived_fd = -1};

static uint32_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)((uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000);
}

int connect_to(const char *path) {
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    if (strlen(path) >= sizeof address.sun_path) return -1;
    strcpy(address.sun_path, path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd >= 0 && connect(fd, (struct sockaddr *)&address, sizeof address) != 0) {
        close(fd);
        fd = -1;
    }
    return fd;
}

pid_t server_of(int fd) {
    struct ucred facts = {0};
    socklen_t size = sizeof facts;
    return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &facts, &size) == 0 ? facts.pid : 0;
}

bool send_whole(int fd, const void *data, size_t size, int attached) {
    const uint8_t *rest = data;
    while (size > 0) {
        union {
            struct cmsghdr header;
            uint8_t space[CMSG_SPACE(sizeof(int))];
        } control = {0};
        struct iovec part = {.iov_base = (void *)rest, .iov_len = size};
        struct msghdr message = {.msg_iov = &part, .msg_iovlen = 1};
        if (attached >= 0) {
            message.msg_control = &control;
            message.msg_controllen = sizeof control;
            control.header = (struct cmsghdr){.cmsg_len = CMSG_LEN(sizeof(int)), .cmsg_level = SOL_SOCKET, .cmsg_type = SCM_RIGHTS};
            memcpy(CMSG_DATA(&control.header), &attached, sizeof attached);
        }
        ssize_t sent = sendmsg(fd, &message, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (sent > 0) {
            rest += sent;
            size -= (size_t)sent;
            attached = -1;
        } else if (errno == EAGAIN) {
            if (poll(&(struct pollfd){.fd = fd, .events = POLLOUT}, 1, PATIENCE_MS) == 0) return false;
        } else if (errno != EINTR) {
            return false;
        }
    }
    return true;
}

static void hang_up(void) {
    if (wire.fd >= 0) close(wire.fd);
    if (wire.keymap >= 0) close(wire.keymap);
    if (wire.arrived_fd >= 0) close(wire.arrived_fd);
    memset(&wire, 0, sizeof wire);
    wire.fd = wire.keymap = wire.arrived_fd = -1;
}

static void begin(struct message *message, uint32_t object, uint32_t opcode) {
    message->begun = message->count;
    message->words[message->count++] = object;
    message->words[message->count++] = opcode;
}

static void put(struct message *message, uint32_t word) {
    message->words[message->count++] = word;
}

static void put_text(struct message *message, const char *text) {
    size_t size = strlen(text) + 1;
    put(message, (uint32_t)size);
    message->words[message->count + (size - 1) / 4] = 0;
    memcpy(&message->words[message->count], text, size);
    message->count += (size + 3) / 4;
}

static void finish(struct message *message) {
    message->words[message->begun + 1] |= (uint32_t)((message->count - message->begun) * 4) << 16;
}

static bool send_message(const struct message *message, int attached) {
    if (wire.fd < 0) return false;
    if (send_whole(wire.fd, message->words, message->count * 4, attached)) return true;
    hang_up();
    return false;
}

static bool request(uint32_t object, uint32_t opcode, int attached, size_t count, const uint32_t *arguments) {
    struct message message = {0};
    begin(&message, object, opcode);
    for (size_t i = 0; i < count; i++) put(&message, arguments[i]);
    finish(&message);
    return send_message(&message, attached);
}

static uint32_t bind_global(uint32_t name, const char *interface, uint32_t version) {
    struct message message = {0};
    uint32_t id = ++wire.last_id;
    begin(&message, wire.registry, BIND);
    put(&message, name);
    put_text(&message, interface);
    put(&message, version);
    put(&message, id);
    finish(&message);
    return send_message(&message, -1) ? id : 0;
}

static void ask_details(struct output *output) {
    if (!wire.details || output->details || !output->id) return;
    output->details = ++wire.last_id;
    request(wire.details, GET_XDG_OUTPUT, -1, 2, (uint32_t[]){output->details, output->id});
}

static void meet_global(uint32_t name, const char *interface) {
    if (strcmp(interface, "wl_seat") == 0 && !wire.seat) wire.seat = bind_global(name, interface, 1);
    if (strcmp(interface, "zwlr_virtual_pointer_manager_v1") == 0) wire.pointers = bind_global(name, interface, 1);
    if (strcmp(interface, "zwp_virtual_keyboard_manager_v1") == 0) wire.keyboards = bind_global(name, interface, 1);
    if (strcmp(interface, "zxdg_output_manager_v1") == 0) wire.details = bind_global(name, interface, 1);
    if (strcmp(interface, "wl_output") == 0 && wire.output_count < MAX_SCREENS)
        wire.outputs[wire.output_count++] = (struct output){.name = name, .id = bind_global(name, interface, 1)};
    for (int i = 0; i < wire.output_count; i++) ask_details(&wire.outputs[i]);
}

static void forget_global(uint32_t name) {
    for (int i = 0; i < wire.output_count; i++)
        if (wire.outputs[i].name == name) wire.outputs[i] = wire.outputs[--wire.output_count];
}

static void hear_output(uint32_t object, uint32_t opcode, const uint32_t *words) {
    for (int i = 0; i < wire.output_count; i++) {
        struct output *output = &wire.outputs[i];
        if (output->details != object) continue;
        if (opcode == PLACE) {
            output->x = (int32_t)words[0];
            output->y = (int32_t)words[1];
        } else if (opcode == SIZE) {
            output->width = (int32_t)words[0];
            output->height = (int32_t)words[1];
        }
    }
}

static bool hear(uint32_t object, uint32_t opcode, const uint32_t *words, size_t count) {
    if (object == DISPLAY_ID) return opcode != DISPLAY_ERROR;
    if (object == wire.registry && opcode == GLOBAL_ADDED && count > 3) meet_global(words[0], (const char *)&words[2]);
    else if (object == wire.registry && opcode == GLOBAL_REMOVED && count > 0) forget_global(words[0]);
    else if (object == wire.awaited) wire.awaited = 0;
    else if (object == wire.seat && opcode == CAPABILITIES && count > 0) wire.capabilities = words[0];
    else if (object == wire.real_keyboard && opcode == KEYMAP && count > 1) {
        if (wire.keymap >= 0) close(wire.keymap);
        wire.keymap = wire.arrived_fd;
        wire.keymap_size = words[0] == KEYMAP_IS_TEXT ? words[1] : 0;
        wire.arrived_fd = -1;
    } else if (count > 1) hear_output(object, opcode, words);
    return wire.fd >= 0;
}

static bool receive(int patience_ms) {
    if (wire.fd < 0) return false;
    if (poll(&(struct pollfd){.fd = wire.fd, .events = POLLIN}, 1, patience_ms) <= 0) return false;
    union {
        struct cmsghdr header;
        uint8_t space[CMSG_SPACE(sizeof(int))];
    } control;
    struct iovec part = {.iov_base = wire.inbox + wire.unread, .iov_len = sizeof wire.inbox - wire.unread};
    struct msghdr message = {.msg_iov = &part, .msg_iovlen = 1, .msg_control = &control, .msg_controllen = sizeof control};
    ssize_t size = recvmsg(wire.fd, &message, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
    if (size < 0 && (errno == EINTR || errno == EAGAIN)) return true;
    if (size <= 0) {
        hang_up();
        return false;
    }
    struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    if (header && header->cmsg_type == SCM_RIGHTS) {
        if (wire.arrived_fd >= 0) close(wire.arrived_fd);
        memcpy(&wire.arrived_fd, CMSG_DATA(header), sizeof wire.arrived_fd);
    }
    wire.unread += (size_t)size;
    size_t at = 0;
    while (wire.unread - at >= 8) {
        uint32_t words[2];
        memcpy(words, wire.inbox + at, sizeof words);
        size_t length = words[1] >> 16;
        if (length < 8 || length % 4 != 0) {
            hang_up();
            return false;
        }
        if (wire.unread - at < length) break;
        if (!hear(words[0], words[1] & 0xffff, (const uint32_t *)(void *)(wire.inbox + at + 8), length / 4 - 2)) {
            hang_up();
            return false;
        }
        at += length;
    }
    wire.unread -= at;
    memmove(wire.inbox, wire.inbox + at, wire.unread);
    return true;
}

static bool round_trip(void) {
    wire.awaited = ++wire.last_id;
    if (!request(DISPLAY_ID, SYNC, -1, 1, &wire.awaited)) return false;
    uint32_t begun = now_ms();
    while (wire.awaited && now_ms() - begun < PATIENCE_MS) receive(PATIENCE_MS);
    if (wire.awaited) hang_up();
    return wire.fd >= 0;
}

static bool display_path(char *path, size_t size) {
    const char *name = getenv("WAYLAND_DISPLAY");
    const char *folder = getenv("XDG_RUNTIME_DIR");
    if (!name || !*name) return false;
    int written = *name == '/' ? snprintf(path, size, "%s", name) : folder ? snprintf(path, size, "%s/%s", folder, name) : -1;
    return written > 0 && (size_t)written < size;
}

bool wayland_open(void) {
    if (wire.fd >= 0) return true;
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    if (!display_path(path, sizeof path)) return false;
    wire.fd = connect_to(path);
    if (wire.fd < 0) return false;
    wire.server = server_of(wire.fd);
    wire.last_id = DISPLAY_ID;
    wire.registry = ++wire.last_id;
    if (!request(DISPLAY_ID, GET_REGISTRY, -1, 1, &wire.registry) || !round_trip() || !round_trip()) return false;
    if (wire.pointers && wire.seat) {
        wire.pointer = ++wire.last_id;
        request(wire.pointers, CREATE_DEVICE, -1, 2, (uint32_t[]){wire.seat, wire.pointer});
    }
    return round_trip();
}

void wayland_tend(void) {
    while (receive(0)) continue;
}

bool wayland_clicks(void) { return wire.fd >= 0 && wire.pointer; }

bool wayland_types(void) { return wire.fd >= 0 && wire.keyboards && wire.seat; }

pid_t wayland_server(void) { return wire.fd >= 0 ? wire.server : 0; }

static bool is_sane(const struct output *output) {
    bool has_size = output->width > 0 && output->width <= FARTHEST && output->height > 0 && output->height <= FARTHEST;
    return has_size && output->x >= -FARTHEST && output->x <= FARTHEST && output->y >= -FARTHEST && output->y <= FARTHEST;
}

int wayland_screens(struct area *screens, int room) {
    int count = 0;
    for (int i = 0; i < wire.output_count && count < room; i++) {
        const struct output *output = &wire.outputs[i];
        if (!is_sane(output)) continue;
        screens[count++] = (struct area){output->x, output->y, output->x + output->width, output->y + output->height};
    }
    return count;
}

bool wayland_area(struct area *area) {
    struct area screens[MAX_SCREENS];
    int count = wayland_screens(screens, MAX_SCREENS);
    if (count == 0) return false;
    *area = screens[0];
    for (int i = 1; i < count; i++) {
        if (screens[i].left < area->left) area->left = screens[i].left;
        if (screens[i].top < area->top) area->top = screens[i].top;
        if (screens[i].right > area->right) area->right = screens[i].right;
        if (screens[i].bottom > area->bottom) area->bottom = screens[i].bottom;
    }
    return true;
}

bool wayland_press_button(uint32_t code, bool down) {
    if (!wayland_clicks()) return false;
    struct message message = {0};
    begin(&message, wire.pointer, BUTTON);
    put(&message, now_ms());
    put(&message, code);
    put(&message, down);
    finish(&message);
    begin(&message, wire.pointer, FRAME);
    finish(&message);
    return send_message(&message, -1);
}

bool wayland_point_at(int32_t x, int32_t y) {
    struct area area;
    if (!wayland_clicks() || !wayland_area(&area)) return false;
    x = x < area.left ? area.left : x >= area.right ? area.right - 1 : x;
    y = y < area.top ? area.top : y >= area.bottom ? area.bottom - 1 : y;
    struct message message = {0};
    begin(&message, wire.pointer, MOVE_TO);
    put(&message, now_ms());
    put(&message, (uint32_t)(x - area.left) * 2 + 1);
    put(&message, (uint32_t)(y - area.top) * 2 + 1);
    put(&message, (uint32_t)(area.right - area.left) * 2);
    put(&message, (uint32_t)(area.bottom - area.top) * 2);
    finish(&message);
    begin(&message, wire.pointer, FRAME);
    finish(&message);
    return send_message(&message, -1);
}

static int any_keymap(void) {
    int fd = memfd_create("bloodclicker-keymap", MFD_CLOEXEC);
    if (fd >= 0 && write(fd, ANY_KEYMAP, sizeof ANY_KEYMAP) != sizeof ANY_KEYMAP) {
        close(fd);
        fd = -1;
    }
    return fd;
}

static bool make_keyboard(void) {
    if (wire.keyboard) return true;
    if (!wayland_types()) return false;
    if (wire.capabilities & KEYBOARD_CAPABILITY) {
        wire.real_keyboard = ++wire.last_id;
        if (!request(wire.seat, GET_KEYBOARD, -1, 1, &wire.real_keyboard) || !round_trip()) return false;
    }
    if (wire.keymap < 0 || wire.keymap_size == 0) {
        if (wire.keymap >= 0) close(wire.keymap);
        wire.keymap = any_keymap();
        wire.keymap_size = sizeof ANY_KEYMAP;
    }
    if (wire.keymap < 0) return false;
    uint32_t id = ++wire.last_id;
    if (!request(wire.keyboards, CREATE_DEVICE, -1, 2, (uint32_t[]){wire.seat, id})) return false;
    if (!request(id, SET_KEYMAP, wire.keymap, 2, (uint32_t[]){KEYMAP_IS_TEXT, wire.keymap_size})) return false;
    wire.keyboard = id;
    return round_trip();
}

static uint32_t modifier_of(uint32_t code) {
    switch (code) {
        case KEY_LEFTSHIFT: case KEY_RIGHTSHIFT: return 1;
        case KEY_LEFTCTRL: case KEY_RIGHTCTRL: return 4;
        case KEY_LEFTALT: case KEY_RIGHTALT: return 8;
        case KEY_LEFTMETA: case KEY_RIGHTMETA: return 64;
        default: return 0;
    }
}

bool wayland_press_key(uint32_t code, bool down) {
    if (!make_keyboard()) return false;
    if (!request(wire.keyboard, KEY, -1, 3, (uint32_t[]){now_ms(), code, down})) return false;
    uint32_t modifier = modifier_of(code);
    if (!modifier) return true;
    wire.modifiers = down ? wire.modifiers | modifier : wire.modifiers & ~modifier;
    return request(wire.keyboard, MODIFIERS, -1, 4, (uint32_t[]){wire.modifiers, 0, 0, 0});
}

void wayland_settle(void) {
    if (wire.fd >= 0) round_trip();
}
