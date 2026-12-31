#include "shortcuts.h"
#include "keeper.h"
#include "keynames.h"
#include "patience.h"
#include "portal.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MILLISECOND 1000000ull
#define FORGET_NS (2000 * MILLISECOND)
#define STEADY_NS (300 * MILLISECOND)
#define SHORTEST_PRESS_NS (40 * MILLISECOND)
#define LEAVE_PATIENCE_NS (500 * MILLISECOND)
#define SIGNAL_LOOK_NS (100 * MILLISECOND)
#define RETRY_NS (1000 * MILLISECOND)
#define LOST_PATIENCE_NS (10000 * MILLISECOND)
#define LOOK_MS 25
#define ANSWER_MS 5000
#define FEW_KEYS 8
#define REASSIGN_NS (500 * MILLISECOND)
#define VERDICT_PATIENCE_NS (1000 * MILLISECOND)
#define LOOKUP_NS (1000 * MILLISECOND)
#define LOOKUP_TRIES 3
#define LOOKUP_BYTES (1 << 20)
#define MODIFIER_SETS 16
#define CODES KEY_NAME_CODES
#define NEWS_BYTES 64
#define LEFT_KDE 2
#define QT_SHIFT 0x02000000u
#define QT_CTRL 0x04000000u
#define QT_ALT 0x08000000u
#define QT_META 0x10000000u
#define TAKE_THESE_KEYS_NOW 6u
#define GLOBAL_SHORTCUTS "org.freedesktop.portal.GlobalShortcuts"
#define PROPERTIES "org.freedesktop.DBus.Properties"
#define GNOME_SETTINGS "ca.desrt.dconf.Writer"
#define KDE_LOCK "org.freedesktop.ScreenSaver"
#define GNOME_LOCK "org.gnome.ScreenSaver"
#define GNOME_SHELL "org.gnome.Shell"
#define GNOME_SHELL_PATH "/org/gnome/Shell"
#define GNOME_BACKEND "org.freedesktop.impl.portal.desktop.gnome"
#define ACCEL "org.kde.kglobalaccel"
#define ACCEL_PATH "/kglobalaccel"
#define ACCEL_INTERFACE "org.kde.KGlobalAccel"

enum desktop { NONE, KDE, PORTAL_DESKTOP };

struct chord {
    uint32_t code;
    uint32_t modifiers;
};

struct key {
    uint64_t wanted_ns;
    uint64_t steady_from_ns;
    uint64_t pressed_ns;
    uint32_t bound;
    uint32_t modifiers;
    uint32_t taken;
    bool must_look;
    bool is_down;
    bool is_settled;
};

static pthread_mutex_t shortcuts_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;

static struct {
    enum desktop desktop;
    bool is_running;
    bool is_closing;
    bool is_deaf;
    bool is_refused;
    bool is_installed;
    bool is_shut_out;
    uint64_t lost_ns;
    bool is_locked;
    bool is_in_overview;
    struct key keys[CODES];
    struct chord told;
    struct chord bound;
    struct chord denied;
    struct chord taken;
    struct chord looked_up;
    struct chord moved;
    uint64_t bind_again_ns;
    struct bus bus;
    char session[200];
    char orphan[200];
    int news;
    unsigned news_count;
    char last_news[NEWS_BYTES];
} self = {.bus = {.fd = -1, .arrived_fd = -1}, .news = -1};

static struct {
    pid_t pid;
    int answers;
    struct chord chord;
    uint64_t begun_ns;
    unsigned late_tries;
    char *text;
    size_t size;
} lookup = {.answers = -1};

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static void wait_for_change(uint64_t patience_ns) {
    uint64_t until = now_ns() + patience_ns;
    struct timespec at = {.tv_sec = (time_t)(until / 1000000000ull), .tv_nsec = (long)(until % 1000000000ull)};
    pthread_cond_clockwait(&changed, &shortcuts_lock, CLOCK_MONOTONIC, &at);
}

static bool is_same(struct chord a, struct chord b) { return a.code == b.code && a.modifiers == b.modifiers; }

static bool can_be_heard(struct chord chord) {
    return name_of_key(chord.code).xkb && !(chord.modifiers & SHORTCUT_CTRL && chord.modifiers & SHORTCUT_ALT);
}

static bool is_recent(uint64_t wanted_ns, uint64_t now) { return wanted_ns && now - wanted_ns < FORGET_NS; }

static uint32_t modifier_of(uint32_t code) {
    switch (code) {
        case KEY_LEFTCTRL: return SHORTCUT_CTRL;
        case KEY_LEFTALT: return SHORTCUT_ALT;
        case KEY_LEFTSHIFT: return SHORTCUT_SHIFT;
        default: return 0;
    }
}

static void name_action(char *name, size_t size, uint32_t code, uint32_t modifiers) {
    snprintf(name, size, "start-%u-%u", modifiers, code);
}

static bool read_action(const char *name, struct chord *chord) {
    unsigned modifiers, code;
    if (sscanf(name, "start-%u-%u", &modifiers, &code) != 2 || code >= CODES || modifiers >= MODIFIER_SETS) return false;
    *chord = (struct chord){.code = code, .modifiers = modifiers};
    return true;
}

static bool read_news(char news[NEWS_BYTES]) {
    ssize_t size = self.news >= 0 ? pread(self.news, news, NEWS_BYTES - 1, 0) : -1;
    news[size > 0 ? size : 0] = 0;
    return size > 0;
}

static void open_news(void) {
    const char *folder = getenv("XDG_RUNTIME_DIR");
    char path[512];
    int size = folder && *folder == '/' ? snprintf(path, sizeof path, "%s/bloodclicker.start-key", folder) : -1;
    if (self.news >= 0 || size < 0 || (size_t)size >= sizeof path) return;
    self.news = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    read_news(self.last_news);
}

static void tell_other_bloodclickers(struct chord chord, int down) {
    char news[NEWS_BYTES] = "";
    snprintf(news, sizeof news, "%d %u %u %u %d", (int)getpid(), ++self.news_count, chord.modifiers, chord.code, down);
    if (self.news >= 0 && pwrite(self.news, news, sizeof news - 1, 0) > 0) memcpy(self.last_news, news, sizeof news);
}

static void put_kde_action(struct packet *body, uint32_t code, uint32_t modifiers) {
    char action[32], title[96];
    name_action(action, sizeof action, code, modifiers);
    snprintf(title, sizeof title, "Start or stop with %s%s%s%s%s", modifiers & SHORTCUT_SUPER ? "Meta+" : "", modifiers & SHORTCUT_CTRL ? "Ctrl+" : "", modifiers & SHORTCUT_ALT ? "Alt+" : "",
             modifiers & SHORTCUT_SHIFT ? "Shift+" : "", name_of_key(code).xkb);
    size_t parts = begin_array(body, 4);
    put_text(body, "bloodclicker");
    put_text(body, action);
    put_text(body, "Bloodclicker");
    put_text(body, title);
    end_array(body, parts, 4);
}

static bool ask_kde(const char *member, const char *signature, struct packet *body, struct heard *reply) {
    bool is_done = bus_ask(&self.bus, (struct call){ACCEL, ACCEL_PATH, ACCEL_INTERFACE, member, signature}, body, reply, ANSWER_MS);
    drop_packet(body);
    return is_done;
}

static uint32_t qt_shortcut(uint32_t code, uint32_t modifiers) {
    return name_of_key(code).qt | (modifiers & SHORTCUT_CTRL ? QT_CTRL : 0) | (modifiers & SHORTCUT_ALT ? QT_ALT : 0) | (modifiers & SHORTCUT_SHIFT ? QT_SHIFT : 0) | (modifiers & SHORTCUT_SUPER ? QT_META : 0);
}

static void put_qt_keys(struct packet *body, uint32_t shortcut) {
    size_t keys = begin_array(body, 4);
    put_u32(body, shortcut);
    for (int i = 0; i < 3; i++) put_u32(body, 0);
    end_array(body, keys, 4);
}

static void skip_facts(struct reader *body) {
    size_t size = get_u32(body);
    get_padding(body, 8);
    body->at += size;
    body->is_broken |= body->at > body->size;
}

static void skip_numbers(struct reader *body) {
    for (uint32_t count = get_u32(body) / 4; count > 0 && !body->is_broken; count--) get_u32(body);
}

static bool is_used_by_kde(uint32_t shortcut) {
    struct packet body = {0};
    struct heard reply;
    put_padding(&body, 8);
    put_qt_keys(&body, shortcut);
    put_padding(&body, 8);
    put_u32(&body, 0);
    if (!ask_kde("globalShortcutsByKey", "(ai)(i)", &body, &reply)) return false;
    struct reader *users = &reply.body;
    size_t size = get_u32(users);
    get_padding(users, 8);
    for (size_t end = users->at + size; users->at < end && !users->is_broken;) {
        get_padding(users, 8);
        const char *facts[6];
        for (size_t i = 0; i < sizeof facts / sizeof *facts; i++) facts[i] = get_text(users);
        if (users->is_broken) return false;
        if (!strstr(facts[2], "bloodclicker")) return true;
        skip_numbers(users);
        skip_numbers(users);
    }
    return false;
}

static void note_taken(uint32_t code, uint32_t modifiers, bool is_taken) {
    pthread_mutex_lock(&shortcuts_lock);
    if (is_taken) self.keys[code].taken |= 1u << modifiers;
    else self.keys[code].taken &= ~(1u << modifiers);
    pthread_mutex_unlock(&shortcuts_lock);
}

static void bind_in_kde(uint32_t code, uint32_t modifiers) {
    struct packet body = {0};
    struct heard reply;
    put_kde_action(&body, code, modifiers);
    if (!ask_kde("doRegister", "as", &body, &reply)) return;
    put_kde_action(&body, code, modifiers);
    size_t sequences = begin_array(&body, 8);
    put_padding(&body, 8);
    put_qt_keys(&body, qt_shortcut(code, modifiers));
    end_array(&body, sequences, 8);
    put_u32(&body, TAKE_THESE_KEYS_NOW);
    bool is_taken = !ask_kde("setShortcutKeys", "asa(ai)u", &body, &reply) || get_u32(&reply.body) == 0;
    is_taken = is_taken || is_used_by_kde(qt_shortcut(code, modifiers));
    note_taken(code, modifiers, is_taken);
    pthread_mutex_lock(&shortcuts_lock);
    if (!self.bus.is_deserted) {
        self.is_deaf = false;
        self.lost_ns = 0;
    }
    pthread_mutex_unlock(&shortcuts_lock);
}

static void unbind_in_kde(uint32_t code, uint32_t modifiers) {
    struct packet body = {0};
    struct heard reply;
    put_kde_action(&body, code, modifiers);
    ask_kde("setInactive", "as", &body, &reply);
}

static void change_kde_key(uint32_t code, bool wanted) {
    for (uint32_t modifiers = 0; modifiers < MODIFIER_SETS; modifiers++) {
        if (wanted) bind_in_kde(code, modifiers);
        else unbind_in_kde(code, modifiers);
    }
}

static void look_again_in_kde(void) {
    pthread_mutex_lock(&shortcuts_lock);
    struct chord told = self.told;
    bool must_look = told.code < CODES && self.keys[told.code].must_look && self.keys[told.code].bound;
    pthread_mutex_unlock(&shortcuts_lock);
    if (!must_look) return;
    note_taken(told.code, told.modifiers, is_used_by_kde(qt_shortcut(told.code, told.modifiers)));
    pthread_mutex_lock(&shortcuts_lock);
    self.keys[told.code].must_look = false;
    self.keys[told.code].is_settled = !self.bus.is_deserted && !self.bind_again_ns;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&shortcuts_lock);
}

static void bind_wanted_in_kde(bool leaving) {
    uint32_t changes[CODES], count = 0, wanted = 0;
    bool binds = false, unbinds = false;
    uint64_t now = now_ns();
    pthread_mutex_lock(&shortcuts_lock);
    for (uint32_t code = 0; code < CODES; code++) wanted += name_of_key(code).qt && is_recent(self.keys[code].wanted_ns, now);
    for (uint32_t code = 0; code < CODES; code++) {
        struct key *key = &self.keys[code];
        bool is_wanted = !leaving && name_of_key(code).qt && is_recent(key->wanted_ns, now);
        if (is_wanted == (key->bound != 0) || (is_wanted && wanted > FEW_KEYS)) continue;
        key->bound = is_wanted;
        if (!is_wanted) key->is_down = false;
        key->is_settled = false;
        changes[count++] = code;
        binds |= is_wanted;
    }
    pthread_mutex_unlock(&shortcuts_lock);
    if (binds) keeper_begin();
    struct notes *notes = keeper_notes();
    for (uint32_t i = 0; i < count; i++) {
        struct key *key = &self.keys[changes[i]];
        bool is_wanted = !leaving && key->bound;
        if (is_wanted) notes->bound_in_kde[changes[i]] = 1;
        change_kde_key(changes[i], is_wanted);
        if (!is_wanted) notes->bound_in_kde[changes[i]] = 0;
        unbinds |= !is_wanted;
        pthread_mutex_lock(&shortcuts_lock);
        key->is_settled = key->bound && !self.bus.is_deserted;
        pthread_cond_broadcast(&changed);
        pthread_mutex_unlock(&shortcuts_lock);
    }
    if (unbinds) tell_other_bloodclickers((struct chord){0}, LEFT_KDE);
}

static void bind_again_in_kde(void) {
    pthread_mutex_lock(&shortcuts_lock);
    for (uint32_t code = 0; code < CODES; code++) self.keys[code].bound = self.keys[code].is_settled = false;
    pthread_mutex_unlock(&shortcuts_lock);
}

static struct chord wanted_chord(void) {
    if (self.told.code) return self.told;
    uint64_t now = now_ns();
    struct chord steadiest = {0};
    uint64_t oldest = now - STEADY_NS;
    for (uint32_t code = 0; code < CODES; code++) {
        const struct key *key = &self.keys[code];
        if (code == KEY_ESC || !name_of_key(code).xkb || !is_recent(key->wanted_ns, now) || key->steady_from_ns >= oldest) continue;
        steadiest = (struct chord){.code = code};
        oldest = key->steady_from_ns;
    }
    return steadiest;
}

static bool is_same_shortcut(const char *shortcut, size_t size, struct chord chord) {
    static const struct { const char *name; uint32_t bit; } MODIFIERS[] = {
        {"<Control>", SHORTCUT_CTRL}, {"<Ctrl>", SHORTCUT_CTRL}, {"<Primary>", SHORTCUT_CTRL}, {"<Alt>", SHORTCUT_ALT}, {"<Mod1>", SHORTCUT_ALT},
        {"<Shift>", SHORTCUT_SHIFT}, {"<Super>", SHORTCUT_SUPER}, {"<Mod4>", SHORTCUT_SUPER}, {"<Meta>", SHORTCUT_SUPER}};
    uint32_t modifiers = 0;
    const char *end = shortcut + size;
    while (shortcut < end && *shortcut == '<') {
        const char *close = memchr(shortcut, '>', (size_t)(end - shortcut));
        if (!close) return false;
        for (size_t i = 0; i < sizeof MODIFIERS / sizeof *MODIFIERS; i++)
            if (strncasecmp(shortcut, MODIFIERS[i].name, strlen(MODIFIERS[i].name)) == 0) modifiers |= MODIFIERS[i].bit;
        shortcut = close + 1;
    }
    const char *key = name_of_key(chord.code).xkb;
    size_t length = (size_t)(end - shortcut);
    return modifiers == chord.modifiers && strlen(key) == length && strncasecmp(shortcut, key, length) == 0;
}

static const char LIST_SHORTCUTS_OF_GNOME[] =
    "exec 2>/dev/null; keys=org.gnome.settings-daemon.plugins.media-keys; "
    "for schema in org.gnome.desktop.wm.keybindings org.gnome.mutter.keybindings org.gnome.mutter.wayland.keybindings org.gnome.shell.keybindings $keys; do "
    "gsettings list-recursively $schema; done; "
    "for path in $(gsettings get $keys custom-keybindings | tr -d \"[],'\"); do "
    "case $(gsettings get $keys.custom-keybinding:$path command) in *'bloodclicker toggle'*) ;; "
    "*) gsettings get $keys.custom-keybinding:$path binding ;; esac; done";

static bool is_used_by_gnome(const char *list, struct chord chord) {
    bool is_used = false;
    for (const char *line = list; line; line = strchr(line, '\n')) {
        line += *line == '\n';
        const char *stop = line + strcspn(line, "\n");
        for (const char *at = strchr(line, '\''), *end; at && at < stop && (end = strchr(at + 1, '\'')) && end < stop; at = strchr(end + 1, '\''))
            is_used |= is_same_shortcut(at + 1, (size_t)(end - at - 1), chord);
    }
    return is_used;
}

static void end_lookup(void) {
    if (lookup.pid > 0) {
        kill(-lookup.pid, SIGKILL);
        while (waitpid(lookup.pid, NULL, 0) < 0 && errno == EINTR) continue;
    }
    if (lookup.answers >= 0) close(lookup.answers);
    free(lookup.text);
    lookup.pid = 0;
    lookup.answers = -1;
    lookup.text = NULL;
    lookup.size = 0;
}

static bool begin_lookup(struct chord chord) {
    char *const command[] = {"sh", "-c", (char *)LIST_SHORTCUTS_OF_GNOME, NULL};
    int ends[2];
    if (pipe2(ends, O_CLOEXEC) != 0) return false;
    fcntl(ends[0], F_SETFL, O_NONBLOCK);
    posix_spawnattr_t way;
    posix_spawn_file_actions_t files;
    sigset_t none, all;
    sigemptyset(&none);
    sigfillset(&all);
    posix_spawnattr_init(&way);
    posix_spawnattr_setflags(&way, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setsigmask(&way, &none);
    posix_spawnattr_setsigdefault(&way, &all);
    posix_spawnattr_setpgroup(&way, 0);
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&files, ends[1], STDOUT_FILENO);
    if (posix_spawn(&lookup.pid, "/bin/sh", &files, &way, command, environ) != 0) lookup.pid = 0;
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&way);
    close(ends[1]);
    lookup.answers = ends[0];
    lookup.chord = chord;
    lookup.begun_ns = now_ns();
    lookup.text = calloc(1, LOOKUP_BYTES);
    if (lookup.pid && lookup.text) return true;
    end_lookup();
    return false;
}

static bool is_lookup_over(void) {
    while (lookup.size < LOOKUP_BYTES - 1) {
        ssize_t size = read(lookup.answers, lookup.text + lookup.size, LOOKUP_BYTES - 1 - lookup.size);
        if (size < 0 && errno == EINTR) continue;
        if (size <= 0) return size == 0;
        lookup.size += (size_t)size;
    }
    return true;
}

static void note_use_in_gnome(struct chord chord, bool is_used) {
    if (is_used) {
        portal_close_session(&self.bus, self.session);
        *self.session = 0;
    }
    lookup.late_tries = 0;
    pthread_mutex_lock(&shortcuts_lock);
    self.looked_up = chord;
    if (is_used) self.bound = (struct chord){0};
    else if (is_same(self.taken, self.denied)) self.denied = (struct chord){0};
    self.taken = is_used ? chord : (struct chord){0};
    if (is_used) self.denied = chord;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&shortcuts_lock);
}

static bool may_bind_after_lookup(void) {
    pthread_mutex_lock(&shortcuts_lock);
    struct chord wanted = wanted_chord();
    bool is_known = is_same(wanted, self.looked_up);
    pthread_mutex_unlock(&shortcuts_lock);
    if (lookup.pid && !is_same(wanted, lookup.chord)) {
        end_lookup();
        lookup.late_tries = 0;
    }
    if (is_known) return true;
    bool can_look = can_be_heard(wanted) && (lookup.pid || begin_lookup(wanted));
    if (!can_look) {
        note_use_in_gnome(wanted, false);
    } else if (is_lookup_over()) {
        note_use_in_gnome(wanted, is_used_by_gnome(lookup.text, wanted));
        end_lookup();
    } else if (now_ns() - lookup.begun_ns > LOOKUP_NS) {
        end_lookup();
        if (++lookup.late_tries == LOOKUP_TRIES) note_use_in_gnome(wanted, false);
    } else return lookup.late_tries > 0;
    return true;
}

static bool names_key(const char *text, const char *key) {
    size_t length = strlen(key);
    for (const char *at = text; (at = strcasestr(at, key)); at++)
        if ((at == text || !isalnum((unsigned char)at[-1])) && !isalnum((unsigned char)at[length])) return true;
    return false;
}

static bool can_be_shortcut(const char *description, struct chord chord) {
    const char *modifiers = strchr(description, '<');
    if (!modifiers) return !chord.modifiers && names_key(description, name_of_key(chord.code).xkb);
    return is_same_shortcut(modifiers, strcspn(modifiers, " "), chord);
}

static bool note_shortcuts(struct reader list, struct chord chord) {
    bool is_ours_there = false;
    char wanted[32], description[128];
    name_action(wanted, sizeof wanted, chord.code, chord.modifiers);
    size_t size = get_u32(&list);
    get_padding(&list, 8);
    for (size_t end = list.at + size; list.at < end && !list.is_broken;) {
        get_padding(&list, 8);
        const char *action = get_text(&list);
        struct reader facts = list;
        skip_facts(&list);
        if (strcmp(action, wanted) != 0 || !find_text_option(facts, "trigger_description", description, sizeof description)) continue;
        pthread_mutex_lock(&shortcuts_lock);
        self.moved = can_be_shortcut(description, chord) ? (struct chord){0} : chord;
        pthread_mutex_unlock(&shortcuts_lock);
        is_ours_there = true;
    }
    return is_ours_there;
}

static uint32_t bind_in_portal(struct chord chord) {
    char action[32], trigger[64];
    struct packet body = {0};
    struct reader results = {0};
    struct request request = portal_new_request(&self.bus);
    name_action(action, sizeof action, chord.code, chord.modifiers);
    snprintf(trigger, sizeof trigger, "%s%s%s%s", chord.modifiers & SHORTCUT_CTRL ? "CTRL+" : "", chord.modifiers & SHORTCUT_ALT ? "ALT+" : "",
             chord.modifiers & SHORTCUT_SHIFT ? "SHIFT+" : "", name_of_key(chord.code).xkb);
    put_text(&body, self.session);
    size_t shortcuts = begin_array(&body, 8);
    put_padding(&body, 8);
    put_text(&body, action);
    size_t facts = begin_array(&body, 8);
    put_text_option(&body, "description", "Start or stop clicking");
    put_text_option(&body, "preferred_trigger", trigger);
    end_array(&body, facts, 8);
    end_array(&body, shortcuts, 8);
    put_text(&body, "");
    size_t options = begin_array(&body, 8);
    put_text_option(&body, "handle_token", request.token);
    end_array(&body, options, 8);
    uint32_t answer = portal_ask(&self.bus, GLOBAL_SHORTCUTS, "BindShortcuts", "oa(sa{sv})sa{sv}", &body, &request, &results);
    drop_packet(&body);
    struct reader list;
    bool is_given = (answer == PORTAL_YES || answer == PORTAL_FAILED) && find_list_option(results, "shortcuts", &list) && note_shortcuts(list, chord);
    return is_given ? PORTAL_YES : answer;
}

static void bind_wanted_in_portal(void) {
    if (!may_bind_after_lookup()) return;
    pthread_mutex_lock(&shortcuts_lock);
    struct chord wanted = wanted_chord();
    bool is_settled = !wanted.code || is_same(wanted, self.bound) || is_same(wanted, self.denied);
    bool can_hear = can_be_heard(wanted);
    struct chord before = self.bound;
    if (!is_settled) self.is_deaf = !can_hear;
    if (!is_settled && !can_hear) self.denied = wanted;
    pthread_mutex_unlock(&shortcuts_lock);
    if (is_settled || !can_hear) return;
    uint32_t answer = PORTAL_FAILED;
    if (before.code || !*self.session) {
        portal_close_session(&self.bus, self.session);
        if (!portal_create_session(&self.bus, GLOBAL_SHORTCUTS, self.session, sizeof self.session)) *self.session = 0;
    }
    if (*self.session) answer = bind_in_portal(wanted);
    if (self.bus.is_deserted) return;
    bool is_bound = answer == PORTAL_YES;
    if (!is_bound) {
        portal_close_session(&self.bus, self.session);
        *self.session = 0;
    }
    pthread_mutex_lock(&shortcuts_lock);
    self.bound = is_bound ? wanted : (struct chord){0};
    self.denied = is_bound ? (struct chord){0} : wanted;
    self.is_deaf = !is_bound;
    self.is_refused = answer == PORTAL_NO;
    if (is_bound) self.lost_ns = 0;
    self.bus.is_deserted = answer == PORTAL_FAILED && self.lost_ns;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&shortcuts_lock);
}

static void hear_press(struct chord chord, bool down) {
    pthread_mutex_lock(&shortcuts_lock);
    struct key *key = &self.keys[chord.code];
    key->is_down = down;
    if (down) {
        key->pressed_ns = now_ns();
        key->modifiers = chord.modifiers;
    }
    pthread_mutex_unlock(&shortcuts_lock);
}

static void hear_other_bloodclickers(void) {
    char news[NEWS_BYTES];
    int teller, down;
    struct chord chord;
    if (!read_news(news) || strcmp(news, self.last_news) == 0) return;
    memcpy(self.last_news, news, sizeof news);
    if (sscanf(news, "%d %*u %u %u %d", &teller, &chord.modifiers, &chord.code, &down) != 4 || teller == getpid()) return;
    if (down == LEFT_KDE && self.desktop == KDE) bind_again_in_kde();
    if (self.desktop != PORTAL_DESKTOP || down == LEFT_KDE || !is_same(chord, self.bound) || chord.code >= CODES) return;
    if (down || !self.keys[chord.code].is_down) hear_press(chord, true);
    if (!down) hear_press(chord, false);
}

static void note_cover(bool *cover, bool is_there) {
    pthread_mutex_lock(&shortcuts_lock);
    *cover = is_there;
    pthread_mutex_unlock(&shortcuts_lock);
}

static void watch_covers(void) {
    struct packet body = {0};
    struct heard reply;
    bool is_there = false;
    bus_watch(&self.bus, "type='signal',interface='" KDE_LOCK "',member='ActiveChanged'");
    bus_watch(&self.bus, "type='signal',interface='" GNOME_LOCK "',member='ActiveChanged'");
    bus_watch(&self.bus, "type='signal',interface='" PROPERTIES "',path='" GNOME_SHELL_PATH "'");
    const char *lock = self.desktop == KDE ? KDE_LOCK : GNOME_LOCK, *lock_path = self.desktop == KDE ? "/ScreenSaver" : "/org/gnome/ScreenSaver";
    bool is_locked = bus_has(&self.bus, lock) && bus_ask(&self.bus, (struct call){lock, lock_path, lock, "GetActive", ""}, NULL, &reply, ANSWER_MS) && get_u32(&reply.body);
    note_cover(&self.is_locked, is_locked);
    put_text(&body, GNOME_SHELL);
    if (bus_has(&self.bus, GNOME_SHELL) && bus_ask(&self.bus, (struct call){GNOME_SHELL, GNOME_SHELL_PATH, PROPERTIES, "GetAll", "s"}, &body, &reply, ANSWER_MS))
        find_bool_option(reply.body, "OverviewActive", &is_there);
    drop_packet(&body);
    note_cover(&self.is_in_overview, is_there);
}

static void hear_cover(struct heard *heard) {
    bool is_lock = strcmp(heard->interface, KDE_LOCK) == 0 || strcmp(heard->interface, GNOME_LOCK) == 0;
    if (is_lock && strcmp(heard->member, "ActiveChanged") == 0) note_cover(&self.is_locked, get_u32(&heard->body));
    if (strcmp(heard->interface, PROPERTIES) != 0 || strcmp(heard->path, GNOME_SHELL_PATH) != 0) return;
    get_text(&heard->body);
    bool is_there = false;
    if (find_bool_option(heard->body, "OverviewActive", &is_there)) note_cover(&self.is_in_overview, is_there);
}

static void hear_new_settings(struct heard *heard) {
    if (strcmp(heard->interface, GNOME_SETTINGS) == 0 && self.desktop == PORTAL_DESKTOP) {
        const char *path = get_text(&heard->body);
        size_t size = strlen(path);
        if (!strstr(path, "key") && !(size && path[size - 1] == '/')) return;
        end_lookup();
        pthread_mutex_lock(&shortcuts_lock);
        self.looked_up = (struct chord){0};
        pthread_mutex_unlock(&shortcuts_lock);
    }
    if (strcmp(heard->interface, ACCEL_INTERFACE) == 0 && strcmp(heard->member, "yourShortcutsChanged") == 0) {
        size_t parts = get_u32(&heard->body);
        if (parts && strcmp(get_text(&heard->body), "bloodclicker") == 0) {
            pthread_mutex_lock(&shortcuts_lock);
            for (uint32_t code = 0; code < CODES; code++) self.keys[code].is_settled = false;
            pthread_mutex_unlock(&shortcuts_lock);
            self.bind_again_ns = now_ns() + REASSIGN_NS;
        }
    }
}

static void hear_signal(struct heard *heard) {
    if (heard->type != BUS_SIGNAL) return;
    hear_cover(heard);
    hear_new_settings(heard);
    bool is_kde = strcmp(heard->interface, "org.kde.kglobalaccel.Component") == 0;
    bool is_portal = strcmp(heard->interface, GLOBAL_SHORTCUTS) == 0;
    if (!is_kde && !is_portal) return;
    bool goes_down = strcmp(heard->member, is_kde ? "globalShortcutPressed" : "Activated") == 0;
    bool goes_up = strcmp(heard->member, is_kde ? "globalShortcutReleased" : "Deactivated") == 0;
    const char *owner = get_text(&heard->body);
    if (is_portal && strcmp(heard->member, "ShortcutsChanged") == 0 && strcmp(owner, self.session) == 0) {
        note_shortcuts(heard->body, self.bound);
        return;
    }
    const char *action = get_text(&heard->body);
    struct chord chord;
    bool is_ours = !heard->body.is_broken && strcmp(owner, is_kde ? "bloodclicker" : self.session) == 0 && read_action(action, &chord);
    if (!is_ours || !(goes_down || goes_up)) return;
    hear_press(chord, goes_down);
    if (is_portal) tell_other_bloodclickers(chord, goes_down);
}

static void close_orphan(void) {
    struct heard reply;
    if (*self.orphan && bus_has(&self.bus, GNOME_BACKEND))
        bus_ask(&self.bus, (struct call){GNOME_BACKEND, self.orphan, "org.freedesktop.impl.portal.Session", "Close", ""}, NULL, &reply, ANSWER_MS);
    *self.orphan = 0;
}

static enum desktop find_desktop(enum desktop before) {
    if (!bus_open(&self.bus)) return NONE;
    bool is_kde = bus_has(&self.bus, "org.kde.KWin") && bus_has(&self.bus, ACCEL);
    if (is_kde) {
        bus_watch_owner(&self.bus, ACCEL);
        bus_watch(&self.bus, "type='signal',sender='" ACCEL "',interface='org.kde.kglobalaccel.Component'");
        bus_watch(&self.bus, "type='signal',sender='" ACCEL "',interface='" ACCEL_INTERFACE "'");
        return KDE;
    }
    if (before != KDE && bus_has(&self.bus, GNOME_SHELL) && portal_number(&self.bus, GLOBAL_SHORTCUTS, "version") >= 1) {
        self.is_installed = portal_register(&self.bus);
        bus_watch_owner(&self.bus, GNOME_BACKEND);
        bus_watch(&self.bus, "type='signal',interface='" GNOME_SETTINGS "',member='Notify'");
        close_orphan();
        bool is_let_in = portal_create_session(&self.bus, GLOBAL_SHORTCUTS, self.session, sizeof self.session);
        self.is_shut_out = !is_let_in && !self.is_installed && !self.bus.is_deserted;
        if (is_let_in) return PORTAL_DESKTOP;
    }
    bus_close(&self.bus);
    return NONE;
}

static bool is_closing(void) {
    pthread_mutex_lock(&shortcuts_lock);
    bool closing = self.is_closing;
    pthread_mutex_unlock(&shortcuts_lock);
    return closing;
}

static void forget_bindings(void) {
    pthread_mutex_lock(&shortcuts_lock);
    bool had_a_key = self.bound.code != 0;
    for (uint32_t code = 0; code < CODES; code++) had_a_key |= self.keys[code].bound != 0;
    if (had_a_key && !self.lost_ns) self.lost_ns = now_ns();
    self.is_deaf |= had_a_key;
    if (!self.is_refused) self.denied = (struct chord){0};
    for (uint32_t code = 0; code < CODES; code++) {
        self.keys[code].bound = 0;
        self.keys[code].is_down = self.keys[code].is_settled = false;
    }
    self.bound = (struct chord){0};
    if (*self.session) memcpy(self.orphan, self.session, sizeof self.orphan);
    *self.session = 0;
    pthread_mutex_unlock(&shortcuts_lock);
}

static void listen_until_gone(void) {
    enum bus_news news = BUS_QUIET;
    self.bus.hear_meanwhile = hear_signal;
    watch_covers();
    open_news();
    while (news != BUS_GONE && !self.bus.is_deserted && !is_closing()) {
        if (self.bind_again_ns && now_ns() > self.bind_again_ns) {
            self.bind_again_ns = 0;
            bind_again_in_kde();
        }
        if (self.desktop == KDE) {
            look_again_in_kde();
            bind_wanted_in_kde(false);
        } else bind_wanted_in_portal();
        struct heard heard;
        news = bus_hear(&self.bus, &heard, LOOK_MS);
        for (; news == BUS_HEARD; news = bus_hear(&self.bus, &heard, 0)) hear_signal(&heard);
        hear_other_bloodclickers();
    }
}

static void *keep_listening(void *unused) {
    while (!is_closing()) {
        if (self.bus.fd < 0) {
            nanosleep(&(struct timespec){.tv_sec = RETRY_NS / 1000000000ull}, NULL);
            enum desktop found = find_desktop(self.desktop);
            if (found == NONE) continue;
            self.desktop = found;
        }
        listen_until_gone();
        if (is_closing()) break;
        bus_close(&self.bus);
        forget_bindings();
    }
    end_lookup();
    if (self.desktop == KDE && self.bus.fd >= 0) bind_wanted_in_kde(true);
    bus_close(&self.bus);
    pthread_mutex_lock(&shortcuts_lock);
    self.is_running = false;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&shortcuts_lock);
    return unused;
}

bool shortcuts_open(void) {
    pthread_mutex_lock(&shortcuts_lock);
    if (!self.is_running && !self.is_closing && (self.desktop = find_desktop(NONE)) != NONE) {
        sigset_t all, before;
        pthread_t thread;
        sigfillset(&all);
        pthread_sigmask(SIG_BLOCK, &all, &before);
        self.is_running = pthread_create(&thread, NULL, keep_listening, NULL) == 0;
        pthread_sigmask(SIG_SETMASK, &before, NULL);
        if (self.is_running) pthread_detach(thread);
        else bus_close(&self.bus);
    }
    bool is_running = self.is_running;
    pthread_mutex_unlock(&shortcuts_lock);
    return is_running;
}

bool shortcuts_hear_keys(void) {
    pthread_mutex_lock(&shortcuts_lock);
    bool hears = self.is_running && !self.is_deaf;
    pthread_mutex_unlock(&shortcuts_lock);
    return hears;
}

bool shortcuts_are_lost(void) {
    pthread_mutex_lock(&shortcuts_lock);
    bool is_lost = self.is_running && (self.lost_ns || self.is_locked || self.is_in_overview);
    pthread_mutex_unlock(&shortcuts_lock);
    return is_lost;
}

static enum start_key judge_start_key(void) {
    if (!self.is_running && self.is_shut_out) return KEY_NEEDS_INSTALL;
    if (!self.is_running || !self.told.code) return KEY_IS_HEARD;
    if (!can_be_heard(self.told)) return KEY_IS_UNHEARD;
    if (self.desktop == KDE) return self.keys[self.told.code].taken & 1u << self.told.modifiers ? KEY_IS_TAKEN : KEY_IS_HEARD;
    if (is_same(self.told, self.taken)) return KEY_IS_TAKEN;
    if (is_same(self.told, self.moved)) return KEY_IS_MOVED;
    if (!is_same(self.told, self.denied) || self.lost_ns) return KEY_IS_HEARD;
    return self.is_installed || self.is_refused ? KEY_IS_DENIED : KEY_NEEDS_INSTALL;
}

enum start_key shortcuts_start_key(void) {
    pthread_mutex_lock(&shortcuts_lock);
    enum start_key verdict = judge_start_key();
    pthread_mutex_unlock(&shortcuts_lock);
    return verdict;
}

void shortcuts_look_again(void) {
    pthread_mutex_lock(&shortcuts_lock);
    if (self.desktop == KDE && self.told.code < CODES && self.keys[self.told.code].is_settled) {
        self.keys[self.told.code].must_look = true;
        self.keys[self.told.code].is_settled = false;
    }
    if (self.is_refused) self.lost_ns = 0;
    pthread_mutex_unlock(&shortcuts_lock);
}

static bool is_pressed(const struct key *key, uint64_t now) {
    return key->is_down || (key->pressed_ns && now - key->pressed_ns < SHORTEST_PRESS_NS);
}

bool shortcuts_is_down(uint32_t code) {
    if (code >= CODES) return false;
    uint64_t now = now_ns();
    uint32_t modifier = modifier_of(code);
    bool is_down = false;
    pthread_mutex_lock(&shortcuts_lock);
    struct key *key = &self.keys[code];
    if (!is_recent(key->wanted_ns, now)) key->steady_from_ns = now;
    if (!modifier) key->wanted_ns = now;
    is_down = is_pressed(key, now);
    for (uint32_t other = 0; modifier && other < CODES; other++) is_down |= is_pressed(&self.keys[other], now) && self.keys[other].modifiers & modifier;
    pthread_mutex_unlock(&shortcuts_lock);
    return is_down;
}

static bool is_unanswered(void) {
    if (!self.is_running || !can_be_heard(self.told)) return false;
    if (self.desktop == KDE) return !self.keys[self.told.code].is_settled;
    return !is_same(self.told, self.bound) && !is_same(self.told, self.denied);
}

bool shortcuts_are_answered(void) {
    pthread_mutex_lock(&shortcuts_lock);
    bool is_answered = !is_unanswered();
    pthread_mutex_unlock(&shortcuts_lock);
    return is_answered;
}

bool shortcuts_wait_for_answer(void) {
    pthread_mutex_lock(&shortcuts_lock);
    patience_begin();
    while (is_unanswered() && !patience_is_over() && !(self.lost_ns && !*self.session && now_ns() - self.lost_ns > LOST_PATIENCE_NS)) {
        if (self.told.code < CODES) self.keys[self.told.code].wanted_ns = now_ns();
        wait_for_change(SIGNAL_LOOK_NS);
    }
    bool is_answered = !is_unanswered();
    pthread_mutex_unlock(&shortcuts_lock);
    return is_answered;
}

static bool has_no_verdict(void) {
    if (!self.is_running || judge_start_key() != KEY_IS_HEARD) return false;
    return self.desktop == KDE ? is_unanswered() : self.told.code && !is_same(self.told, self.looked_up);
}

void shortcuts_look_at_start_key(void) {
    pthread_mutex_lock(&shortcuts_lock);
    uint64_t begun = now_ns();
    while (has_no_verdict() && now_ns() - begun < VERDICT_PATIENCE_NS) {
        self.keys[self.told.code].wanted_ns = now_ns();
        wait_for_change(SIGNAL_LOOK_NS);
    }
    pthread_mutex_unlock(&shortcuts_lock);
}

void shortcuts_listen_for(uint32_t code, uint32_t modifiers) {
    pthread_mutex_lock(&shortcuts_lock);
    self.told = (struct chord){.code = code, .modifiers = modifiers % MODIFIER_SETS};
    pthread_mutex_unlock(&shortcuts_lock);
}

void shortcuts_give_back(const uint8_t *bound) {
    if (!bus_open(&self.bus)) return;
    open_news();
    bool is_kde = bus_has(&self.bus, ACCEL);
    for (uint32_t code = 0; is_kde && code < CODES; code++)
        if (bound[code]) change_kde_key(code, false);
    tell_other_bloodclickers((struct chord){0}, LEFT_KDE);
    bus_close(&self.bus);
}

_Static_assert(CODES <= KEPT_BINDINGS, "every start key can be noted");

void shortcuts_close(void) {
    pthread_mutex_lock(&shortcuts_lock);
    self.is_closing = true;
    uint64_t begun = now_ns();
    while (self.is_running && now_ns() - begun < LEAVE_PATIENCE_NS) wait_for_change(LEAVE_PATIENCE_NS);
    pthread_mutex_unlock(&shortcuts_lock);
}
