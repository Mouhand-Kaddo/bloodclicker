FROM archlinux:latest
RUN pacman -Syu --noconfirm --needed python hyprland sway swaylock seatd mesa vulkan-swrast libxcb fontconfig freetype2 harfbuzz ttf-dejavu procps-ng
RUN setcap -r /usr/bin/sway; setcap -r /usr/bin/Hyprland; useradd -m -G video,render,seat tester
