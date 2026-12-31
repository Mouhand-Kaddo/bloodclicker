<img src="assets/icon.svg" width="96" height="96" alt="">

# Bloodclicker

An auto-clicker for Windows and Linux, written in [Blood](https://blood-lang.org). It clicks the mouse or presses a key for
you, from a window or from the terminal.

![The Bloodclicker window](docs/window.png)

## What it does

- **Any speed** from one click a month to 10,000 a second, set as clicks per second or as the time between clicks.
- **Any button or key**, with double clicks and more, and a choice of how long each press is held.
- **Clicks where you want**: at the pointer, or at a list of points in turn, each hit exactly or within a few pixels.
- **Less regular clicks** if you want them: an even spread, or varied the way a person does.
- **Stops by itself** after a number of clicks, after a time, when the pointer goes to a corner or edge, or when you
  move the mouse.
- **Saved profiles**, and one key to start and stop (F6 unless you change it).
- **Keeps running in the tray** on Windows after you close the window, if you turn that on.
- **A command line** with JSON results, for scripts.

It has no installer, sounds, translations or macOS version, and no tray icon on Linux.

## Try it on Windows

Download the Windows zip from [Releases](https://github.com/Mouhand-Kaddo/bloodclicker/releases/latest), unpack it anywhere
and open `bloodclicker.exe`. The program is not signed, so Windows may warn about an unknown publisher. Choose More info, then Run
anyway, if you trust it. `SHA256SUMS.txt` on the same page lets you check the file.

To build it yourself, run `pwsh tools/setup.ps1` and `pwsh tools/build.ps1`, then open `dist/windows/bloodclicker.exe`.

In a terminal, `bloodclicker` starts `bloodclicker.com`, the same program for terminals:

```sh
bloodclicker run --cps 10 --clicks 100 --delay 3s
bloodclicker run --every 2s --key space --for 5m
bloodclicker run --at 400,300 --at 800,300 --corner-stop
bloodclicker --help
```

Press F6 or Ctrl+C to stop.

## Try it on Linux

This needs an x86-64 computer with glibc 2.39 or newer, such as Ubuntu 24.04. From
[Releases](https://github.com/Mouhand-Kaddo/bloodclicker/releases/latest), get one of these:

- **Ubuntu and Debian:** the `.deb`. Install it with `sudo apt install ./bloodclicker-*.deb`.
- **Others:** the `.tar.gz`. Unpack it and run `tools/install` in it. `tools/install --remove` removes it again.

To build it yourself instead: `tools/setup-ubuntu` installs the packages it needs on Ubuntu.

```sh
tools/setup
tools/build
tools/install
```

That is all on X11, Hyprland and sway. Nothing asks for permission there.

KDE Plasma 6 and GNOME ask you on the first start, and remember the answer:

- **KDE** asks once whether Bloodclicker may control the mouse and keyboard. Press Allow.
- **GNOME** asks twice. Press Add for the start key. Then turn on Allow Remote Interaction and press Share. It asks about the
  start key again whenever you change it.

If your user may write to `/dev/uinput`, as with the package `steam-devices`, Bloodclicker clicks through that. Then KDE asks
nothing, and GNOME asks only about the start key.

If you say no, Bloodclicker does not click, and it asks again only when you start it anew. GNOME shows a sign at the top of the
screen while Bloodclicker may click.

On other Wayland desktops, run `/usr/lib/bloodclicker/linux-access` once, then sign out and in. If you built Bloodclicker
yourself, `tools/linux-access` is the same. Read what it says first: it lets **every** app you run read your keyboard and click for
you. Add `--remove` to take it back, which needs the package `acl`. Removing Bloodclicker takes it back too.

Clicks and the start key were tested for real, in cloud sandboxes without a screen, on these:

- **GNOME** 48 (Debian 13), 49 (Fedora 43), 50 (Ubuntu 26.04) and 51 (Arch). On 46 (Ubuntu 24.04) with the shortcut below.
- **KDE Plasma** 6.3 (Debian 13), 6.6 (Ubuntu 26.04) and 6.8 (Arch).
- **sway** 1.9 (Ubuntu 24.04) and 1.12 (Arch), **Hyprland** 0.57 (Arch), and **X11** (Ubuntu 24.04).

### Which start keys work

On KDE and GNOME, the start key can be F1 to F12, alone or with Shift, Ctrl, Alt, Ctrl+Shift or Alt+Shift. Bloodclicker refuses all
others there, because the desktop does not always pass them on. X11, sway and Hyprland also take letters, other keys and the
middle, back and forward buttons. Only sway does not take Ctrl, Alt, Shift or Super alone. Ctrl+Alt with an F key works nowhere:
Linux switches to a text console with it.

If KDE or GNOME already uses the start key for something else, Bloodclicker says so and does not click. Choose another start key
then. It does the same when you gave it another key in the settings of GNOME. The shortcuts of GNOME extensions it cannot see, so
try a new start key once before you rely on it.

### When the start key is not heard

**GNOME 46, which Ubuntu 24.04 has,** and Hyprland 0.53.3, which Ubuntu 26.04 has, do not pass the start key on. Bloodclicker says
so when it starts. Let the desktop start and stop it instead. On GNOME:

1. Open Settings, then Keyboard, then View and Customize Shortcuts, then Custom Shortcuts.
2. Press Add Shortcut, or the plus sign.
3. Type `Bloodclicker` as the name and `bloodclicker toggle` as the command.
4. Press Set Shortcut, then F6, then Add.

Now F6 starts and stops the open Bloodclicker, and stops a run from the terminal. On Hyprland 0.53, add this line to
`hyprland.conf`: `bind = , F6, exec, bloodclicker toggle`

GNOME 48 and newer pass the start key on to installed programs only, so run `tools/install` first.

## Good to know

- Windows ignores clicks on programs that run as administrator, unless Bloodclicker does too. While such a program is in front, Windows
  may also hide the start key from Bloodclicker. Click another window first, or use the Stop button.
- On Wayland desktops other than Hyprland, Bloodclicker cannot tell where the pointer is. It will click its own window there,
  and it cannot stop at a corner or when you move the mouse.
- On sway, KDE and GNOME, other apps do not get the start key while Bloodclicker is open.
- On KDE and GNOME, Bloodclicker cannot tell whether its own window has the keyboard. A run that presses keys may type into it,
  so click the other window first.
- On KDE and GNOME, the start key does not stop a run while the window in front takes all shortcuts for itself, as virtual machines,
  remote desktops and some games do. Run `bloodclicker toggle` then, or press Ctrl+C in the terminal where the run was started.
- On GNOME, press the start key alone: it is not heard while you hold Ctrl, Alt, Shift or Super. On KDE it is, unless KDE itself uses
  that combination, as it does Meta+F6.
- On GNOME, the start key is not heard while one of GNOME's own menus is open, such as the calendar or the Alt+F2 box. Close it with Esc,
  then press the start key.
- On sway, your own shortcut on the start key waits while Bloodclicker is open, and works again afterwards. The exception is a shortcut
  you made with `--input-device`: it wins, so choose another start key.
- On KDE and GNOME, a run ends a few seconds after the screen is locked. On GNOME, opening the overview does the same.
- On sway, a mouse button as the start key is not heard while Bloodclicker holds another button down. For long presses, use a key.
- On Linux, after you switch to another user or a text console, a run may go on. Stop it before you switch.
- On Linux, Ctrl+Z in the terminal pauses a run with every button up, and `fg` goes on with it. On KDE and GNOME, a run also waits, and ends after
  a few seconds, when the desktop stops passing on the start key.
- On X11, sway, Hyprland and KDE, a small helper called `let-go-of-keys` runs next to Bloodclicker. When Bloodclicker crashes or is killed, it
  lets go of whatever is held, gives the start key back, and ends. It cannot help when the system ends all programs of the session at once.
- When another program freezes Bloodclicker (SIGSTOP), a held button is let go on X11 and sway only.
- Many games and apps look at the mouse once per frame and miss clicks at high speeds.

## How fast is it really?

On a Windows 11 PC, a test window received 5,000 real clicks a second for just over a second, with none lost.
[docs/benchmark.md](docs/benchmark.md) has all the numbers, how they were measured, and two failed runs that are not explained yet.
In Linux sandboxes, X11, KDE and GNOME lost none at 5,000 a second either. Where `tools/linux-access` is used, some were lost at
that speed on a busy computer, and none at 2,000.

## Working on it

`tools/check` runs every lint, rule and test on Linux, and `tools/check.ps1` does on Windows. `tools/test-boat` really clicks on every
Linux desktop above, in cloud sandboxes. [AGENTS.md](AGENTS.md) has the rules.

## License

[MIT](LICENSE). [licenses](licenses) has those of the parts that are built in.
