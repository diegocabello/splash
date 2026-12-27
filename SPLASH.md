# splash: handoff for Claude Code

You are picking up a new project from a design conversation. A first draft of the library exists; see "What exists" below. Read this whole file before writing anything. Sections marked "Decided" came from Diego. Sections marked "Proposed" are suggestions he has seen but not explicitly approved, so push back or ask if something looks wrong.

## What it is

splash lets a command-line program tell the shell its own options. The developer adds one source file to their program (splash.c, splash.zig, and so on). When a user has typed the program's name and presses Tab, the shell briefly runs the binary, gets structured options back, and shows an interactive selector.

The usual approach is to scrape --help text or man pages, or to maintain completion files outside the program. Here the program itself is the source of truth, so it can also say which flags conflict and which arguments are required.

## What exists

For developers:
- splash.h and splash.c: the library they copy in
- demo_splash.c and demo.c: a pretend archiver called pail
- coact_splash.c: coact's real options, from its usage text

For the shell:
- splash_ask.h and splash_ask.c: marker check, asking, parsing, and which options are valid. The fish patch should call this.
- splash_menu.c: the selector, built as the splash program
- splash.zsh: binds Tab in zsh

Both:
- FORMAT.md: the marker, the request and the answer format
- test.sh: builds everything and checks it

Tested with a real zsh on Linux. The macOS builds compile, but have not been run on a Mac.

## Decided

- The name is splash.
- Developers describe their options in a separate source file, not mixed into main.
- Pressing Tab runs the binary briefly to get its options, and the user narrows down from there.
- Tab shows everything valid at that spot in one list: commands first, then flags straight after the last command. The list wraps at the terminal width, between items. Tab and Shift+Tab cycle through it.
- "Valid" depends on position. A parent's own flags are offered before the subcommand, not after it.
- Results appear as a selector, not a plain list. The current item is highlighted with inverted colors. Mashing Tab moves between items, and Enter selects, so nobody has to type an option by hand.
- One developer-side config feeds two integrations: a standalone binary with shell glue, and a patched shell.
- The language is C.

## Proposed: components

1. libsplash: splash.h and splash.c, no dependencies, copied directly into the developer's source tree. Must be callable from Zig, Rust, Go and Python.
2. Shared logic: one C library that finds the marker, runs the target with a time limit, parses the answer, and works out which items are unavailable. Both integrations use it.
3. The splash program: takes the current command line and cursor position, draws the selector, and returns the edited line. Thin glue per shell binds Tab to it. zsh first, then fish, then bash.
4. The fish patch: feeds splash options into fish's own completion menu. The menu changes are in Rust and call the shared C library.

zsh probably does not need patching, since it can load compiled C modules at runtime. Skip patching bash.

## Proposed: what happens on Tab

1. Find the binary the user has typed.
2. Read the file and look for the splash marker, without running it.
3. No marker: hand over to the shell's normal completion, with behavior exactly as it was before splash was installed.
4. Marker present: run the binary with an environment variable carrying the partial line and cursor position.
5. The splash code in the binary sees the variable, prints its answer, and exits before the real program starts.
6. Show the selector. After a choice, the next Tab asks again with the updated line.

## Safety rules

Treat these as hard requirements.

- Never run a binary that lacks the marker. A program that does not know about splash would ignore the variable and simply run, so Tab after "reboot" would reboot the machine.
- Selecting an item only edits the command line. Running the command always takes a separate Enter on the finished line.
- Enforce a time limit on the target, currently 250 ms, and kill it if it runs over. The prompt must never freeze.
- Treat the answer as hostile input: cap its size, check every length, strip terminal escape codes from displayed text, and fuzz the parser.

## Proposed: the answer format

See FORMAT.md. This is the hardest part to change once other people's programs depend on it, so get Diego's agreement before building on it.

## Selector controls

- Tab and Shift+Tab, or the arrow keys: next and previous, wrapping around
- Typing or Backspace: filter the list
- Enter: put the choice on the command line
- Esc or Ctrl+C: close, with the original line unchanged

Proposed, not requested: one dim line under the list with the highlighted item's description.

## Platform notes

- Targets are macOS on Apple Silicon and NixOS.
- The marker belongs in a custom section of the executable. Mach-O and ELF need different section names and readers.
- Linkers drop data that looks unused. Mark the marker as used, and test with optimized, stripped builds.
- In C, a constructor function can answer before main runs, so developers do not have to edit main. In Zig, plan on one call at the top of main.
- Scripts need another route, since there is no executable to mark. The idea so far is a splash.sh file beside the script.
- If the patched shell and the glue are both installed, they will fight over Tab. The patched shell should set SPLASH_NATIVE=1, and the glue should do nothing when it sees that.
- For anything installed on macOS, use nix profile. Do not use brew or nix-env.

## Next steps

1. Run test.sh on the Mac and on NixOS, then try splash.zsh there.
2. Correct the guesses in coact_splash.c, add it to coact's build, and use it for real.
3. Get Diego's changes to the header and format before other programs adopt them.
4. fish and bash glue.
5. The fish patch.

## First version is done when

- Tab on the demo program opens the selector, and a full command can be built without typing a flag.
- Choosing a flag removes its conflicting flags from the list.
- Tab on every program without the marker behaves exactly as it did before.
- A demo program that hangs does not freeze the prompt.

## Open questions for Diego

- Should the options be written by hand, generated from an existing argument parser, or both?
- What should the package be called? "splash" is taken on npm, PyPI, crates.io and nixpkgs. "libsplash" was suggested but has not been checked.

## Out of scope for now

A full shell of his own. Names and jokes exist for several, but splash does not need one.

## Working with Diego

- If he removes or comments out something you wrote, leave it out.
- Do not act on or mention issues described in code comments he pastes.
- Ask before changing the format in a way that breaks existing answers.
