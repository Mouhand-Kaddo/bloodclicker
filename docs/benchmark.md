# Speed

## Real clicks on Windows

What a window on Windows 11 received from `bloodclicker run`, which clicks through `SendInput`. Each run took about 1.2 seconds.
The rows for 500 and 5000 are the worse of two runs, the others are one run.

| Asked, clicks/s | Received, clicks/s | Lost | Interval error, mean | Interval error, p99 | CPU, share of one core |
|---:|---:|---:|---:|---:|---:|
| 10 | 10.0 | 0 of 12 | 0.16 ms | 0.49 ms | 1.1% |
| 100 | 100.1 | 0 of 120 | 0.07 ms | 1.14 ms | 5.6% |
| 500 | 500.3 | 0 of 600 | 0.08 ms | 1.60 ms | 20% |
| 1000 | 1001.3 | 0 of 1200 | 0.09 ms | 0.79 ms | 36% |
| 2000 | 2001.3 | 0 of 2400 | 0.02 ms | 0.27 ms | 79% |
| 5000 | 5008.0 | 0 of 6000 | 0.02 ms | 0.18 ms | 51% |

**Two earlier runs failed, one at 500 and one at 5000.** The window received nothing in either, although Windows accepted
the clicks. The runs at 1000 and 2000, between them, lost none, and neither failure came back in the four runs after that.
The cause is not known. The script could not tell whether Windows had pressed the button in those runs: it looked about
once a millisecond at whether the button was down, and a fast click is over before the next look. It now also asks Windows
whether the button went down since the last look, though another program that asks the same can use that answer up first.
For every failed run it says whether a press was seen, which program was in front, whether that one runs as administrator,
and which program held the mouse. This has been tried with stand-ins only; the numbers above are from before the change.

The terminal program used 9 MB of memory (peak working set). With the window open and idle it was 116 MB, so the window is not
lighter than what Blur states below.

## Real clicks on Linux

Measured in quiet Ubuntu 24.04 cloud sandboxes. No click was lost in these runs. The numbers are the time
between presses.

| Asked, clicks/s | X11, received | X11, median | X11, p99 | uinput, received | uinput, median | uinput, p99 |
|---:|---:|---:|---:|---:|---:|---:|
| 10 | 10.00 | 100.02 ms | 100.18 ms | 10.00 | 100.00 ms | 100.03 ms |
| 100 | 100.00 | 10.00 ms | 10.21 ms | 100.00 | 10.00 ms | 10.01 ms |
| 500 | 500.03 | 2.00 ms | 2.12 ms | 500.04 | 2.00 ms | 2.01 ms |
| 1000 | 1000.11 | 1.00 ms | 1.11 ms | 1000.06 | 1.00 ms | 1.00 ms |
| 2000 | 2000.18 | 0.50 ms | 0.57 ms | 2000.11 | 0.50 ms | 0.50 ms |
| 5000 | 5000.39 | 0.20 ms | 0.25 ms | 5000.33 | 0.20 ms | 0.20 ms |

X11 is timed when a window receives the press. uinput is timed by the kernel, before any desktop sees the click. Only Wayland
desktops where `tools/linux-access` was run use it. Hyprland and sway take clicks over Wayland itself, and KDE and GNOME through
the permission they ask you for. On Hyprland 0.57 and sway 1.12,
each in a sandbox without a real screen, a window received every click at every speed in the table, 5000 per second included.

On KDE Plasma 6.8 and GNOME 51, a window received this. Both ran without a screen or a graphics card, next to other tests in the
same sandbox, which makes the p99 columns worse. No click was lost.

| Asked, clicks/s | KDE, received | KDE, median | KDE, p99 | GNOME, received | GNOME, median | GNOME, p99 |
|---:|---:|---:|---:|---:|---:|---:|
| 10 | 10.00 | 100.02 ms | 101.35 ms | 10.00 | 100.00 ms | 100.70 ms |
| 100 | 100.00 | 10.00 ms | 10.73 ms | 99.95 | 10.00 ms | 12.10 ms |
| 500 | 500.01 | 2.00 ms | 2.14 ms | 499.52 | 2.00 ms | 4.38 ms |
| 1000 | 1000.05 | 1.00 ms | 1.07 ms | 1000.24 | 0.99 ms | 3.49 ms |
| 2000 | 2001.16 | 0.50 ms | 0.56 ms | 1998.29 | 0.49 ms | 2.71 ms |
| 5000 | 5000.19 | 0.20 ms | 0.21 ms | 4999.64 | 0.20 ms | 1.93 ms |

A later run in busier sandboxes again lost nothing on X11, nor on uinput up to 2000 per second. At 5000 on uinput, the
program that read the clicks fell behind and got 9,872 of 10,000, and two repeats fell short as well.

`tools/test-clicks` measures X11, `tools/test-portals` KDE and GNOME, `tools/test-uinput`,
`tools/test-wayland` and `tools/test-hyprland` the rest. Run them only on a computer nobody
is using.

## Rehearsal on Windows

These numbers measure only the timing: the click loop posted `WM_LBUTTONDOWN` and `WM_LBUTTONUP` to a hidden window
instead of calling `SendInput`.

| Asked, clicks/s | Received, clicks/s | Lost | Interval error, mean | Interval error, p99 | CPU, share of one core |
|---:|---:|---:|---:|---:|---:|
| 10 | 10.0 | 0 | 0.26 ms | 0.46 ms | 0.6% |
| 100 | 100.0 | 0 | 0.09 ms | 2.38 ms | 5% |
| 500 | 500.0 | 0 | 0.06 ms | 1.03 ms | 21% |
| 1000 | 1000.1 | 0 | 0.07 ms | 0.95 ms | 39% |
| 2000 | 2000.0 | 0 | 0.02 ms | 0.17 ms | 98% |
| 5000 | 5000.1 | 0 | 0.02 ms | 0.19 ms | 97% |

Each cell is the median of three runs of 1.2 seconds. Up to 1000 clicks per second, the processor share (and the mean
error at 1000) come from a second round, after the clicker learned to sleep while a button is down; the other cells of
those rows are from the round before it. The small test program around the click loop used 5 to 6 MB of
memory (peak working set).

## How it was measured

- Windows 11 build 26300, Core i7-13700K, High performance power plan. Other work kept the processor busy (71% in
  one reading), which makes the p99 column worse and different from run to run.
- The window stamps every button press with `QueryPerformanceCounter`. The error is how far each interval is from the one
  that was asked for. CPU time comes from `QueryProcessCycleTime`.
- `tools/measure-clicks.py` did the measuring. The program that posted the messages runs `click.run` with a fake
  `click.Hands` and is not part of this repository.

To measure real clicks again, build with `tools/build.ps1`, rest the pointer where a small window may open, and run:

```powershell
python tools/measure-clicks.py -- dist/windows/bloodclicker.com run --cps '{rate:g}' --clicks '{clicks}' --start-key f24 --json
```

It clicks for about 1.2 seconds at each speed, only on its own window, and stops when the pointer moves or the clicks go astray.

## Next to Blur AutoClicker

[Its README](https://github.com/Blur009/Blur-AutoClicker) states the following; none of it was measured here.

- Speed is capped at 500 clicks per second, because "Windows has a limit of around 500 CPS for mouse events". The README
  puts the practical limit at around 800 and offers a setting for 1000 that it does not recommend.
- "RAM is around 100mb and stays under 200mb".

A window here received 5000 real clicks per second from Bloodclicker, so Windows itself does not stop at 500.

## Limits

- Where `tools/linux-access` is used, a desktop that falls a few milliseconds behind can lose clicks above about 2000 per second,
  because the kernel keeps only a few waiting.
- Windows wakes a sleeping program in steps of about half a millisecond, and often one step late. Above 50 clicks per
  second, the last 0.7 ms before each press is therefore spent awake, which is where the CPU time goes. Above 1000, so is the wait
  before each release.
- Above 2500 clicks per second, press and release are sent together, so the button is down for no measurable time.
- Programs that look at the mouse once per frame cannot see every click at these speeds.
- Windows ignores clicks on windows that run as administrator unless Bloodclicker does too, and does not report it.
