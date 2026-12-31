# Using the click engine in your own Blood project

The package `click` decides when to press, for how long and when to stop. It has no C code and never touches the real mouse. Add it to a
project made with `blood new myapp`:

```sh
blood pkg add github:Mouhand-Kaddo/bloodclicker@v0.1.0 --path click --caps Clock
```

You give it a `Hands` service, and it calls that to press, move and look. Put this in `main.blood` and start it with `blood run`. It prints
five presses and clicks nothing:

```blood
namespace myapp

/// A mouse that only says what it would do.
layer PaperHands: click.Hands needs { std.sys.Stdio } {
    fn send(strokes: [click.Stroke]) -> u64 {
        for s in strokes {
            std.sys.Stdio.eprintln(if s.down { "press" } else { "let go" })
        }
        strokes.len()
    }
    fn move_to(_spot: click.Spot) -> bool { true }
    fn pointer() -> Option<click.Spot> { .None }
    fn is_down(_key: click.Key) -> bool { false }
    fn screens() -> Vec<click.Area> { [] }
    fn is_over_self() -> bool { false }
    fn was_nudged() -> bool { false }
}

pub fn main() {
    provide { std.sys.Host, PaperHands } {
        let profile = click.Profile { amount: 10.0, click_limit: 5 }
        let report = click.run(profile, 1, false, { => false }, { _ => })
        std.sys.Stdio.eprintln("${report.tally.clicks} clicks")
    }
}
```

Leave out the limit and it goes on until the function you pass, here `{ => false }`, returns true. All settings are in
[profile.blood](../click/profile.blood).

For real clicks, look at the package [hands](../hands). It works on Windows, X11 and Wayland, and needs `--allow-ffi` because it has C code.
It was made for Bloodclicker and its messages name the app, so read it as an example before you build on it.

The [tests](../click/click_tests.blood) swap in a mouse and a clock that exist only in memory, so a long run is over at once.
