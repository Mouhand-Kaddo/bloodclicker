#include "portal.h"

#include <stdio.h>
#include <string.h>

#define APP_ID "io.github.mouhand_kaddo.Bloodclicker"
#define ANSWER_MS 5000

bool portal_register(struct bus *bus) {
    struct packet body = {0};
    struct heard reply;
    bus_watch_owner(bus, PORTAL);
    put_text(&body, APP_ID);
    end_array(&body, begin_array(&body, 8), 8);
    bool is_known = bus_ask(bus, (struct call){PORTAL, PORTAL_PATH, "org.freedesktop.host.portal.Registry", "Register", "sa{sv}"}, &body, &reply, ANSWER_MS);
    drop_packet(&body);
    return is_known;
}

uint32_t portal_number(struct bus *bus, const char *interface, const char *name) {
    struct packet body = {0};
    struct heard reply;
    uint32_t number = 0;
    put_text(&body, interface);
    if (bus_ask(bus, (struct call){PORTAL, PORTAL_PATH, "org.freedesktop.DBus.Properties", "GetAll", "s"}, &body, &reply, ANSWER_MS))
        find_u32_option(reply.body, name, &number);
    drop_packet(&body);
    return number;
}

struct request portal_new_request(struct bus *bus) {
    struct request request;
    char sender[sizeof bus->name];
    snprintf(sender, sizeof sender, "%s", bus->name[0] == ':' ? bus->name + 1 : bus->name);
    for (char *at = sender; *at; at++)
        if (*at == '.') *at = '_';
    snprintf(request.token, sizeof request.token, "bloodclicker%u", ++bus->last_token);
    snprintf(request.path, sizeof request.path, PORTAL_PATH "/request/%s/%s", sender, request.token);
    return request;
}

uint32_t portal_ask(struct bus *bus, const char *interface, const char *member, const char *signature, struct packet *body,
                    const struct request *request, struct reader *results) {
    uint32_t serial = bus_send(bus, (struct call){PORTAL, PORTAL_PATH, interface, member, signature}, body);
    struct heard heard;
    while (serial && bus_hear(bus, &heard, -1) == BUS_HEARD && !bus->is_deserted) {
        if (heard.type == BUS_ERROR && heard.answers == serial) return PORTAL_FAILED;
        bool is_answer = heard.type == BUS_SIGNAL && strcmp(heard.member, "Response") == 0 && strcmp(heard.path, request->path) == 0;
        if (!is_answer && bus->hear_meanwhile) bus->hear_meanwhile(&heard);
        if (!is_answer) continue;
        uint32_t answer = get_u32(&heard.body);
        *results = heard.body;
        return heard.body.is_broken || answer > PORTAL_FAILED ? PORTAL_FAILED : answer;
    }
    return PORTAL_GONE;
}

bool portal_create_session(struct bus *bus, const char *interface, char *session, size_t size) {
    struct packet body = {0};
    struct reader results;
    struct request request = portal_new_request(bus);
    size_t options = begin_array(&body, 8);
    put_text_option(&body, "handle_token", request.token);
    put_text_option(&body, "session_handle_token", request.token);
    end_array(&body, options, 8);
    bool is_created = portal_ask(bus, interface, "CreateSession", "a{sv}", &body, &request, &results) == PORTAL_YES &&
        find_text_option(results, "session_handle", session, size);
    drop_packet(&body);
    bus->session = is_created ? session : NULL;
    return is_created;
}

void portal_close_session(struct bus *bus, const char *session) {
    bus->session = NULL;
    if (*session) bus_send(bus, (struct call){PORTAL, session, "org.freedesktop.portal.Session", "Close", ""}, NULL);
}
