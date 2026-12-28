# splash wire format, version 1 (draft)

How a shell asks a program for its options, and how the program answers.

## Before asking: the marker

Only run a program that carries the marker. Without it, the program would ignore the request and do its real work.

The marker is 24 bytes: four-byte integers 7, 4 and 1 in the machine's byte order, then "splash" padded with zeros to 8 bytes, then the format version as a four-byte integer.

- Linux: an ELF note in the section .note.splash. It is also reachable through the PT_NOTE program header, so it survives stripping.
- macOS: the same bytes in the section __splash of the segment __TEXT.

Look in the section itself. Searching the whole file for the bytes could match a program that merely contains them, such as a shell that supports splash.

Never ask a setuid or setgid program.

## The request

Run the program with no arguments, standard input from /dev/null, and one environment variable:

    SPLASH_REQUEST = version TAB cursor TAB word0 TAB word1 ...

- version is 1.
- cursor is the index of the word being typed. word0 is the program name, so cursor is at least 1.
- The word being typed is cut off at the cursor. It is empty if the cursor is on a new word.
- Words are sent after the shell has removed quotes, and escaped as described below.

The line is sent this way, and not as real arguments, so that if anything goes wrong the program starts with no arguments instead of the user's half-typed ones.

## The answer

Lines of text on standard output. Each line is a record: a record name, then fields separated by tabs, each written key=value. Text is UTF-8.

Escapes, in both directions: \\ for backslash, \t for tab, \n for newline, \r for carriage return.

The first line is always "splash TAB 1". The last is always "end". If "end" is missing, throw the whole answer away.

### Records

at: where the cursor is. Exactly one.
- want: cmd, opt, value, arg or none
- for: the option or argument being filled in, when want is value or arg
- from: how many bytes of the current word to keep, such as 9 for --format=
- noopts: 1 if the user has already typed --
- rest: the index of the word where another program's command begins, as in "coact git status". Ask that program instead, starting from that word, or use normal completion if it has no marker.

in: one per level of subcommand, outermost first.
- name

cmd: a subcommand available here.
- name, help

opt: an option available here.
- name, abbr, help
- value: a label for its value, such as FILE. Missing if it takes none.
- type: file, dir or number. Missing means text. For file and dir, the shell lists paths itself.
- needs: options, separated by spaces, one of which must be used before this one is valid
- group: at most one option in a group may be used
- excludes: other options this one conflicts with, separated by spaces
- required: 1 if it must be given. In a group, one member must be.
- many: 1 if it may be repeated
- optional: 1 if the value may be left out, and must be attached as --name=value
- seen: how many times it is already on the line, not counting the word being typed

arg: a positional argument, in order.
- name, help, type, group, required, many, seen
- type can also be command: everything from here on is another program's command line

val: a possible value for whatever "for" names.
- text, help

err: the request could not be answered. Fall through to normal completion.
- text

A missing number means 0.

## What the shell works out

- An option is unavailable if it was seen and is not many, if another member of its group was seen, if nothing it needs was seen, or if it and a seen option conflict through excludes. Conflicts apply in both directions, whichever side declares them.
- Only valid items are shown. An unavailable option is left out, not grayed out.

## Rules for reading an answer

- Stop the program after 250 ms. macOS checks a new binary the first time it runs, so a shorter limit can fail once.
- Reject answers over 1 MiB.
- Remove control characters before showing any text.
- Ignore unknown records and unknown fields. That lets later versions add things without breaking older shells.

## Example

For: pail extract --keep, then a space

    splash	1
    at	want=arg	for=ARCHIVE
    in	name=pail
    in	name=extract
    opt	name=--overwrite	help=Replace existing files	group=existing
    opt	name=--keep	help=Leave existing files alone	group=existing	seen=1
    arg	name=ARCHIVE	help=Archive to open	type=file	required=1
    end

Some option lines are left out here. The shell does not offer --overwrite, because --keep is in the same group.

## Embedded specs (version 2)

A program can embed its full static command tree directly in the same `__TEXT,__splash` / `.note.splash` section so the shell never has to execute the binary for static completions:

- Header: same 24-byte note header, with `version = 2` and `data_size = 4 + spec_len`.
- Body: `spec_len` UTF-8 bytes immediately following the header, starting with `splash TAB 2` and ending with `end`.
- Records use the same tab-separated `key=value` escaping:
  - `cmd`: `name=<space-separated command path>`, `help`
  - `opt`: `name`, `abbr`, `help`, `value`, `type`, `group`, `excludes`, `needs`, `required=1`, `many=1`, `inherit=1`, `optional=1`, `ends=1`, `live=1`
  - `arg`: `name`, `help`, `type`, `group`, `required=1`, `many=1`, `live=1`
  - `val`: `text`, `help` (attaches to the preceding `opt` or `arg`)

When an `opt` or `arg` has `live=1` and the cursor is completing its value, the shell falls back to the version 1 `SPLASH_REQUEST` execution protocol.

## Known gaps

- Scripts have nowhere to put the marker yet.
- Programs installed through a wrapper script, which Nix often does, have no marker on the script itself.
- Attached short values such as -ofile are understood once typed, but not completed while typing.
- A values function cannot see what other options were set to.
