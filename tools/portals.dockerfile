FROM archlinux:latest AS arch
RUN pacman -Syu --noconfirm --needed python python-dbus dbus kwin kglobalacceld plasma-integration mutter gnome-shell \
    gnome-control-center gnome-settings-daemon xdg-desktop-portal xdg-desktop-portal-kde xdg-desktop-portal-gnome \
    libxcb fontconfig freetype2 harfbuzz ttf-dejavu mesa vulkan-swrast procps-ng
RUN setcap -r /usr/bin/kwin_wayland && useradd -m tester && dbus-uuidgen --ensure

FROM fedora:43 AS fedora-43
RUN dnf install -y --setopt=install_weak_deps=False python3 python3-dbus dbus-daemon dbus-x11 mutter gnome-shell gnome-control-center \
    gnome-settings-daemon xdg-desktop-portal xdg-desktop-portal-gnome libxcb fontconfig freetype harfbuzz dejavu-sans-fonts \
    mesa-dri-drivers mesa-vulkan-drivers procps-ng util-linux glib2
RUN useradd -m tester && dbus-uuidgen --ensure

FROM debian:13 AS debian-13
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends python3 python3-dbus dbus dbus-x11 kwin-common kwin-wayland qt6-wayland pipewire kglobalacceld plasma-integration plasma-workspace \
    mutter gnome-shell gnome-control-center gnome-settings-daemon xdg-desktop-portal xdg-desktop-portal-kde xdg-desktop-portal-gnome \
    libglib2.0-bin libxcb-xtest0 libwayland-client0 libxkbcommon0 libfontconfig1 libfreetype6 libharfbuzz0b fonts-dejavu-core \
    libgl1-mesa-dri mesa-vulkan-drivers procps libcap2-bin
RUN (setcap -r /usr/bin/kwin_wayland || true) && useradd -m tester && dbus-uuidgen --ensure
RUN mkdir -p /etc/xdg/menus && echo "<Menu><Name>Applications</Name><DefaultAppDirs/><Include><All/></Include></Menu>" >/etc/xdg/menus/applications.menu

FROM ubuntu:26.04 AS ubuntu-26.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends python3 python3-dbus dbus dbus-x11 kwin-common kwin-wayland qt6-wayland pipewire kglobalacceld plasma-integration \
    mutter gnome-shell gnome-control-center gnome-settings-daemon xdg-desktop-portal xdg-desktop-portal-kde xdg-desktop-portal-gnome \
    libglib2.0-bin libxcb-xtest0 libwayland-client0 libxkbcommon0 libfontconfig1 libfreetype6 libharfbuzz0b fonts-dejavu-core \
    libgl1-mesa-dri mesa-vulkan-drivers procps libcap2-bin
RUN (setcap -r /usr/bin/kwin_wayland || true) && useradd -m tester && dbus-uuidgen --ensure
RUN mkdir -p /etc/xdg/menus && echo "<Menu><Name>Applications</Name><DefaultAppDirs/><Include><All/></Include></Menu>" >/etc/xdg/menus/applications.menu

FROM ubuntu:24.04 AS ubuntu-24.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends python3 python3-dbus dbus dbus-x11 mutter gnome-shell gnome-control-center \
    gnome-settings-daemon xdg-desktop-portal xdg-desktop-portal-gnome libglib2.0-bin libxcb-xtest0 libwayland-client0 libxkbcommon0 \
    libfontconfig1 libfreetype6 libharfbuzz0b fonts-dejavu-core libgl1-mesa-dri mesa-vulkan-drivers procps
RUN useradd -m tester && dbus-uuidgen --ensure
