#!/bin/sh
# Builds the demo and checks its answers. Set CC to try another compiler.
CC=${CC:-cc}
dir=$(mktemp -d) || exit 1
trap 'rm -rf "$dir"' EXIT
$CC -std=c99 -Wall -Wextra -Werror $CFLAGS -o "$dir/pail" demo.c demo_splash.c splash.c || exit 1
$CC -std=c99 -Wall -Wextra -Werror $CFLAGS -o "$dir/coact" demo.c coact_splash.c splash.c || exit 1
$CC -std=c99 -Wall -Wextra -Werror $CFLAGS -o "$dir/splash" splash_menu.c splash_ask.c || exit 1
tab=$(printf '\t')
bad=0
prog=pail

# ask CURSOR WORD...
ask() {
    req="1$tab$1"; shift
    for word; do req="$req$tab$word"; done
    out=$(SPLASH_REQUEST=$req "$dir/$prog" </dev/null)
}
has() {
    want=$(printf "$2")
    case "$out" in
    *"$want"*) echo "ok   $1" ;;
    *) echo "FAIL $1"; printf '%s\n' "$out"; bad=1 ;;
    esac
}
hasnt() {
    want=$(printf "$2")
    case "$out" in
    *"$want"*) echo "FAIL $1"; printf '%s\n' "$out"; bad=1 ;;
    *) echo "ok   $1" ;;
    esac
}

out=$("$dir/pail" create x);         has "runs normally when not asked" 'REAL PROGRAM RAN'
ask 1 pail '';                       has "offers subcommands" 'want=cmd'
                                     has "lists create" 'cmd\tname=create'
                                     hasnt "never reaches main" 'REAL PROGRAM'
                                     has "answer is complete" '\nend'
ask 2 pail create --;                has "wants an option" 'want=opt'
                                     has "inherits options" 'name=--quiet'
ask 3 pail create --format '';       has "wants a value" 'want=value\tfor=--format'
                                     has "lists choices" 'val\ttext=zst'
ask 2 pail create --format=z;        has "value after =" 'for=--format\tfrom=9'
ask 3 pail create -j '';             has "live values" 'val\ttext=1\thelp=one at a time'
ask 3 pail create -sv '';            has "clustered flags, first" 'help=Do not compress\tseen=1'
                                     has "clustered flags, second" 'help=Print every file\tgroup=noise\tseen=1'
ask 2 pail extract '' --keep;        has "counts flags after the cursor" 'help=Leave existing files alone\tgroup=existing\tseen=1'
ask 6 pail create -x a -x b '';      has "counts repeats" 'many=1\tseen=2'
ask 3 pail create --color '';        has "optional value is not a new word" 'want=arg\tfor=PATH'
ask 3 pail create -- '';             has "after --" 'want=arg\tfor=PATH\tnoopts=1'
ask 3 pail extract a.gz '';          has "argument already given" 'required=1\tseen=1'
ask 9 pail '';                       has "bad cursor is an error" 'err\ttext=bad cursor'
                                     hasnt "bad cursor never reaches main" 'REAL PROGRAM'
out=$(SPLASH_REQUEST= "$dir/pail");  has "empty request is an error" 'err\ttext='
out=$(SPLASH_REQUEST=2 "$dir/pail"); has "newer version is an error" 'unsupported'

prog=coact
ask 2 coact -p '';                   has "-p rules out subcommands" 'want=arg\tfor=COMMAND'
                                     hasnt "-p hides login" 'name=login'
ask 3 coact git status '';           has "another program's line" 'want=none\trest=1'
ask 3 coact lock --to-eof '';        has "needs is passed on" 'needs=--to-eof'
ask 2 coact lock --path --author x;  has "cursor flag does not swallow next flag" 'name=--author\thelp=Author name\tvalue=NAME\tseen=1'
ask 7 coact sesh join --id AAAAAAAA -- git ''; has "group-satisfied arg skips to COMMAND" 'want=none\tnoopts=1\trest=6'
ask 6 coact sesh new --exclude a --exclude b ''; has "sesh new --exclude repeats" 'name=--exclude\thelp=Name to leave out\tvalue=NAME\tmany=1\tseen=2'
ask 2 coact watch '';                has "watch offers --json" 'name=--json'

# The selector, in cases where it does not have to draw anything.
sel() { out=$(PATH="$dir:$PATH" "$dir/splash" -- "$1" "$2"); code=$?; out="$code:$out."; }
sel 'coact bil' '';                  has "single match is filled in" '0:coact billing .'
sel 'coact connect gitl' '';         has "single value is filled in" '0:coact connect gitlab .'
sel 'coact lock --lines ' '';        has "hint for free text" '3:<START-END>'
sel 'coact lock --path ' '';         has "paths go to the shell" '2:.'
sel 'ls -' '';                       has "no marker goes to the shell" '2:.'
sel 'coact bil | coact ren' '';      has "second command in a pipe" '0:coact bil | coact renew .'
sel 'coact lock --bytes 1+2 --to' ''; has "conflicting flag is not offered" '2:.'
sel 'coact lock --to-eof --fr' '';   has "needed flag unlocks another" '0:coact lock --to-eof --from .'
if command -v strip >/dev/null 2>&1; then
    cp "$dir/coact" "$dir/coact-stripped" && strip "$dir/coact-stripped"
    sel 'coact-stripped bil' '';     has "marker survives strip" '0:coact-stripped billing .'
fi
exit $bad
