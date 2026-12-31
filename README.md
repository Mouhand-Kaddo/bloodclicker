<img src="assets/icon.svg" width="96" height="96" alt="">

# Bloodclicker

A free auto clicker for Windows and Linux. Pick a speed, press **F6** to start, and press **F6** again to stop.

### [Download it here](https://github.com/Mouhand-Kaddo/bloodclicker/releases/latest)

![The Bloodclicker window](docs/window.png)

## Install

### Windows

1. Download the file that ends in `windows-x86_64.zip`.
2. Right-click it and choose **Extract All**.
3. Open `bloodclicker.exe` in the new folder.

Windows may warn you about an unknown publisher, because the program is not signed. If you trust it, choose **More info**, then
**Run anyway**.

### Linux

**Ubuntu 24.04, Debian 13 or newer:** download the file that ends in `.deb`. Open a terminal in that folder and run:

```sh
sudo apt install ./bloodclicker-*.deb
```

**Other Linux:** download the `.tar.gz`, unpack it, and run `tools/install` inside.

KDE and GNOME ask for your permission the first time. Say yes, or it cannot click. [Help for your desktop](docs/linux.md)

## What it can do

- Click at any speed, from once a month to 10,000 times a second
- Use any mouse button, or press a key instead
- Click where your pointer is, or at places you choose
- Stop by itself after some clicks or some time
- Save your settings as profiles

## If something goes wrong

- **It misses clicks in a game.** Try a slower speed. Many games cannot keep up with very fast clicks.
- **It does nothing in one program on Windows.** That program may run as administrator. Run Bloodclicker as administrator too.
- **F6 does nothing on Linux.** See [help for your desktop](docs/linux.md#when-the-start-key-is-not-heard).
- **Something else?** [Tell us about it](https://github.com/Mouhand-Kaddo/bloodclicker/issues).

Some online games ban auto clickers, so check the rules first.

## For the curious

You can also run it from a terminal: `bloodclicker --help` shows how. More: [speed measurements](docs/benchmark.md),
[building it yourself](docs/building.md), [rules for contributors](AGENTS.md).

Written in [Blood](https://blood-lang.org). Free to use and change under the [MIT license](LICENSE). The parts built into it have
[their own licenses](licenses).
