#include "bus.h"
#include "wayland.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define INBOX_BYTES (1 << 18)
#define FIXED_HEADER 16
#define ANSWER_MS 5000
#define DEEPEST 16
#define DRIVER "org.freedesktop.DBus"
#define SESSION "org.freedesktop.portal.Session"
#define LARGEST_ALIGNMENT 8

enum { PATH = 1, INTERFACE = 2, MEMBER = 3, REPLY_SERIAL = 5, DESTINATION = 6, SENDER = 7, SIGNATURE = 8 };

static int64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void put(struct packet *packet, const void *data, size_t size) {
    if (packet->is_broken) return;
    if (packet->size + size > packet->room) {
        size_t room = (packet->size + size) * 2 + 64;
        uint8_t *grown = realloc(packet->data, room);
        if (!grown) {
            packet->is_broken = true;
            return;
        }
        packet->data = grown;
        packet->room = room;
    }
    if (size) memcpy(packet->data + packet->size, data, size);
    packet->size += size;
}

void put_padding(struct packet *packet, size_t alignment) {
    static const uint8_t ZEROS[LARGEST_ALIGNMENT];
    put(packet, ZEROS, (alignment - packet->size % alignment) % alignment);
}

void put_u32(struct packet *packet, uint32_t value) {
    put_padding(packet, sizeof value);
    put(packet, &value, sizeof value);
}

void put_text(struct packet *packet, const char *text) {
    put_u32(packet, (uint32_t)strlen(text));
    put(packet, text, strlen(text) + 1);
}

void put_signature(struct packet *packet, const char *signature) {
    uint8_t size = (uint8_t)strlen(signature);
    put(packet, &size, 1);
    put(packet, signature, (size_t)size + 1);
}

size_t begin_array(struct packet *packet, size_t alignment) {
    put_u32(packet, 0);
    size_t begun = packet->size;
    put_padding(packet, alignment);
    return begun;
}

void end_array(struct packet *packet, size_t begun, size_t alignment) {
    if (packet->is_broken) return;
    size_t first = begun + (alignment - begun % alignment) % alignment;
    uint32_t size = (uint32_t)(packet->size - first);
    memcpy(packet->data + begun - sizeof size, &size, sizeof size);
}

void put_text_option(struct packet *packet, const char *name, const char *value) {
    put_padding(packet, 8);
    put_text(packet, name);
    put_signature(packet, "s");
    put_text(packet, value);
}

void put_u32_option(struct packet *packet, const char *name, uint32_t value) {
    put_padding(packet, 8);
    put_text(packet, name);
    put_signature(packet, "u");
    put_u32(packet, value);
}

void drop_packet(struct packet *packet) {
    free(packet->data);
    *packet = (struct packet){0};
}

static const uint8_t *take(struct reader *reader, size_t size) {
    if (reader->is_broken || size > reader->size - reader->at) {
        reader->is_broken = true;
        return NULL;
    }
    const uint8_t *data = reader->data + reader->at;
    reader->at += size;
    return data;
}

void get_padding(struct reader *reader, size_t alignment) {
    take(reader, (alignment - reader->at % alignment) % alignment);
}

uint32_t get_u32(struct reader *reader) {
    uint32_t value = 0;
    get_padding(reader, sizeof value);
    const uint8_t *data = take(reader, sizeof value);
    if (data) memcpy(&value, data, sizeof value);
    return value;
}

static const char *get_ended_text(struct reader *reader, size_t size) {
    const uint8_t *data = take(reader, size);
    const uint8_t *end = take(reader, 1);
    if (!data || !end || *end != 0) {
        reader->is_broken = true;
        return "";
    }
    return (const char *)data;
}

const char *get_text(struct reader *reader) { return get_ended_text(reader, get_u32(reader)); }

static const char *get_signature(struct reader *reader) {
    const uint8_t *size = take(reader, 1);
    return size ? get_ended_text(reader, *size) : "";
}

static size_t alignment_of(char type) {
    switch (type) {
        case 'y': case 'g': case 'v': return 1;
        case 'n': case 'q': return 2;
        case 'x': case 't': case 'd': case '(': case '{': return 8;
        default: return 4;
    }
}

static const char *end_of_type(const char *type, int depth) {
    if (!*type || depth > DEEPEST) return NULL;
    if (*type == 'a') return end_of_type(type + 1, depth + 1);
    if (*type != '(' && *type != '{') return type + 1;
    char close = *type == '(' ? ')' : '}';
    for (type++; type && *type && *type != close;) type = end_of_type(type, depth + 1);
    return type && *type ? type + 1 : NULL;
}

static void skip_value(struct reader *reader, const char *type, int depth) {
    if (depth > DEEPEST || reader->is_broken) {
        reader->is_broken = true;
        return;
    }
    get_padding(reader, alignment_of(*type));
    switch (*type) {
        case 'y': take(reader, 1); break;
        case 'n': case 'q': take(reader, 2); break;
        case 'b': case 'i': case 'u': case 'h': take(reader, 4); break;
        case 'x': case 't': case 'd': take(reader, 8); break;
        case 's': case 'o': get_text(reader); break;
        case 'g': get_signature(reader); break;
        case 'v': skip_value(reader, get_signature(reader), depth + 1); break;
        case 'a': {
            uint32_t size = get_u32(reader);
            get_padding(reader, alignment_of(type[1]));
            take(reader, size);
            break;
        }
        case '(': case '{':
            for (type++; type && *type && *type != ')' && *type != '}'; type = end_of_type(type, 0)) skip_value(reader, type, depth + 1);
            if (!type) reader->is_broken = true;
            break;
        default: reader->is_broken = true;
    }
}

static bool find_option(struct reader *options, const char *name, char type) {
    uint32_t size = get_u32(options);
    get_padding(options, 8);
    size_t end = options->at + size;
    while (!options->is_broken && options->at < end) {
        get_padding(options, 8);
        const char *found = get_text(options);
        const char *signature = get_signature(options);
        if (options->is_broken) return false;
        if (strcmp(found, name) == 0) return (type == 'a' && signature[0] == 'a') || ((signature[0] == type || (type == 's' && signature[0] == 'o')) && !signature[1]);
        skip_value(options, signature, 0);
    }
    return false;
}

bool find_list_option(struct reader options, const char *name, struct reader *list) {
    if (!find_option(&options, name, 'a')) return false;
    *list = options;
    return true;
}

bool find_text_option(struct reader options, const char *name, char *value, size_t size) {
    if (!find_option(&options, name, 's')) return false;
    const char *text = get_text(&options);
    int written = snprintf(value, size, "%s", text);
    return !options.is_broken && written >= 0 && (size_t)written < size;
}

bool find_u32_option(struct reader options, const char *name, uint32_t *value) {
    if (!find_option(&options, name, 'u')) return false;
    *value = get_u32(&options);
    return !options.is_broken;
}

bool find_bool_option(struct reader options, const char *name, bool *value) {
    if (!find_option(&options, name, 'b')) return false;
    *value = get_u32(&options) != 0;
    return !options.is_broken;
}

static int digit_of(char letter) {
    if (letter >= '0' && letter <= '9') return letter - '0';
    letter |= 0x20;
    return letter >= 'a' && letter <= 'f' ? letter - 'a' + 10 : -1;
}

static bool read_address(const char *from, size_t length, char *path, size_t room) {
    size_t size = 0;
    for (size_t i = 0; i < length; i++) {
        char letter = from[i];
        if (letter == '%' && i + 2 < length && digit_of(from[i + 1]) >= 0 && digit_of(from[i + 2]) >= 0) {
            letter = (char)(digit_of(from[i + 1]) * 16 + digit_of(from[i + 2]));
            i += 2;
        }
        if (size + 1 >= room) return false;
        path[size++] = letter;
    }
    path[size] = 0;
    return size > 0;
}

static int connect_abstractly(const char *name) {
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    size_t size = strlen(name);
    if (size + 1 > sizeof address.sun_path) return -1;
    memcpy(address.sun_path + 1, name, size);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd >= 0 && connect(fd, (struct sockaddr *)&address, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + size)) != 0) {
        close(fd);
        fd = -1;
    }
    return fd;
}

static int connect_to_address(const char *address) {
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    for (const char *one = address; one && *one; one = strchr(one, ';') ? strchr(one, ';') + 1 : NULL) {
        size_t length = strcspn(one, ";");
        if (strncmp(one, "unix:", 5) != 0) continue;
        for (const char *part = one + 5; part < one + length; part += strcspn(part, ",;") + 1) {
            const char *value = memchr(part, '=', strcspn(part, ",;"));
            if (!value) continue;
            size_t name = (size_t)(value++ - part);
            if (!read_address(value, strcspn(value, ",;"), path, sizeof path)) continue;
            int fd = name == 4 && strncmp(part, "path", 4) == 0 ? connect_to(path)
                : name == 8 && strncmp(part, "abstract", 8) == 0 ? connect_abstractly(path) : -1;
            if (fd >= 0) return fd;
        }
    }
    return -1;
}

static int connect_to_session(void) {
    const char *address = getenv("DBUS_SESSION_BUS_ADDRESS");
    if (address && *address) return connect_to_address(address);
    const char *folder = getenv("XDG_RUNTIME_DIR");
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    int size = folder ? snprintf(path, sizeof path, "%s/bus", folder) : -1;
    return size > 0 && (size_t)size < sizeof path ? connect_to(path) : -1;
}

static bool hear_line(int fd, const char *wanted) {
    char line[256];
    int64_t until = now_ms() + ANSWER_MS;
    for (size_t size = 0; size < sizeof line - 1;) {
        int64_t left = until - now_ms();
        if (left <= 0 || poll(&(struct pollfd){.fd = fd, .events = POLLIN}, 1, (int)left) <= 0) return false;
        ssize_t got = recv(fd, line + size, 1, MSG_DONTWAIT);
        if (got < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (got <= 0) return false;
        size++;
        if (line[size - 1] == '\n') return strncmp(line, wanted, strlen(wanted)) == 0;
    }
    return false;
}

static bool introduce(int fd) {
    char user[24], hello[96] = "\0AUTH EXTERNAL ";
    int digits = snprintf(user, sizeof user, "%u", (unsigned)getuid());
    size_t size = 1 + strlen(hello + 1);
    for (int i = 0; i < digits; i++) size += (size_t)snprintf(hello + size, sizeof hello - size, "%02x", (unsigned)user[i]);
    size += (size_t)snprintf(hello + size, sizeof hello - size, "\r\n");
    return send_whole(fd, hello, size, -1) && hear_line(fd, "OK ") && send_whole(fd, "NEGOTIATE_UNIX_FD\r\n", 19, -1) &&
        hear_line(fd, "AGREE_UNIX_FD") && send_whole(fd, "BEGIN\r\n", 7, -1);
}

static const struct call SAY_HELLO = {DRIVER, "/org/freedesktop/DBus", DRIVER, "Hello", ""};
static const struct call ADD_MATCH = {DRIVER, "/org/freedesktop/DBus", DRIVER, "AddMatch", "s"};
static const struct call HAS_OWNER = {DRIVER, "/org/freedesktop/DBus", DRIVER, "NameHasOwner", "s"};

bool bus_open(struct bus *bus) {
    *bus = (struct bus){.fd = connect_to_session(), .arrived_fd = -1};
    if (bus->fd < 0) return false;
    bus->inbox = malloc(INBOX_BYTES);
    struct heard reply;
    bool is_open = bus->inbox && introduce(bus->fd) && bus_ask(bus, SAY_HELLO, NULL, &reply, ANSWER_MS);
    if (is_open) snprintf(bus->name, sizeof bus->name, "%s", get_text(&reply.body));
    if (!is_open) bus_close(bus);
    return is_open;
}

void bus_close(struct bus *bus) {
    if (bus->fd >= 0) close(bus->fd);
    if (bus->arrived_fd >= 0) close(bus->arrived_fd);
    free(bus->inbox);
    *bus = (struct bus){.fd = -1, .arrived_fd = -1};
}

static void put_field(struct packet *header, uint8_t code, const char *type, const char *text) {
    if (!text || !*text) return;
    put_padding(header, 8);
    put(header, &code, 1);
    put_signature(header, type);
    if (*type == 'g') put_signature(header, text);
    else put_text(header, text);
}

uint32_t bus_send(struct bus *bus, struct call call, struct packet *body) {
    if (bus->fd < 0) return 0;
    struct packet message = {0};
    uint32_t serial = ++bus->last_serial;
    const uint8_t begin[] = {'l', BUS_CALL, 0, 1};
    put(&message, begin, sizeof begin);
    put_u32(&message, body ? (uint32_t)body->size : 0);
    put_u32(&message, serial);
    size_t fields = begin_array(&message, 8);
    put_field(&message, PATH, "o", call.path);
    put_field(&message, INTERFACE, "s", call.interface);
    put_field(&message, MEMBER, "s", call.member);
    put_field(&message, DESTINATION, "s", call.to);
    put_field(&message, SIGNATURE, "g", call.signature);
    end_array(&message, fields, 8);
    put_padding(&message, 8);
    if (body) put(&message, body->data, body->size);
    bool is_sent = !message.is_broken && !(body && body->is_broken) && send_whole(bus->fd, message.data, message.size, -1);
    drop_packet(&message);
    return is_sent ? serial : 0;
}

static bool read_message(struct bus *bus, struct heard *heard) {
    const uint8_t *data = bus->inbox;
    uint32_t body_size, fields_size;
    if (data[0] != 'l') return false;
    memcpy(&body_size, data + 4, 4);
    memcpy(&fields_size, data + 12, 4);
    size_t body_at = (FIXED_HEADER + (size_t)fields_size + 7) / 8 * 8;
    *heard = (struct heard){.type = data[1], .path = "", .interface = "", .member = "", .sender = "", .body = {.data = data + body_at, .size = body_size}};
    struct reader fields = {.data = data, .size = FIXED_HEADER + (size_t)fields_size, .at = FIXED_HEADER};
    while (fields.at < fields.size && !fields.is_broken) {
        get_padding(&fields, 8);
        const uint8_t *code = take(&fields, 1);
        const char *type = get_signature(&fields);
        if (fields.is_broken) break;
        if (*code == REPLY_SERIAL && *type == 'u') heard->answers = get_u32(&fields);
        else if (*code == PATH && *type == 'o') heard->path = get_text(&fields);
        else if (*code == INTERFACE && *type == 's') heard->interface = get_text(&fields);
        else if (*code == MEMBER && *type == 's') heard->member = get_text(&fields);
        else if (*code == SENDER && *type == 's') heard->sender = get_text(&fields);
        else skip_value(&fields, type, 0);
    }
    return !fields.is_broken;
}

static size_t message_size(const struct bus *bus) {
    if (bus->unread < FIXED_HEADER) return 0;
    uint32_t body_size, fields_size;
    memcpy(&body_size, bus->inbox + 4, 4);
    memcpy(&fields_size, bus->inbox + 12, 4);
    return (FIXED_HEADER + (size_t)fields_size + 7) / 8 * 8 + body_size;
}

static bool fill_inbox(struct bus *bus) {
    union {
        struct cmsghdr header;
        uint8_t space[CMSG_SPACE(sizeof(int))];
    } control;
    struct iovec part = {.iov_base = bus->inbox + bus->unread, .iov_len = INBOX_BYTES - bus->unread};
    struct msghdr message = {.msg_iov = &part, .msg_iovlen = 1, .msg_control = &control, .msg_controllen = sizeof control};
    ssize_t size = recvmsg(bus->fd, &message, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
    if (size < 0) return errno == EINTR || errno == EAGAIN;
    if (size == 0) return false;
    struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    if (header && header->cmsg_type == SCM_RIGHTS) {
        if (bus->arrived_fd >= 0) close(bus->arrived_fd);
        memcpy(&bus->arrived_fd, CMSG_DATA(header), sizeof bus->arrived_fd);
    }
    bus->unread += (size_t)size;
    return true;
}

static void note_loss(struct bus *bus, const struct heard *heard) {
    if (heard->type != BUS_SIGNAL) return;
    if (strcmp(heard->interface, SESSION) == 0 && strcmp(heard->member, "Closed") == 0) {
        if (bus->session && strcmp(heard->path, bus->session) == 0) bus->is_deserted = true;
    } else if (strcmp(heard->sender, DRIVER) == 0 && strcmp(heard->member, "NameOwnerChanged") == 0) {
        struct reader change = heard->body;
        get_text(&change);
        const char *owner_before = get_text(&change);
        if (!change.is_broken && *owner_before) bus->is_deserted = true;
    }
}

enum bus_news bus_hear(struct bus *bus, struct heard *heard, int patience_ms) {
    if (bus->fd < 0) return BUS_GONE;
    bus->unread -= bus->used;
    memmove(bus->inbox, bus->inbox + bus->used, bus->unread);
    bus->used = 0;
    int64_t until = now_ms() + patience_ms;
    while (true) {
        size_t size = message_size(bus);
        if (size > INBOX_BYTES) return BUS_GONE;
        if (size && bus->unread >= size) {
            bus->used = size;
            if (!read_message(bus, heard)) return BUS_GONE;
            note_loss(bus, heard);
            return BUS_HEARD;
        }
        int64_t left = patience_ms < 0 ? -1 : until - now_ms();
        if (patience_ms >= 0 && left < 0) left = 0;
        int ready = poll(&(struct pollfd){.fd = bus->fd, .events = POLLIN}, 1, (int)left);
        if (ready == 0) return BUS_QUIET;
        if (ready < 0 && errno != EINTR) return BUS_GONE;
        if (ready > 0 && !fill_inbox(bus)) return BUS_GONE;
    }
}

bool bus_ask(struct bus *bus, struct call call, struct packet *body, struct heard *reply, int patience_ms) {
    uint32_t serial = bus_send(bus, call, body);
    int64_t until = now_ms() + patience_ms;
    while (serial) {
        int64_t left = until - now_ms();
        if (bus_hear(bus, reply, left > 0 ? (int)left : 0) != BUS_HEARD) return false;
        if (reply->answers == serial && (reply->type == BUS_REPLY || reply->type == BUS_ERROR)) return reply->type == BUS_REPLY;
        if (bus->hear_meanwhile) bus->hear_meanwhile(reply);
    }
    return false;
}

static bool ask_about(struct bus *bus, struct call call, const char *text, struct heard *reply) {
    struct packet body = {0};
    put_text(&body, text);
    bool is_answered = bus_ask(bus, call, &body, reply, ANSWER_MS);
    drop_packet(&body);
    return is_answered;
}

bool bus_watch(struct bus *bus, const char *rule) {
    struct heard reply;
    return ask_about(bus, ADD_MATCH, rule, &reply);
}

bool bus_watch_owner(struct bus *bus, const char *name) {
    char rule[256];
    snprintf(rule, sizeof rule, "type='signal',sender='" DRIVER "',member='NameOwnerChanged',arg0='%s'", name);
    return bus_watch(bus, rule);
}

bool bus_has(struct bus *bus, const char *name) {
    struct heard reply;
    return ask_about(bus, HAS_OWNER, name, &reply) && get_u32(&reply.body) != 0;
}

int bus_take_fd(struct bus *bus) {
    int fd = bus->arrived_fd;
    bus->arrived_fd = -1;
    return fd;
}
