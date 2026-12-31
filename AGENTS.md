# Working on Bloodclicker

This app presses real mouse buttons and keys. Never run it for real on a desktop somebody is using: no `bloodclicker run`, no Start button, no key injection. Tests use a mouse that exists only in memory.

- Once per checkout: `tools/setup` on Linux, `pwsh tools/setup.ps1` on Windows. It also turns on the commit hook.
- `tools/check` on Linux and `pwsh tools/check.ps1` on Windows run the rules, lints and tests. The commit hook runs the one for your system, CI runs both.
- Neither one sees everything. Shell scripts are linted on Linux only, and each system compiles only its own C code in `hands`. Real clicks on X11 run in CI after the Linux checks. Real clicks through uinput, on Wayland and on Windows are tested by hand, so after a change there run `tools/test-uinput`, `tools/test-wayland`, `tools/test-portals` (KDE and GNOME), `tools/test-hyprland` (only in a sandbox) or `tools/measure-clicks.py` and say so.
- See a change without opening a window: `bloodclicker --headless-render SCENE out.png`. The scenes are in `app/scenes.blood`; `hostile` holds what a hostile user would type. Look at the picture before you call the change done.
- A tag such as `v0.1.0` makes a draft release on GitHub with the files of `tools/package` and `tools/package.ps1`. The version is in `app/package.blood`.
- `site/` writes the website, and `pulse/` is its click strip, which runs in the browser as WebAssembly. `tools/build-site` (`pwsh tools/build-site.ps1`) puts both in `dist/site`. A push to `main` publishes it. After you publish a release, put its version in `RELEASE` in `site/page.blood`.
- Keep the README short and plain, for people who are not technical. Details go in `docs/`.
- Real clicks on Linux belong in a sandbox. On Windows `tools/measure-clicks.py` clicks nothing but its own window and stops when the pointer leaves it. Ask first when somebody is using the computer.
- Only `hands` talks to the system's mouse and keyboard. `click` decides when to click and stays free of FFI, so all of it can be tested.
- A key or button must never stay down: whatever ends a run releases it first, and `let_go` keeps trying for a few seconds when the system refuses.
- Saved profiles are edited by hand and by older versions. Read them through `mended`, and give every new field a default. Only the window writes them, after `load` and never without `may_save`; commands use `peek`, which changes nothing. While a run from the terminal goes on it holds `claim_run`, and the window starts nothing until it is over.
- Text from a profile goes through `plain` before it is shown. Keep the raw value for saving.
- Blood is new and changes often. Look things up instead of guessing: `blood guide list`, `blood map --sig 'std.sys.Fs*'`, `blood show --docs NAME`.
- Messages are for the person using the app: plain, short, and they say what to do next.
