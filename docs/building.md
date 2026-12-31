# Building Bloodclicker yourself

## Windows

Run `pwsh tools/setup.ps1` and `pwsh tools/build.ps1`, then open `dist/windows/bloodclicker.exe`.

## Linux

On Ubuntu, `tools/setup-ubuntu` installs the packages it needs. Then:

```sh
tools/setup
tools/build
tools/install
```

`tools/install --remove` removes it again.

## The website

`tools/build-site`, or `pwsh tools/build-site.ps1` on Windows, writes it to `dist/site`.

## Changing it

`tools/check` runs every lint, rule and test on Linux, and `tools/check.ps1` does on Windows. `tools/test-boat` really clicks on every
Linux desktop that [linux.md](linux.md) names, in cloud sandboxes. [AGENTS.md](../AGENTS.md) has the rules.

To use its click engine in another Blood project, read [click-engine.md](click-engine.md).
