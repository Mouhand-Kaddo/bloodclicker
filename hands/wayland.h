#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#define MAX_SCREENS 32

struct area {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
};

bool wayland_open(void);
void wayland_tend(void);
bool wayland_clicks(void);
bool wayland_types(void);
int wayland_screens(struct area *screens, int room);
bool wayland_area(struct area *area);
bool wayland_press_button(uint32_t code, bool down);
bool wayland_press_key(uint32_t code, bool down);
bool wayland_point_at(int32_t x, int32_t y);
void wayland_settle(void);
pid_t wayland_server(void);
int connect_to(const char *path);
bool send_whole(int fd, const void *data, size_t size, int attached);
pid_t server_of(int fd);
