#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { BUS_CALL = 1, BUS_REPLY = 2, BUS_ERROR = 3, BUS_SIGNAL = 4 };
enum bus_news { BUS_GONE, BUS_QUIET, BUS_HEARD };

struct packet {
    uint8_t *data;
    size_t size;
    size_t room;
    bool is_broken;
};

struct reader {
    const uint8_t *data;
    size_t size;
    size_t at;
    bool is_broken;
};

struct heard;

struct bus {
    int fd;
    uint32_t last_serial;
    uint32_t last_token;
    char name[64];
    uint8_t *inbox;
    size_t unread;
    size_t used;
    int arrived_fd;
    const char *session;
    bool is_deserted;
    void (*hear_meanwhile)(struct heard *heard);
};

struct heard {
    uint8_t type;
    uint32_t answers;
    const char *path;
    const char *interface;
    const char *member;
    const char *sender;
    struct reader body;
};

struct call {
    const char *to;
    const char *path;
    const char *interface;
    const char *member;
    const char *signature;
};

void put_u32(struct packet *packet, uint32_t value);
void put_text(struct packet *packet, const char *text);
void put_signature(struct packet *packet, const char *signature);
void put_padding(struct packet *packet, size_t alignment);
size_t begin_array(struct packet *packet, size_t alignment);
void end_array(struct packet *packet, size_t begun, size_t alignment);
void put_text_option(struct packet *packet, const char *name, const char *value);
void put_u32_option(struct packet *packet, const char *name, uint32_t value);
void drop_packet(struct packet *packet);

uint32_t get_u32(struct reader *reader);
void get_padding(struct reader *reader, size_t alignment);
const char *get_text(struct reader *reader);
bool find_list_option(struct reader options, const char *name, struct reader *list);
bool find_text_option(struct reader options, const char *name, char *value, size_t size);
bool find_bool_option(struct reader options, const char *name, bool *value);
bool find_u32_option(struct reader options, const char *name, uint32_t *value);

bool bus_open(struct bus *bus);
void bus_close(struct bus *bus);
uint32_t bus_send(struct bus *bus, struct call call, struct packet *body);
enum bus_news bus_hear(struct bus *bus, struct heard *heard, int patience_ms);
bool bus_ask(struct bus *bus, struct call call, struct packet *body, struct heard *reply, int patience_ms);
bool bus_watch(struct bus *bus, const char *rule);
bool bus_watch_owner(struct bus *bus, const char *name);
bool bus_has(struct bus *bus, const char *name);
int bus_take_fd(struct bus *bus);
