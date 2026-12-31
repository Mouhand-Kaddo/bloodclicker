---
name: bloodclicker
description: Click the mouse or press a key over and over from the terminal with the bloodclicker command, at the pointer or at fixed points, on Windows and Linux. Use when the user wants an auto-clicker, repeated clicks or key presses, a click route, or help with a saved Bloodclicker profile.
---

# Bloodclicker

`bloodclicker run` clicks for real, on the desktop the user is working on. Before every run, say where it will click, how fast and for how long, and get a yes.

## Workflow

1. **See what works here.** `bloodclicker check --json`
   If `clicks` is false, nothing can run: pass on `advice`. If `moves_pointer` is false, `--at` and saved routes do not work.
2. **Pick the settings.** `bloodclicker profiles --json` lists the saved profiles, `bloodclicker keys` the key names.
3. **Run with a limit.** Always give `--clicks` or `--for`, a `--delay` so the user can get ready, and `--json`:

   ```sh
   bloodclicker run --cps 10 --clicks 100 --delay 3s --corner-stop --json
   ```

   It returns when the run ends, so start long runs in the background.
4. **Report** how it ended and how many clicks were made.

## Options

| Want | Use |
|---|---|
| Speed | `--cps 10`, or `--every 100ms` (also `2s`, `5m`, `1h`) |
| Another button or key | `--key right`, `--key space` |
| Double click | `--taps 2` |
| Fixed places, in turn | `--at 400,300 --at 800,300`; negative numbers are screens left of or above the main one |
| Less regular clicks | `--random 20`, `--human`, and `--scatter 5` with `--at` |
| A saved profile | `--profile "NAME"`; every other option changes it for this run only |
| Extra ways to stop | `--corner-stop`, `--edge-stop`, `--stop-when-moved` |

`bloodclicker --help` has all of them. If a value starts with two dashes, write `--profile=--name`.

## Result

With `--json`, standard output has one line and everything else goes to standard error:

```json
{"end":"clicks","clicks":100,"seconds":9.95,"per_second":10.05}
```

`end` is `clicks`, `time`, `start_key`, `asked` (Ctrl+C), `corner`, `edge`, `moved`, or a failure: `refused` (the system blocked it), `off_screen` or
`in_stop_zone` (a point is on no screen, or where the pointer stops the run; nothing was clicked) and `out_of_reach` (the pointer did
not get to a point, which was not clicked).
`seconds` leaves out the time spent waiting until a click or key goes to another program than Bloodclicker.

| Exit code | Meaning |
|---|---|
| 0 | Done, or stopped by the user |
| 1 | Could not run, or ended with one of the failures above; standard error says why |
| 2 | Wrong usage; standard error says what to type instead |

`check` also exits with 1 when this computer does not allow clicking.

## Rules

- To stop a run, the user presses the start key (F6 unless changed), or send Ctrl+C (SIGINT). Do not kill the process: a button could stay held down.
- If the run ended with `start_key`, `asked`, `corner`, `edge` or `moved`, the user stopped it. Do not start it again unasked.
- On Linux, `bloodclicker toggle` starts or stops a Bloodclicker that is already running. Bind it to a desktop shortcut where the start key cannot be heard.
- Do not run `linux-access` yourself (`/usr/lib/bloodclicker/linux-access` or `tools/linux-access`). Ask the user to do it.
