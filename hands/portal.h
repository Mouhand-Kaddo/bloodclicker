#pragma once
#include "bus.h"

#define PORTAL "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"

enum { PORTAL_YES = 0, PORTAL_NO = 1, PORTAL_FAILED = 2, PORTAL_GONE = 3 };

struct request {
    char token[32];
    char path[160];
};

bool portal_register(struct bus *bus);
uint32_t portal_number(struct bus *bus, const char *interface, const char *name);
struct request portal_new_request(struct bus *bus);
uint32_t portal_ask(struct bus *bus, const char *interface, const char *member, const char *signature, struct packet *body,
                    const struct request *request, struct reader *results);
bool portal_create_session(struct bus *bus, const char *interface, char *session, size_t size);
void portal_close_session(struct bus *bus, const char *session);
