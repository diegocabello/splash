# splash

Interactive shell completion driven by self-describing binaries.

Instead of maintaining external completion scripts or scraping `--help`, a CLI embeds its command tree directly into its own executable (`__TEXT,__splash` on macOS, `.note.splash` on ELF). When you press `Tab`, `splash` reads the spec straight out of the binary — without executing it — and opens an inline selector below your prompt.

## Features

- **Zero-exec static completion (v2)**: `splash` reads the embedded spec via `pread()` directly from Mach-O, Fat Mach-O, and ELF binaries (survives `strip`), cached in RAM by `(dev, ino, size, mtime)` with no disk cache or hashing.
- **Dynamic fallback (v1)**: CLIs that need live runtime values can link `splash.c` (or mark fields `live=1`) and answer `SPLASH_REQUEST` with a 250 ms timeout.
- **Position- & constraint-aware**: knows subcommand trees, inherited flags, required arguments, mutual-exclusion `group`s, `excludes`, `needs`, repeatable flags, and delegated sub-commands (`coact git ...`).
- **3-line inline selector**:
  1. **Bold** wrapped list of valid subcommands, positional args (`<FILE>`, `[ARGS...]`), and flags (`[--format <FMT>]`, `[--color[=<WHEN>]]`).
  2. Wrapped non-bold preview of the highlighted subcommand's own args and options.
  3. Description of the highlighted item.
- **Fast zsh integration**: `splash.zsh` runs a persistent `splash --serve` worker (~1–3 ms Tab-to-menu), expands zsh aliases for lookup, preserves `TRAPALRM` prompts, and falls back untouched to normal zsh completion for unmarked binaries and file/dir arguments.

## Controls

| Key | Action |
| :--- | :--- |
| `Tab` / `Right` / `Down` | Next item |
| `Shift+Tab` / `Left` / `Up` | Previous item |
| `Enter` | Insert item (or hand off `<FILE>`/`<DIR>` to normal shell completion) |
| Type / `Backspace` | Filter live or edit across spaces |
| `Option+Backspace` / `Ctrl+W` | Delete previous word |
| `Ctrl+U` | Clear line and close |
| `Esc` / `Ctrl+C` | Cancel and restore original line |

## Install

### With Nix

```sh
nix profile add github:diegocabello/splash
```

Then add to the end of `~/.zshrc` (after `compinit` and any plugin that binds `Tab`):

```zsh
source ~/.nix-profile/share/splash/splash.zsh
```

### From source

```sh
cc -std=c99 -O2 -Wall -Wextra -Werror -o splash splash_menu.c splash_ask.c
```

Put `splash` on your `PATH` and source `splash.zsh` at the end of `~/.zshrc`.

## Adding splash to a CLI

### Embedded v2 spec (recommended, zero-exec)

Embed a 24-byte ELF-note header (`{7, 4 + spec_len, 1, "splash\0\0", 2}`) followed by a UTF-8 tab-separated spec in `__TEXT,__splash` (macOS) or `.note.splash` (ELF). Works from C, Zig, Rust, or any compiled language with zero runtime dependency.

In C, include [`splash.h`](splash.h) and use `SPLASH_SPEC(...)`:

```c
#include "splash.h"

SPLASH_SPEC(
    "splash\t2\n"
    "cmd\tname=mycli\thelp=Example tool\n"
    "opt\tname=--version\thelp=Show version\tends=1\n"
    "cmd\tname=mycli build\thelp=Build the project\n"
    "opt\tname=--release\tgroup=mode\thelp=Release build\n"
    "opt\tname=--debug\tgroup=mode\thelp=Debug build\n"
    "opt\tname=--out\tabbr=-o\tvalue=DIR\ttype=dir\thelp=Output directory\n"
    "arg\tname=TARGET\thelp=Build target\n"
    "val\ttext=app\thelp=Main binary\n"
    "val\ttext=tests\thelp=Test suite\n"
    "end\n"
);
```

See [`FORMAT.md`](FORMAT.md) for the full v1 and v2 binary/wire specification.

### Dynamic v1 C library

For completions that require computing live values at Tab time, copy `splash.h` and `splash.c` into your project, describe your command tree with `splash_cmd`/`splash_opt`/`splash_arg`, and end the file with `SPLASH_PROGRAM(root)`. See [`demo_splash.c`](demo_splash.c) and [`coact_splash.c`](coact_splash.c) for complete examples.

## Development & Tests

```sh
sh ./test.sh
```

## Repo layout

- [`FORMAT.md`](FORMAT.md) — binary section layout, v1 request/answer wire protocol, and v2 embedded spec format
- [`splash.h`](splash.h) / [`splash.c`](splash.c) — standalone C library (`SPLASH_SPEC` for v2, `SPLASH_PROGRAM` for v1)
- [`splash_ask.h`](splash_ask.h) / [`splash_ask.c`](splash_ask.c) — Mach-O/ELF reader, v2 spec parser/evaluator, v1 runner, constraint checker
- [`splash_menu.c`](splash_menu.c) — interactive terminal selector & `--serve` worker
- [`splash.zsh`](splash.zsh) — zsh `Tab` widget and persistent worker glue
- [`flake.nix`](flake.nix) — Nix package build & check
- [`demo.c`](demo.c), [`demo_splash.c`](demo_splash.c), [`coact_splash.c`](coact_splash.c) — example specs
- [`test.sh`](test.sh) — end-to-end test suite

