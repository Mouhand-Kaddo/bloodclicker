#include "ei.h"
#include "wayland.h"

#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define INBOX_BYTES 65536
#define HEADER_BYTES 16
#define MESSAGE_BYTES 256
#define MAX_DEVICES 16
#define MAX_REGIONS 16
#define NAME_BYTES 32
#define SENDER_CONTEXT 2
#define HANDSHAKE_ID 0

enum { SAY_VERSION = 0, SAY_FINISH = 1, SAY_CONTEXT = 2, SAY_NAME = 3, SAY_INTERFACE = 4 };
enum { HEAR_VERSION = 0, HEAR_CONNECTION = 2 };
enum { ASK_SYNC = 0, HEAR_DISCONNECTED = 0, HEAR_SEAT = 1, HEAR_PING = 3, ANSWER_PING = 0 };
enum { ASK_BIND = 1, HEAR_CAPABILITY = 2, HEAR_SEAT_DONE = 3, HEAR_DEVICE = 4 };
enum { START_EMULATING = 1, FRAME = 3 };
enum { DEVICE_DESTROYED = 0, DEVICE_REGION = 4, DEVICE_INTERFACE = 5, DEVICE_RESUMED = 7, DEVICE_PAUSED = 8 };
enum { MOVE_TO = 1, PRESS = 1 };

struct region {
    int64_t left;
    int64_t top;
    int64_t right;
    int64_t bottom;
};

struct device {
    uint64_t id;
    uint64_t pointer;
    uint64_t absolute;
    uint64_t button;
    uint64_t keyboard;
    struct region regions[MAX_REGIONS];
    int region_count;
    bool is_resumed;
};

struct words {
    const uint8_t *data;
    size_t size;
    size_t at;
};

struct message {
    _Alignas(uint64_t) uint8_t data[MESSAGE_BYTES];
    size_t size;
    size_t begun;
};

static struct {
    int fd;
    uint64_t last_id;
    uint32_t serial;
    uint32_t sequence;
    uint64_t connection;
    uint64_t seat;
    uint64_t wanted;
    bool is_bound;
    uint64_t settled;
    struct device devices[MAX_DEVICES];
    _Alignas(uint64_t) uint8_t inbox[INBOX_BYTES];
    size_t unread;
} wire = {.fd = -1};

static void put(struct message *message, const void *data, size_t size) {
    if (message->size + size > sizeof message->data) return;
    memcpy(message->data + message->size, data, size);
    message->size += size;
}

static void put_word(struct message *message, uint32_t word) { put(message, &word, sizeof word); }

static void put_long(struct message *message, uint64_t value) { put(message, &value, sizeof value); }

static void put_real(struct message *message, float value) { put(message, &value, sizeof value); }

static void put_name(struct message *message, const char *name) {
    static const uint8_t ZEROS[4];
    size_t size = strlen(name) + 1;
    put_word(message, (uint32_t)size);
    put(message, name, size);
    put(message, ZEROS, (4 - size % 4) % 4);
}

static void begin(struct message *message, uint64_t object, uint32_t opcode) {
    message->begun = message->size;
    put_long(message, object);
    put_word(message, 0);
    put_word(message, opcode);
}

static void finish(struct message *message) {
    uint32_t size = (uint32_t)(message->size - message->begun);
    memcpy(message->data + message->begun + sizeof(uint64_t), &size, sizeof size);
}

static bool send_message(const struct message *message) {
    if (wire.fd < 0) return false;
    if (send_whole(wire.fd, message->data, message->size, -1)) return true;
    ei_end();
    return false;
}

static uint64_t now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}

static const void *take(struct words *words, size_t size) {
    static const uint64_t NOTHING[1];
    if (size > words->size - words->at) {
        words->at = words->size;
        return NOTHING;
    }
    const void *data = words->data + words->at;
    words->at += size;
    return data;
}

static uint32_t get_word(struct words *words) {
    uint32_t value;
    memcpy(&value, take(words, sizeof value), sizeof value);
    return value;
}

static uint64_t get_long(struct words *words) {
    uint64_t value;
    memcpy(&value, take(words, sizeof value), sizeof value);
    return value;
}

static void get_name(struct words *words, char name[NAME_BYTES]) {
    uint32_t size = get_word(words);
    size_t left = words->size - words->at;
    size_t kept = size < left ? size : left;
    if (kept > NAME_BYTES - 1) kept = NAME_BYTES - 1;
    memcpy(name, words->data + words->at, kept);
    name[kept] = 0;
    take(words, size <= left ? ((size_t)size + 3) / 4 * 4 : left);
}

static void say_interface(struct message *message, const char *name, uint32_t version) {
    begin(message, HANDSHAKE_ID, SAY_INTERFACE);
    put_name(message, name);
    put_word(message, version);
    finish(message);
}

static void introduce(void) {
    static const char *const NEEDED[] = {
        "ei_connection", "ei_callback", "ei_pingpong", "ei_seat", "ei_device", "ei_pointer", "ei_pointer_absolute", "ei_button", "ei_keyboard"};
    struct message message = {0};
    begin(&message, HANDSHAKE_ID, SAY_VERSION);
    put_word(&message, 1);
    finish(&message);
    begin(&message, HANDSHAKE_ID, SAY_CONTEXT);
    put_word(&message, SENDER_CONTEXT);
    finish(&message);
    begin(&message, HANDSHAKE_ID, SAY_NAME);
    put_name(&message, "Bloodclicker");
    finish(&message);
    send_message(&message);
    for (size_t i = 0; i < sizeof NEEDED / sizeof *NEEDED; i++) {
        message = (struct message){0};
        say_interface(&message, NEEDED[i], 1);
        send_message(&message);
    }
    message = (struct message){0};
    begin(&message, HANDSHAKE_ID, SAY_FINISH);
    finish(&message);
    send_message(&message);
}

static struct device *device_called(uint64_t id) {
    for (int i = 0; i < MAX_DEVICES; i++)
        if (wire.devices[i].id == id) return &wire.devices[i];
    return NULL;
}

static void bind_seat(void) {
    struct message message = {0};
    begin(&message, wire.seat, ASK_BIND);
    put_long(&message, wire.wanted);
    finish(&message);
    wire.is_bound = send_message(&message);
}

static void start_emulating(struct device *device) {
    struct message message = {0};
    begin(&message, device->id, START_EMULATING);
    put_word(&message, wire.serial);
    put_word(&message, ++wire.sequence);
    finish(&message);
    device->is_resumed = send_message(&message);
}

static void answer_ping(uint64_t ping) {
    struct message message = {0};
    begin(&message, ping, ANSWER_PING);
    put_long(&message, 0);
    finish(&message);
    send_message(&message);
}

static void hear_capability(struct words *words) {
    char name[NAME_BYTES];
    uint64_t mask = get_long(words);
    get_name(words, name);
    if (strcmp(name, "ei_pointer") == 0 || strcmp(name, "ei_pointer_absolute") == 0 || strcmp(name, "ei_button") == 0 || strcmp(name, "ei_keyboard") == 0)
        wire.wanted |= mask;
}

static void hear_region(struct device *device, struct words *words) {
    if (device->region_count == MAX_REGIONS) return;
    struct region *region = &device->regions[device->region_count++];
    region->left = (int32_t)get_word(words);
    region->top = (int32_t)get_word(words);
    region->right = region->left + get_word(words);
    region->bottom = region->top + get_word(words);
    if (region->right == region->left || region->bottom == region->top) device->region_count--;
}

static void hear_interface(struct device *device, struct words *words) {
    char name[NAME_BYTES];
    uint64_t id = get_long(words);
    get_name(words, name);
    if (strcmp(name, "ei_pointer") == 0) device->pointer = id;
    if (strcmp(name, "ei_pointer_absolute") == 0) device->absolute = id;
    if (strcmp(name, "ei_button") == 0) device->button = id;
    if (strcmp(name, "ei_keyboard") == 0) device->keyboard = id;
}

static void hear_device(struct device *device, uint32_t opcode, struct words *words) {
    if (opcode == DEVICE_REGION) hear_region(device, words);
    if (opcode == DEVICE_INTERFACE) hear_interface(device, words);
    if (opcode == DEVICE_DESTROYED || opcode == DEVICE_RESUMED || opcode == DEVICE_PAUSED) wire.serial = get_word(words);
    if (opcode == DEVICE_RESUMED) start_emulating(device);
    if (opcode == DEVICE_PAUSED) device->is_resumed = false;
    if (opcode == DEVICE_DESTROYED) *device = (struct device){0};
}

static bool hear(uint64_t object, uint32_t opcode, struct words words) {
    struct device *device = object ? device_called(object) : NULL;
    if (device) {
        hear_device(device, opcode, &words);
    } else if (object == HANDSHAKE_ID) {
        if (opcode == HEAR_VERSION) introduce();
        if (opcode == HEAR_CONNECTION) {
            wire.serial = get_word(&words);
            wire.connection = get_long(&words);
        }
    } else if (object == wire.connection) {
        if (opcode == HEAR_DISCONNECTED) return false;
        if (opcode == HEAR_SEAT && !wire.seat) wire.seat = get_long(&words);
        if (opcode == HEAR_PING) answer_ping(get_long(&words));
    } else if (object == wire.seat) {
        if (opcode == HEAR_CAPABILITY) hear_capability(&words);
        if (opcode == HEAR_SEAT_DONE) bind_seat();
        struct device *fresh = opcode == HEAR_DEVICE ? device_called(0) : NULL;
        if (fresh) fresh->id = get_long(&words);
    } else if (object <= wire.last_id) {
        wire.settled = object;
    }
    return wire.fd >= 0;
}

bool ei_begin(int fd) {
    ei_end();
    wire.fd = fd;
    return fd >= 0;
}

void ei_end(void) {
    if (wire.fd >= 0) close(wire.fd);
    memset(&wire, 0, sizeof wire);
    wire.fd = -1;
}

int ei_fd(void) { return wire.fd; }

bool ei_hear(void) {
    if (wire.fd < 0) return false;
    ssize_t size = recv(wire.fd, wire.inbox + wire.unread, sizeof wire.inbox - wire.unread, MSG_DONTWAIT);
    if (size < 0 && (errno == EINTR || errno == EAGAIN)) return true;
    if (size <= 0) {
        ei_end();
        return false;
    }
    wire.unread += (size_t)size;
    size_t at = 0;
    while (wire.unread - at >= HEADER_BYTES) {
        uint64_t object;
        uint32_t length, opcode;
        memcpy(&object, wire.inbox + at, sizeof object);
        memcpy(&length, wire.inbox + at + 8, sizeof length);
        memcpy(&opcode, wire.inbox + at + 12, sizeof opcode);
        bool is_sane = length >= HEADER_BYTES && length <= sizeof wire.inbox;
        if (is_sane && wire.unread - at < length) break;
        if (!is_sane || !hear(object, opcode, (struct words){.data = wire.inbox + at + HEADER_BYTES, .size = length - HEADER_BYTES})) {
            ei_end();
            return false;
        }
        at += length;
    }
    wire.unread -= at;
    memmove(wire.inbox, wire.inbox + at, wire.unread);
    return true;
}

static struct device *clicker(void) {
    struct device *found = NULL;
    for (int i = 0; i < MAX_DEVICES; i++) {
        struct device *device = &wire.devices[i];
        if (!device->is_resumed || !device->button) continue;
        if (device->pointer) return device;
        if (!found) found = device;
    }
    return found;
}

static struct device *typist(void) {
    for (int i = 0; i < MAX_DEVICES; i++)
        if (wire.devices[i].is_resumed && wire.devices[i].keyboard) return &wire.devices[i];
    return NULL;
}

bool ei_can_click(void) { return clicker() != NULL; }

bool ei_can_point(void) {
    for (int i = 0; i < MAX_DEVICES; i++)
        if (wire.devices[i].is_resumed && wire.devices[i].absolute && wire.devices[i].region_count > 0) return true;
    return false;
}

bool ei_is_whole(void) { return ei_can_click() && ei_can_point() && typist(); }

static bool send_framed(struct message *message, const struct device *device) {
    begin(message, device->id, FRAME);
    put_word(message, wire.serial);
    put_long(message, now_us());
    finish(message);
    return send_message(message);
}

static bool press(const struct device *device, uint64_t object, uint32_t code, bool down) {
    struct message message = {0};
    begin(&message, object, PRESS);
    put_word(&message, code);
    put_word(&message, down);
    finish(&message);
    return send_framed(&message, device);
}

bool ei_press_button(uint32_t code, bool down) {
    const struct device *device = clicker();
    return device && press(device, device->button, code, down);
}

bool ei_press_key(uint32_t code, bool down) {
    const struct device *device = typist();
    return device && press(device, device->keyboard, code, down);
}

static int64_t nearest(int64_t value, int64_t first, int64_t end) { return value < first ? first : value >= end ? end - 1 : value; }

bool ei_point_at(int32_t x, int32_t y) {
    const struct device *best = NULL;
    int64_t best_x = 0, best_y = 0;
    double best_far = 0;
    for (int i = 0; i < MAX_DEVICES; i++) {
        const struct device *device = &wire.devices[i];
        if (!device->is_resumed || !device->absolute) continue;
        for (int r = 0; r < device->region_count; r++) {
            const struct region *region = &device->regions[r];
            int64_t near_x = nearest(x, region->left, region->right), near_y = nearest(y, region->top, region->bottom);
            double off_x = (double)(near_x - x), off_y = (double)(near_y - y), far = off_x * off_x + off_y * off_y;
            if (best && far >= best_far) continue;
            best = device;
            best_far = far;
            best_x = near_x;
            best_y = near_y;
        }
    }
    if (!best) return false;
    struct message message = {0};
    begin(&message, best->absolute, MOVE_TO);
    put_real(&message, (float)best_x);
    put_real(&message, (float)best_y);
    finish(&message);
    return send_framed(&message, best);
}

uint64_t ei_ask_settled(void) {
    if (!wire.connection) return 0;
    struct message message = {0};
    uint64_t id = ++wire.last_id;
    begin(&message, wire.connection, ASK_SYNC);
    put_long(&message, id);
    put_word(&message, 1);
    finish(&message);
    return send_message(&message) ? id : 0;
}

bool ei_has_settled(uint64_t asked) { return wire.fd < 0 || wire.settled >= asked; }
