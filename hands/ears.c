#include "ears.h"
#include "keeper.h"
#include "program.h"
#include "wayland.h"

#include <errno.h>
#include <glob.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define MILLISECOND 1000000ull
#define LOOK_EVERY_NS (15 * MILLISECOND)
#define FRESH_NS (100 * MILLISECOND)
#define FRESH_FOCUS_NS (30 * MILLISECOND)
#define PATIENCE_NS (300 * MILLISECOND)
#define REPLY_PATIENCE_US 500000
#define FORGET_NS (2000 * MILLISECOND)
#define LEAVE_PATIENCE_NS (2000 * MILLISECOND)
#define GIVE_BACK_PATIENCE_NS (60000 * MILLISECOND)
#define REPEAT_SLACK_NS (150 * MILLISECOND)
#define USUAL_REPEAT_DELAY_MS 600
#define SURELY_UP_NS (50 * MILLISECOND)
#define DEAF_AFTER_NS (1000 * MILLISECOND)
#define CODES KEPT_BINDINGS
#define X_KEY_OFFSET 8
#define REPLY_BYTES (1 << 20)
#define SWAY_MAGIC "i3-ipc"
#define SWAY_HEADER 14
#define SWAY_WORKSPACE_EVENT 0x80000000u
#define SWAY_MODE_EVENT 0x80000002u
#define SWAY_BINDING_EVENT 0x80000005u
#define SWAY_TICK_EVENT 0x80000007u
#define SWAY_INPUT_EVENT 0x80000015u
#define FEW_KEYS 8
#define SWAY_MOD_SETS 32
#define SWAY_FEW_MOD_SETS 8
#define SWAY_LOCK_SETS 4
#define EVERY_LOCK_SET 15u
#define AS_START_KEY 16u
#define NAME_BYTES 4096
#define COMMAND_BYTES 32768
#define SHORTEST_PRESS_NS (40 * MILLISECOND)

enum { SWAY_COMMAND = 0, SWAY_SUBSCRIBE = 2, SWAY_TREE = 4, SWAY_MODES = 8, SWAY_TICK = 10, SWAY_MODE_NOW = 12, SWAY_INPUTS = 100 };
enum { WITH_CTRL = 1, WITH_ALT = 2, WITH_SHIFT = 4, WITH_SUPER = 8, WITH_ALTGR = 16 };
enum desktop { UNKNOWN, HYPRLAND, SWAY };

struct text {
    char *data;
    size_t size;
    size_t room;
};

struct order {
    struct text text;
    bool has_failed;
};

struct key {
    uint64_t wanted_ns;
    uint64_t down_until_ns;
    uint64_t up_from_ns;
    bool known;
    bool down;
    bool may_be_gone;
    uint64_t pressed_ns;
    unsigned bound;
};

static struct {
    enum desktop desktop;
    char path[108];
    pthread_t thread;
    bool running;
    bool closing;
    bool lost;
    bool urgent;
    struct key keys[CODES];
    uint64_t pointer_wanted_ns;
    uint64_t self_wanted_ns;
    uint64_t focus_wanted_ns;
    uint64_t focus_known_ns;
    bool has_focus;
    uint64_t moved_ns;
    uint64_t looked_ns;
    uint64_t failing_from_ns;
    bool knows_pointer;
    bool knows_self;
    bool over_self;
    int32_t x;
    int32_t y;
    bool has_watches;
    int events;
    unsigned sway_modifiers;
    int start_code;
    bool cannot_hear_start_code;
    bool is_in_deaf_mode;
    char *modes;
    char inputs[KEPT_INPUT_BYTES];
    uint64_t repeat_delay_ns;
    uint64_t repeat_gap_ns;
} ears = {.events = -1};

static pthread_mutex_t ears_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t asked = PTHREAD_COND_INITIALIZER;
static pthread_cond_t answered = PTHREAD_COND_INITIALIZER;

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static void wait_for(pthread_cond_t *change, uint64_t patience_ns) {
    uint64_t until = now_ns() + patience_ns;
    struct timespec at = {.tv_sec = (time_t)(until / 1000000000ull), .tv_nsec = (long)(until % 1000000000ull)};
    pthread_cond_clockwait(change, &ears_lock, CLOCK_MONOTONIC, &at);
}

__attribute__((format(printf, 2, 3))) static void add(struct text *text, const char *format, ...) {
    va_list values;
    va_start(values, format);
    int size = vsnprintf(NULL, 0, format, values);
    va_end(values);
    if (size < 0) return;
    if (text->size + (size_t)size + 1 > text->room) {
        size_t room = (text->size + (size_t)size + 1) * 2;
        char *data = realloc(text->data, room);
        if (!data) return;
        text->data = data;
        text->room = room;
    }
    va_start(values, format);
    vsnprintf(text->data + text->size, text->room - text->size, format, values);
    va_end(values);
    text->size += (size_t)size;
}

static bool is_mouse(int code) { return code >= BTN_LEFT && code <= BTN_EXTRA; }

static bool is_recent(uint64_t wanted_ns, uint64_t now) { return wanted_ns && now - wanted_ns < FORGET_NS; }

static bool wants_anything(uint64_t now) {
    if (is_recent(ears.pointer_wanted_ns, now) || is_recent(ears.self_wanted_ns, now) || is_recent(ears.focus_wanted_ns, now)) return true;
    for (int code = 0; code < CODES; code++)
        if (is_recent(ears.keys[code].wanted_ns, now)) return true;
    return false;
}

static int connect_patiently(void) {
    int fd = connect_to(ears.path);
    struct timeval patience = {.tv_usec = REPLY_PATIENCE_US};
    if (fd >= 0) setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof patience);
    return fd;
}

static bool ask_hyprland(const struct text *code, struct text *reply) {
    int fd = connect_patiently();
    if (fd < 0) return false;
    bool heard = send_whole(fd, code->data, code->size, -1);
    while (heard && reply->size < REPLY_BYTES) {
        char part[4096];
        ssize_t size = recv(fd, part, sizeof part - 1, 0);
        if (size < 0 && errno == EINTR) continue;
        if (size <= 0) {
            heard = size == 0;
            break;
        }
        part[size] = 0;
        add(reply, "%s", part);
    }
    close(fd);
    return heard && reply->size > 0;
}

static void add_press_watch(struct text *code, const int *watched, int count) {
    add(code, "local n='bloodclicker_%d' local B=_G[n] or {binds={},new={}} B.seen=os.time() "
              "if not _G[n] then _G[n]=B local t t=hl.timer(function() if os.time()-B.seen>5 then "
              "for _,b in pairs(B.binds) do b:remove() end if _G[n]==B then _G[n]=nil end t:set_enabled(false) end end,"
              "{timeout=5000,type='repeat'}) end ", (int)getpid());
    for (int i = 0; i < count; i++)
        add(code, "if not B.binds[%d] then "
                  "B.binds[%d]=hl.bind('%s:%d',function() B[%d]=true B.new[%d]=true end,{non_consuming=true,ignore_mods=true,submap_universal=true,locked=true}) "
                  "B.binds[-%d]=hl.bind('%s:%d',function() B[%d]=false end,{non_consuming=true,ignore_mods=true,submap_universal=true,locked=true,release=true}) end ",
            watched[i], watched[i], is_mouse(watched[i]) ? "mouse" : "code", is_mouse(watched[i]) ? watched[i] : watched[i] + X_KEY_OFFSET, watched[i], watched[i],
            watched[i], is_mouse(watched[i]) ? "mouse" : "code", is_mouse(watched[i]) ? watched[i] : watched[i] + X_KEY_OFFSET, watched[i]);
}

static const char HYPRLAND_WINDOW_LOOK[] =
    "local top if p then for _,w in ipairs(hl.get_windows()) do local a,z,d=w.at,w.size,w.workspace "
    "if w.visible and d and (d.active or w.pinned) and p.x>=a.x and p.y>=a.y and p.x<a.x+z.x and p.y<a.y+z.y then "
    "local full=(w.fullscreen or 0)>0 or d.has_fullscreen and w.allowed_over_fullscreen and w.floating "
    "local r=w.focus_history_id+(w.floating and 0 or 100000)+(full and 0 or 1000000)+(d.special and 0 or 10000000) "
    "if not top or r<top.r then top={r=r,pid=w.pid} end end end end ";

static void look_at_hyprland(void) {
    uint64_t begun = now_ns();
    int codes[CODES], watched[CODES], count = 0, watched_count = 0;
    for (int code = 0; code < CODES; code++) {
        if (!is_recent(ears.keys[code].wanted_ns, begun)) {
            ears.keys[code].known = false;
            continue;
        }
        codes[count++] = code;
        if (is_mouse(code) || code == ears.start_code) watched[watched_count++] = code;
    }
    bool wants_self = is_recent(ears.self_wanted_ns, begun);
    bool wants_focus = is_recent(ears.focus_wanted_ns, begun);
    int start_code = ears.start_code;
    ears.has_watches |= watched_count > 0;
    pthread_mutex_unlock(&ears_lock);

    struct text code = {0}, reply = {0};
    add(&code, "repl local s='' local p=hl.get_cursor_pos() ");
    if (watched_count > 0) add_press_watch(&code, watched, watched_count);
    if (wants_self) add(&code, "%s", HYPRLAND_WINDOW_LOOK);
    if (wants_focus) add(&code, "local active=hl.get_active_window() ");
    for (int i = 0; i < count; i++) {
        if (is_mouse(codes[i])) add(&code, "s=s..((B[%d] or B.new[%d]) and 1 or 0) B.new[%d]=nil ", codes[i], codes[i], codes[i]);
        else if (codes[i] == start_code) add(&code, "s=s..((hl.is_key_down(%d) or B.new[%d]) and 1 or 0) B.new[%d]=nil ", codes[i] + X_KEY_OFFSET, codes[i], codes[i]);
        else add(&code, "s=s..(hl.is_key_down(%d) and 1 or 0) ", codes[i] + X_KEY_OFFSET);
    }
    add(&code, "return string.format('bloodclicker %%s %%d %%d %%d %%d %%d .',s=='' and '-' or s,p and 1 or 0,p and math.floor(p.x) or 0,"
               "p and math.floor(p.y) or 0,%s,%s)", wants_self ? "top and top.pid or 0" : "0", wants_focus ? "active and active.pid or 0" : "0");
    char states[CODES + 1] = "";
    int has_pointer = 0, x = 0, y = 0, owner = 0, typist = 0;
    bool heard = ask_hyprland(&code, &reply) && sscanf(reply.data, "bloodclicker %320s %d %d %d %d %d", states, &has_pointer, &x, &y, &owner, &typist) == 6;
    free(code.data);
    free(reply.data);

    pthread_mutex_lock(&ears_lock);
    if (!heard) {
        if (!ears.failing_from_ns) ears.failing_from_ns = begun;
        return;
    }
    ears.failing_from_ns = 0;
    for (int i = 0; i < count && states[i]; i++) {
        ears.keys[codes[i]].down = states[i] == '1';
        ears.keys[codes[i]].known = true;
    }
    ears.knows_pointer = has_pointer;
    ears.x = x;
    ears.y = y;
    ears.knows_self = wants_self;
    ears.over_self = wants_self && runs_this_program(owner);
    if (wants_focus) {
        ears.has_focus = runs_this_program(typist);
        ears.focus_known_ns = begun;
    }
    ears.looked_ns = begun;
}

static void leave_hyprland(void) {
    if (!ears.has_watches) return;
    ears.has_watches = false;
    struct text code = {0}, reply = {0};
    add(&code, "repl local B=bloodclicker_%d if B then B.seen=0 for _,b in pairs(B.binds) do b:remove() end bloodclicker_%d=nil end",
        (int)getpid(), (int)getpid());
    ask_hyprland(&code, &reply);
    free(code.data);
    free(reply.data);
}

static bool read_whole(int fd, char *data, size_t size) {
    while (size > 0) {
        ssize_t part = recv(fd, data, size, 0);
        if (part < 0 && errno == EINTR) continue;
        if (part <= 0) return false;
        data += part;
        size -= (size_t)part;
    }
    return true;
}

static bool read_sway(int fd, uint32_t *type, struct text *reply) {
    char header[SWAY_HEADER];
    uint32_t size;
    if (!read_whole(fd, header, sizeof header) || memcmp(header, SWAY_MAGIC, 6) != 0) return false;
    memcpy(&size, header + 6, 4);
    memcpy(type, header + 10, 4);
    if (size > REPLY_BYTES * 16) return false;
    reply->data = malloc(size + 1);
    if (!reply->data) return false;
    reply->data[size] = 0;
    reply->size = size;
    return read_whole(fd, reply->data, size);
}

static bool tell_sway(int fd, uint32_t type, const char *body) {
    uint32_t size = (uint32_t)strlen(body);
    char header[SWAY_HEADER];
    memcpy(header, SWAY_MAGIC, 6);
    memcpy(header + 6, &size, 4);
    memcpy(header + 10, &type, 4);
    return send_whole(fd, header, sizeof header, -1) && send_whole(fd, body, size, -1);
}

static bool ask_sway(uint32_t type, const char *body, struct text *reply) {
    int fd = connect_patiently();
    uint32_t kind;
    bool heard = fd >= 0 && tell_sway(fd, type, body) && read_sway(fd, &kind, reply);
    if (fd >= 0) close(fd);
    return heard;
}

static void send_order(struct order *order) {
    struct text reply = {0};
    if (order->text.size > 0) order->has_failed |= !ask_sway(SWAY_COMMAND, order->text.data, &reply) || strstr(reply.data, "\"success\": false");
    order->text.size = 0;
    free(reply.data);
}

static bool finish_order(struct order *order) {
    send_order(order);
    free(order->text.data);
    return !order->has_failed;
}

static void add_sway_binding(struct order *order, const char *mode, const char *input, int code, unsigned set, const char *locks, bool release, bool bind) {
    int name = is_mouse(code) ? code : code + X_KEY_OFFSET;
    struct text *commands = &order->text;
    add(commands, "%s%s %s%s--locked --inhibited %s%s%s%s%s%s%s%d", mode, bind ? "bindcode --no-warn" : "unbindcode", input, is_mouse(code) ? "--whole-window " : "",
        release ? "--release " : "", locks, set & WITH_CTRL ? "Ctrl+" : "", set & WITH_ALT ? "Mod1+" : "", set & WITH_SHIFT ? "Shift+" : "",
        set & WITH_SUPER ? "Mod4+" : "", set & WITH_ALTGR ? "Mod5+" : "", name);
    if (bind) add(commands, " nop bloodclicker %s %d %u", release ? "up" : "down", code, set);
    add(commands, "; ");
    if (commands->size > COMMAND_BYTES) send_order(order);
}

static void add_sway_bindings(struct order *order, const char *mode, const char *input, int code, unsigned bound, bool bind) {
    static const char *const LOCKS[SWAY_LOCK_SETS] = {"", "Lock+", "Mod2+", "Lock+Mod2+"};
    unsigned sets = bound & AS_START_KEY ? SWAY_MOD_SETS : SWAY_FEW_MOD_SETS;
    for (int locks = 0; locks < SWAY_LOCK_SETS; locks++) {
        if (!(bound & 1u << locks)) continue;
        for (unsigned set = 0; set < sets; set++) {
            add_sway_binding(order, mode, input, code, set, LOCKS[locks], false, bind);
            add_sway_binding(order, mode, input, code, set, LOCKS[locks], true, bind);
        }
    }
}

static const char *read_name(const char *json, char *name, size_t size) {
    const char *at = strchr(json, '"');
    if (!at) return NULL;
    size_t length = 0;
    for (at++; *at && *at != '"'; at++) {
        if (*at == '\\' && at[1]) at++;
        if (length < size - 1) name[length] = *at;
        length++;
    }
    name[length < size ? length : 0] = 0;
    return *at ? at + 1 : NULL;
}

static bool can_quote(const char *name) { return *name && !strchr(name, '\\'); }

static void add_quoted(struct text *text, const char *name) {
    while (*name) {
        size_t plain = strcspn(name, "\"");
        if (plain) add(text, "\"%.*s\"", (int)plain, name);
        name += plain;
        if (*name == '"') {
            add(text, "'\"'");
            name++;
        }
    }
    add(text, " ");
}

static bool is_known_input(const char *line) {
    size_t length = strlen(line);
    for (const char *at = ears.inputs; (at = strstr(at, line)); at += length)
        if ((at == ears.inputs || at[-1] == '\n') && at[length] == '\n') return true;
    return false;
}

static bool note_inputs(const char *json) {
    char name[NAME_BYTES], kind[32], line[NAME_BYTES + 2];
    bool has_new = false;
    for (const char *at = json; at && (at = strstr(at, "\"identifier\": "));) {
        at = read_name(at + strlen("\"identifier\": "), name, sizeof name);
        const char *type = at ? strstr(at, "\"type\": ") : NULL;
        if (!type || !read_name(type + strlen("\"type\": "), kind, sizeof kind) || !can_quote(name)) continue;
        bool is_keyboard = strcmp(kind, "keyboard") == 0, is_pointer = strcmp(kind, "pointer") == 0 || strcmp(kind, "touchpad") == 0;
        snprintf(line, sizeof line, "%c%s", is_keyboard ? 'k' : 'p', name);
        size_t used = strlen(ears.inputs);
        if (!(is_keyboard || is_pointer) || is_known_input(line) || used + strlen(line) + 2 > sizeof ears.inputs) continue;
        snprintf(ears.inputs + used, sizeof ears.inputs - used, "%s\n", line);
        has_new = true;
    }
    return has_new;
}

static void add_on_every_input(struct order *order, const char *mode, int code, unsigned bound, bool bind) {
    char name[NAME_BYTES];
    add_sway_bindings(order, mode, "", code, bound, bind);
    if (!(bound & AS_START_KEY)) return;
    for (const char *at = ears.inputs, *end; (end = strchr(at, '\n')); at = end + 1) {
        if ((*at == 'p') != is_mouse(code)) continue;
        snprintf(name, sizeof name, "%.*s", (int)(end - at - 1), at + 1);
        struct text prefix = {0};
        add(&prefix, "--input-device=");
        add_quoted(&prefix, name);
        add_sway_bindings(order, mode, prefix.data, code, bound, bind);
        free(prefix.data);
    }
}

static void add_in_every_mode(struct order *order, const char *modes, int code, unsigned bound, bool bind) {
    char name[NAME_BYTES];
    bool has_modes = false;
    for (const char *at = modes; at && (at = read_name(at, name, sizeof name)); has_modes = true) {
        if (!can_quote(name)) continue;
        struct text prefix = {0};
        add(&prefix, "mode ");
        add_quoted(&prefix, name);
        add_on_every_input(order, prefix.data, code, bound, bind);
        free(prefix.data);
    }
    if (!has_modes) add_on_every_input(order, "", code, bound, bind);
}

static bool is_lit(const char *pattern) {
    glob_t lights;
    bool lit = false;
    if (glob(pattern, 0, NULL, &lights) == 0) {
        for (size_t i = 0; i < lights.gl_pathc && !lit; i++) {
            FILE *light = fopen(lights.gl_pathv[i], "re");
            int brightness = 0;
            lit = light && fscanf(light, "%d", &brightness) == 1 && brightness > 0;
            if (light) fclose(light);
        }
        globfree(&lights);
    }
    return lit;
}

static unsigned lock_set_now(void) {
    return 1u << ((is_lit("/sys/class/leds/*::capslock/brightness") ? 1 : 0) + (is_lit("/sys/class/leds/*::numlock/brightness") ? 2 : 0));
}

static bool is_modifier(int code) {
    switch (code) {
        case KEY_LEFTCTRL: case KEY_RIGHTCTRL: case KEY_LEFTALT: case KEY_RIGHTALT:
        case KEY_LEFTSHIFT: case KEY_RIGHTSHIFT: case KEY_LEFTMETA: case KEY_RIGHTMETA: return true;
        default: return false;
    }
}

static bool sway_can_bind(int code) { return !is_modifier(code) && code != BTN_LEFT && code != BTN_RIGHT; }

static uint64_t number_after(const char *text, const char *name, uint64_t otherwise) {
    const char *at = strstr(text, name);
    return at ? strtoull(at + strlen(name), NULL, 10) : otherwise;
}

static void learn_inputs(void) {
    struct text reply = {0};
    if (ask_sway(SWAY_INPUTS, "", &reply)) {
        note_inputs(reply.data);
        ears.repeat_delay_ns = number_after(reply.data, "\"repeat_delay\": ", USUAL_REPEAT_DELAY_MS) * MILLISECOND;
        uint64_t rate = number_after(reply.data, "\"repeat_rate\": ", 25);
        ears.repeat_gap_ns = rate ? 1000 * MILLISECOND / rate : 0;
    }
    free(reply.data);
}

static void note_bindings(void) {
    struct notes *notes = keeper_notes();
    memcpy(notes->inputs, ears.inputs, sizeof notes->inputs);
    for (int code = 0; code < CODES; code++) notes->bound[code] = (uint8_t)ears.keys[code].bound;
}

static bool sway_may_still_use(int code) {
    const struct key *key = &ears.keys[code];
    return !is_mouse(code) && (key->down || now_ns() - key->up_from_ns < SURELY_UP_NS);
}

static unsigned wanted_bindings(int code, unsigned other_locks) {
    return code == ears.start_code ? AS_START_KEY | EVERY_LOCK_SET : is_mouse(code) ? 1u : other_locks;
}

static void look_at_sway_mode(void) {
    struct text reply = {0};
    char name[NAME_BYTES];
    const char *at = ask_sway(SWAY_MODE_NOW, "", &reply) ? strstr(reply.data, "\"name\": ") : NULL;
    if (at && read_name(at + strlen("\"name\": "), name, sizeof name)) {
        pthread_mutex_lock(&ears_lock);
        ears.is_in_deaf_mode = !can_quote(name);
        pthread_mutex_unlock(&ears_lock);
    }
    free(reply.data);
}

static void bind_in_sway(void) {
    uint64_t now = now_ns();
    int wanted = 0;
    for (int code = 0; code < CODES; code++) wanted += sway_can_bind(code) && is_recent(ears.keys[code].wanted_ns, now);
    unsigned other_locks = wanted <= FEW_KEYS ? EVERY_LOCK_SET : 0;
    uint8_t to_bind[CODES] = {0}, to_unbind[CODES] = {0};
    bool binds = false, unbinds = false;
    for (int code = 0; code < CODES; code++) {
        struct key *key = &ears.keys[code];
        bool recent = is_recent(key->wanted_ns, now);
        if (!sway_can_bind(code)) {
            key->known = recent;
            continue;
        }
        if (sway_may_still_use(code)) continue;
        if (key->may_be_gone) {
            key->may_be_gone = key->known = false;
            key->bound = 0;
        }
        if (recent) {
            if (!other_locks && !key->bound) other_locks = 1u | lock_set_now();
            unsigned missing = wanted_bindings(code, other_locks) & ~key->bound;
            if (!missing) continue;
            to_bind[code] = (uint8_t)(missing & AS_START_KEY ? AS_START_KEY | EVERY_LOCK_SET : missing);
            key->bound |= to_bind[code];
            binds = true;
        } else if (key->bound) {
            to_unbind[code] = (uint8_t)key->bound;
            key->bound = 0;
            key->known = key->down = false;
            unbinds = true;
        }
    }
    if (!binds && !unbinds) return;
    if (binds) {
        pthread_mutex_unlock(&ears_lock);
        learn_inputs();
        pthread_mutex_lock(&ears_lock);
        keeper_begin();
        note_bindings();
    }
    pthread_mutex_unlock(&ears_lock);
    struct text modes = {0};
    bool is_done = ask_sway(SWAY_MODES, "", &modes);
    if (binds) look_at_sway_mode();
    if (unbinds) {
        struct order order = {0};
        struct text tick = {0}, heard = {0};
        for (int code = 0; code < CODES; code++)
            if (to_unbind[code]) add_in_every_mode(&order, modes.data, code, to_unbind[code], false);
        finish_order(&order);
        add(&tick, "bloodclicker %d", (int)getpid());
        ask_sway(SWAY_TICK, tick.data, &heard);
        free(tick.data);
        free(heard.data);
    }
    if (binds) {
        struct order order = {0};
        for (int code = 0; code < CODES; code++) {
            if (to_bind[code] & AS_START_KEY) add_in_every_mode(&order, modes.data, code, to_bind[code], true);
            else if (to_bind[code]) add_sway_bindings(&order, "", "", code, to_bind[code], true);
        }
        is_done &= finish_order(&order);
    }
    pthread_mutex_lock(&ears_lock);
    free(ears.modes);
    ears.modes = modes.data;
    for (int code = 0; code < CODES; code++) {
        if (!to_bind[code]) continue;
        ears.keys[code].known |= is_done;
        ears.keys[code].may_be_gone |= !is_done;
    }
    if (binds && is_done) ears.failing_from_ns = 0;
    else if (binds && !ears.failing_from_ns) ears.failing_from_ns = now;
    if (unbinds) note_bindings();
}

static bool is_focused_in(const char *tree) {
    const char *focused = strstr(tree, "\"focused\": true");
    const char *owner = focused ? strstr(focused, "\"pid\": ") : NULL;
    const char *next = focused ? strstr(focused + 1, "\"focused\": ") : NULL;
    return owner && (!next || owner < next) && runs_this_program((pid_t)number_after(owner, "\"pid\": ", 0));
}

static void look_at_sway_focus(void) {
    uint64_t begun = now_ns();
    if (!is_recent(ears.focus_wanted_ns, begun)) return;
    pthread_mutex_unlock(&ears_lock);
    struct text tree = {0};
    bool heard = ask_sway(SWAY_TREE, "", &tree);
    bool has_focus = heard && is_focused_in(tree.data);
    free(tree.data);
    pthread_mutex_lock(&ears_lock);
    if (!heard) return;
    ears.has_focus = has_focus;
    ears.focus_known_ns = begun;
}

static bool has_sway_bindings(void) {
    if (ears.desktop != SWAY) return false;
    for (int code = 0; code < CODES; code++)
        if (ears.keys[code].bound) return true;
    return false;
}

static void bind_again_later(void) {
    for (int code = 0; code < CODES; code++) ears.keys[code].may_be_gone = ears.keys[code].bound != 0;
}

static bool hear_mode(const char *event) {
    static const char WAY[] = "\"change\": ";
    char name[NAME_BYTES];
    const char *at = strstr(event, WAY), *end = at ? read_name(at + strlen(WAY), name, sizeof name) : NULL;
    if (!end) return true;
    at += strlen(WAY);
    ears.is_in_deaf_mode = !can_quote(name);
    char *quoted = strndup(at, (size_t)(end - at));
    bool is_known = !quoted || !ears.modes || strstr(ears.modes, quoted);
    free(quoted);
    return is_known;
}

static void hear_sway_change(uint32_t type, const char *event) {
    char own[32];
    snprintf(own, sizeof own, "bloodclicker %d\"", (int)getpid());
    bool reloaded = type == SWAY_WORKSPACE_EVENT && strstr(event, "\"change\": \"reload\"");
    bool other_left = type == SWAY_TICK_EVENT && strstr(event, "bloodclicker ") && !strstr(event, own);
    bool has_new_input = type == SWAY_INPUT_EVENT && strstr(event, "\"change\": \"added\"") && note_inputs(event);
    bool has_new_mode = type == SWAY_MODE_EVENT && !hear_mode(event);
    if (reloaded || other_left) bind_again_later();
    if (has_new_input || has_new_mode) ears.keys[ears.start_code].may_be_gone = ears.keys[ears.start_code].bound != 0;
}

static void hear_sway_event(const char *event, uint64_t now) {
    const char *command = strstr(event, "nop bloodclicker ");
    char way[8];
    int code;
    unsigned set;
    if (!command || sscanf(command, "nop bloodclicker %7s %d %u", way, &code, &set) != 3 || code < 0 || code >= CODES) return;
    struct key *key = &ears.keys[code];
    bool repeats = key->down;
    key->down = strcmp(way, "down") == 0;
    if (key->down && !repeats) key->pressed_ns = now;
    if (!key->down) key->up_from_ns = now;
    ears.sway_modifiers = set;
    uint64_t next = repeats ? ears.repeat_gap_ns * 3 : ears.repeat_delay_ns;
    key->down_until_ns = ears.repeat_gap_ns && !is_mouse(code) ? now + next + REPEAT_SLACK_NS : UINT64_MAX;
}

static int subscribe_to_sway(void) {
    int fd = connect_patiently();
    uint32_t type;
    struct text reply = {0};
    bool heard = fd >= 0 && tell_sway(fd, SWAY_SUBSCRIBE, "[\"binding\",\"workspace\",\"tick\",\"mode\",\"input\"]") && read_sway(fd, &type, &reply) && strstr(reply.data, "true");
    free(reply.data);
    if (heard) return fd;
    if (fd >= 0) close(fd);
    return -1;
}

static bool hear_sway(int patience_ms) {
    int fd = ears.events;
    pthread_mutex_unlock(&ears_lock);
    bool ready = poll(&(struct pollfd){.fd = fd, .events = POLLIN}, 1, patience_ms) > 0;
    uint32_t type = 0;
    struct text event = {0};
    bool heard = ready && read_sway(fd, &type, &event);
    pthread_mutex_lock(&ears_lock);
    uint64_t now = now_ns();
    if (heard && type == SWAY_BINDING_EVENT) hear_sway_event(event.data, now);
    else if (heard) hear_sway_change(type, event.data);
    if (ready && !heard) {
        close(ears.events);
        ears.events = -1;
        ears.desktop = UNKNOWN;
    }
    free(event.data);
    return heard;
}

static void listen_to_sway(void) {
    for (int patience_ms = LOOK_EVERY_NS / MILLISECOND / 2; hear_sway(patience_ms); patience_ms = 0) continue;
    uint64_t now = now_ns();
    for (int code = 0; code < CODES; code++)
        if (ears.keys[code].down && now > ears.keys[code].down_until_ns) ears.keys[code].down = false;
}

static void look(void) {
    if (ears.desktop == HYPRLAND) {
        look_at_hyprland();
        pthread_cond_broadcast(&answered);
        if (!ears.urgent && !ears.closing) wait_for(&asked, LOOK_EVERY_NS);
        ears.urgent = false;
    } else {
        bind_in_sway();
        look_at_sway_focus();
        pthread_cond_broadcast(&answered);
        listen_to_sway();
    }
}

static void leave_sway(uint64_t patience_ns) {
    for (int code = 0; code < CODES; code++) ears.keys[code].wanted_ns = 0;
    uint64_t begun = now_ns();
    while (has_sway_bindings() && now_ns() - begun < patience_ns) look();
}

static void *keep_listening(void *unused) {
    pthread_mutex_lock(&ears_lock);
    while (!ears.closing && ears.desktop != UNKNOWN) {
        if (wants_anything(now_ns()) || has_sway_bindings()) {
            look();
        } else {
            if (ears.desktop == HYPRLAND) leave_hyprland();
            for (int code = 0; code < CODES; code++) ears.keys[code].known = false;
            pthread_cond_wait(&asked, &ears_lock);
        }
    }
    if (ears.desktop == HYPRLAND) leave_hyprland();
    if (ears.desktop == SWAY) leave_sway(LEAVE_PATIENCE_NS);
    ears.running = false;
    ears.lost = !ears.closing;
    pthread_cond_broadcast(&answered);
    pthread_mutex_unlock(&ears_lock);
    return unused;
}

static bool belongs_to(pid_t server) {
    int fd = connect_to(ears.path);
    bool same = fd >= 0 && server > 0 && server_of(fd) == server;
    if (fd >= 0) close(fd);
    return same;
}

static bool hyprland_answers(void) {
    struct text code = {0}, reply = {0};
    add(&code, "repl return hl.is_key_down(9) and 'yes' or 'no'");
    bool answers = ask_hyprland(&code, &reply) && (strncmp(reply.data, "yes", 3) == 0 || strncmp(reply.data, "no", 2) == 0);
    free(code.data);
    free(reply.data);
    return answers;
}

static enum desktop find_desktop(pid_t server) {
    const char *folder = getenv("XDG_RUNTIME_DIR");
    const char *instance = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    const char *sway = getenv("SWAYSOCK");
    if (folder && instance && *instance) {
        int size = snprintf(ears.path, sizeof ears.path, "%s/hypr/%s/.socket.sock", folder, instance);
        if (size > 0 && (size_t)size < sizeof ears.path && belongs_to(server) && hyprland_answers()) return HYPRLAND;
    }
    if (sway && *sway) {
        int size = snprintf(ears.path, sizeof ears.path, "%s", sway);
        if (size > 0 && (size_t)size < sizeof ears.path && belongs_to(server) && (ears.events = subscribe_to_sway()) >= 0) return SWAY;
    }
    return UNKNOWN;
}

bool ears_open(pid_t server) {
    pthread_mutex_lock(&ears_lock);
    if (!ears.running && !ears.closing && (ears.desktop = find_desktop(server)) != UNKNOWN) {
        sigset_t all, before;
        sigfillset(&all);
        pthread_sigmask(SIG_BLOCK, &all, &before);
        ears.running = pthread_create(&ears.thread, NULL, keep_listening, NULL) == 0;
        pthread_sigmask(SIG_SETMASK, &before, NULL);
        if (ears.running) pthread_detach(ears.thread);
        ears.lost &= !ears.running;
    }
    bool running = ears.running;
    pthread_mutex_unlock(&ears_lock);
    return running;
}

bool ears_hear_keys(void) {
    pthread_mutex_lock(&ears_lock);
    bool hears = ears.running && ears.desktop != UNKNOWN;
    pthread_mutex_unlock(&ears_lock);
    return hears;
}

bool ears_are_lost(void) {
    pthread_mutex_lock(&ears_lock);
    struct key *start = &ears.keys[ears.start_code];
    if (start->bound) start->wanted_ns = now_ns();
    bool lost = ears.lost || (ears.desktop == SWAY && (start->may_be_gone || (start->bound && (!start->known || ears.is_in_deaf_mode)))) || (ears.failing_from_ns && now_ns() - ears.failing_from_ns > DEAF_AFTER_NS);
    pthread_mutex_unlock(&ears_lock);
    return lost;
}

void ears_listen_for(uint32_t code) {
    pthread_mutex_lock(&ears_lock);
    ears.start_code = code < CODES ? (int)code : 0;
    ears.cannot_hear_start_code = code >= CODES || (code && !sway_can_bind((int)code));
    pthread_mutex_unlock(&ears_lock);
}

bool ears_can_hear_start_key(void) {
    pthread_mutex_lock(&ears_lock);
    bool can = ears.desktop != SWAY || !ears.cannot_hear_start_code;
    pthread_mutex_unlock(&ears_lock);
    return can;
}

void ears_give_back(pid_t server, const uint8_t *bound, const char *inputs) {
    pthread_mutex_lock(&ears_lock);
    ears.desktop = find_desktop(server);
    if (ears.desktop == SWAY) {
        snprintf(ears.inputs, sizeof ears.inputs, "%s", inputs);
        learn_inputs();
        uint64_t surely_up_ns = now_ns() + ears.repeat_delay_ns + REPEAT_SLACK_NS;
        for (int code = 0; code < CODES; code++) {
            struct key *key = &ears.keys[code];
            key->bound = bound[code];
            key->down = bound[code] && !is_mouse(code);
            key->down_until_ns = surely_up_ns;
        }
        leave_sway(GIVE_BACK_PATIENCE_NS);
    }
    pthread_mutex_unlock(&ears_lock);
}

bool ears_know_pointer(void) {
    pthread_mutex_lock(&ears_lock);
    bool knows = ears.running && ears.desktop == HYPRLAND;
    pthread_mutex_unlock(&ears_lock);
    return knows;
}

static void hurry(void) {
    ears.urgent = true;
    pthread_cond_signal(&asked);
}

bool ears_is_down(uint32_t code) {
    if (code >= CODES) return false;
    pthread_mutex_lock(&ears_lock);
    struct key *key = &ears.keys[code];
    uint64_t begun = now_ns();
    key->wanted_ns = begun;
    while (ears.running && !key->known && now_ns() - begun < PATIENCE_NS) {
        hurry();
        wait_for(&answered, PATIENCE_NS);
    }
    bool down = ears.running && (key->down || (key->pressed_ns && now_ns() - key->pressed_ns < SHORTEST_PRESS_NS));
    if (ears.desktop == SWAY && is_modifier((int)code)) {
        unsigned held = ears.sway_modifiers;
        down = (code == KEY_LEFTCTRL && held & WITH_CTRL) || (code == KEY_LEFTALT && held & WITH_ALT) || (code == KEY_LEFTSHIFT && held & WITH_SHIFT);
    }
    pthread_mutex_unlock(&ears_lock);
    return down;
}

static bool wait_for_look(const bool *knows, uint64_t *wanted_ns) {
    uint64_t begun = now_ns();
    *wanted_ns = begun;
    while (ears.running && ears.desktop == HYPRLAND && now_ns() - begun < PATIENCE_NS) {
        if (*knows && ears.looked_ns > ears.moved_ns && ears.looked_ns + FRESH_NS > begun) return true;
        hurry();
        wait_for(&answered, PATIENCE_NS);
    }
    return false;
}

bool ears_pointer(int32_t *x, int32_t *y) {
    pthread_mutex_lock(&ears_lock);
    bool known = wait_for_look(&ears.knows_pointer, &ears.pointer_wanted_ns);
    *x = ears.x;
    *y = ears.y;
    pthread_mutex_unlock(&ears_lock);
    return known;
}

bool ears_is_over_self(void) {
    pthread_mutex_lock(&ears_lock);
    bool over = wait_for_look(&ears.knows_self, &ears.self_wanted_ns) && ears.over_self;
    pthread_mutex_unlock(&ears_lock);
    return over;
}

bool ears_has_focus(void) {
    pthread_mutex_lock(&ears_lock);
    uint64_t begun = now_ns();
    ears.focus_wanted_ns = begun;
    while (ears.running && ears.focus_known_ns + FRESH_FOCUS_NS < begun && now_ns() - begun < PATIENCE_NS) {
        hurry();
        wait_for(&answered, PATIENCE_NS);
    }
    bool has_focus = ears.running && ears.has_focus && ears.focus_known_ns + FRESH_FOCUS_NS >= begun;
    pthread_mutex_unlock(&ears_lock);
    return has_focus;
}

void ears_note_move(void) {
    pthread_mutex_lock(&ears_lock);
    ears.moved_ns = now_ns();
    pthread_mutex_unlock(&ears_lock);
}

void ears_close(void) {
    pthread_mutex_lock(&ears_lock);
    ears.closing = true;
    uint64_t begun = now_ns();
    while (ears.running && now_ns() - begun < LEAVE_PATIENCE_NS + 2 * PATIENCE_NS) {
        pthread_cond_signal(&asked);
        wait_for(&answered, PATIENCE_NS);
    }
    pthread_mutex_unlock(&ears_lock);
}
