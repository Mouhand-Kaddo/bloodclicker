FROM archlinux:latest
RUN pacman -Syu --noconfirm --needed python python-dbus dbus kwin kglobalacceld plasma-integration mutter gnome-shell \
    gnome-control-center gnome-settings-daemon xdg-desktop-portal xdg-desktop-portal-kde xdg-desktop-portal-gnome \
    libxcb fontconfig freetype2 harfbuzz ttf-dejavu mesa vulkan-swrast procps-ng
RUN setcap -r /usr/bin/kwin_wayland && useradd -m tester && dbus-uuidgen --ensure
