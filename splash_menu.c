/* splash: the selector. Shell glue runs it as
 *
 *     splash [--again] -- TEXT-BEFORE-CURSOR TEXT-AFTER-CURSOR
 *
 * It draws on the terminal and prints the new text before the cursor.
 * Exit status tells the glue what to do:
 *   0  use the printed text
 *   1  cancelled, restore the original line
 *   2  not ours, use the shell's normal completion
 *   3  nothing to pick, show the printed hint
 *   4  the user typed a character: use the printed text and run again --again
 *   5  nothing matches any more, keep the line as it is
 */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#include "splash_ask.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

enum { USE = 0, CANCEL = 1, NOT_OURS = 2, HINT = 3, RETRY = 4, NO_MATCH = 5 };
#define MAX_WORDS 1024

/* ---- splitting the line ---- */

typedef struct {
    char *w[MAX_WORDS];
    size_t start[MAX_WORDS];
    int n;
    int open_word;      /* the line ends inside the last word */
    int odd;            /* unfinished quote or redirection at the end */
} words;

static int is_assignment(const char *s)
{
    const char *p = s;
    while (*p == '_' || (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z')
           || (p > s && *p >= '0' && *p <= '9')) p++;
    return p > s && *p == '=';
}

/* Keep the words of the command the cursor is in. With stop set, end at the
 * first operator instead, for the text after the cursor. */
static void split(const char *s, words *o, int stop)
{
    size_t i = 0;
    int redirect = 0;
    memset(o, 0, sizeof *o);
    for (;;) {
        char *w, q = 0;
        size_t n = 0, start;
        while (s[i] == ' ' || s[i] == '\t') i++;
        if (!s[i]) { o->odd = redirect; return; }
        if (strchr(";|&()\n`", s[i])) {
            if (stop) return;
            o->n = 0; redirect = 0; i++;
            continue;
        }
        if (s[i] == '<' || s[i] == '>') { redirect = 1; i++; continue; }
        start = i;
        w = malloc(strlen(s + i) + 1);
        if (!w) exit(NOT_OURS);
        for (; s[i]; i++) {
            char c = s[i];
            if (q == '\'') { if (c == q) q = 0; else w[n++] = c; }
            else if (c == '\\' && s[i + 1]) w[n++] = s[++i];
            else if (q) { if (c == q) q = 0; else w[n++] = c; }
            else if (c == '\'' || c == '"') q = c;
            else if (strchr(" \t;|&()<>\n`", c)) break;
            else w[n++] = c;
        }
        w[n] = 0;
        if (!s[i]) { o->open_word = 1; o->odd = q || redirect; }
        if (redirect) { redirect = 0; free(w); if (!s[i]) return; continue; }
        if (o->n == 0 && is_assignment(w)) { free(w); if (!s[i]) return; continue; }
        if (o->n == MAX_WORDS - 2) exit(NOT_OURS);
        o->start[o->n] = start;
        o->w[o->n++] = w;
        if (!s[i]) return;
    }
}

static void print_quoted(const char *s)
{
    if (!strpbrk(s, " \t\n'\"\\$`;|&()<>*?[]{}!#~")) { fputs(s, stdout); return; }
    putchar('\'');
    for (; *s; s++) if (*s == '\'') fputs("'\\''", stdout); else putchar(*s);
    putchar('\'');
}

static int find_program(const char *name, char *out, size_t size)
{
    const char *p = getenv("PATH");
    struct stat st;
    if (strchr(name, '/'))
        return snprintf(out, size, "%s", name) < (int)size && !access(out, X_OK);
    for (; p && *p; p += strcspn(p, ":"), p += *p == ':') {
        int n = (int)strcspn(p, ":");
        if (snprintf(out, size, "%.*s/%s", n, p, name) < (int)size && n
            && !access(out, X_OK) && !stat(out, &st) && S_ISREG(st.st_mode)) return 1;
    }
    return 0;
}

/* ---- the list ---- */

enum { ITEM_INSERT = 0, ITEM_ARG_SHELL, ITEM_ARG_HINT };

typedef struct {
    const char *text, *label, *help, *abbr;
    char *preview;
    int kind;
    int is_cmd;
    int space;          /* add a space after it */
    int missing;
} item;

static item *items;
static int nitems;
static const char *g_path;
static char **g_words;
static int g_nwords, g_cur, g_limit;

static int starts(const char *s, const char *with)
{
    return s && !strncmp(s, with, strlen(with));
}

static char *fmt_arg_label(const splash_answer *a, const splash_record *r, const char *name)
{
    int req = splash_is_missing(a, r);
    int many = splash_num(r, "many");
    size_t len = strlen(name) + 8;
    char *s = malloc(len);
    if (!s) exit(NOT_OURS);
    snprintf(s, len, req ? "<%s>%s" : "[%s%s]", name, many ? "..." : "");
    return s;
}

static char *fmt_opt_label(const splash_answer *a, const splash_record *r, const char *text)
{
    const char *val = splash_get(r, "value");
    int req = splash_is_missing(a, r);
    int optval = splash_num(r, "optional");
    int many = splash_num(r, "many");
    size_t len = strlen(text) + (val ? strlen(val) : 0) + 16;
    char *s = malloc(len), *p = s;
    if (!s) exit(NOT_OURS);
    if (!req) *p++ = '[';
    p += sprintf(p, "%s", text);
    if (val) {
        if (optval) p += sprintf(p, "[=<%s>]", val);
        else p += sprintf(p, " <%s>", val);
    }
    if (many) p += sprintf(p, "...");
    if (!req) *p++ = ']';
    *p = 0;
    return s;
}

static void add(const splash_answer *a, const splash_record *r,
                const char *text, const char *label, int kind, int is_cmd, int space)
{
    item *i = &items[nitems++];
    if (!text) { nitems--; return; }
    i->text = text;
    i->label = label ? label : text;
    i->help = splash_get(r, "help");
    i->abbr = splash_get(r, "abbr");
    i->kind = kind;
    i->is_cmd = is_cmd;
    i->space = space;
    i->missing = splash_is_missing(a, r);
}

/* Everything valid here that starts with what was typed: commands, args, then flags. */
static void collect(const splash_answer *a, const char *want, const char *typed, int no_opts)
{
    int nvals = 0;
    items = calloc((size_t)a->nrec, sizeof *items);
    if (!items) exit(NOT_OURS);
    for (int i = 0; i < a->nrec; i++) {
        const splash_record *r = &a->rec[i];
        const char *t = splash_get(r, "text"), *n = splash_get(r, "name");
        if (!strcmp(r->type, "val") && starts(t, typed)) { add(a, r, t, t, ITEM_INSERT, 0, 1); nvals++; }
        if (!strcmp(r->type, "cmd") && !strcmp(want, "cmd") && starts(n, typed))
            add(a, r, n, n, ITEM_INSERT, 1, 1);
    }
    if (!strcmp(want, "value") || !strcmp(want, "none")) return;
    if (!*typed && nvals == 0 && (!strcmp(want, "arg") || !strcmp(want, "cmd"))) {
        for (int i = 0; i < a->nrec; i++) {
            const splash_record *r = &a->rec[i];
            const char *n = splash_get(r, "name"), *t = splash_get(r, "type");
            int kind;
            if (strcmp(r->type, "arg") || !n || !splash_is_valid(a, r)) continue;
            kind = t && (!strcmp(t, "file") || !strcmp(t, "dir") || !strcmp(t, "command"))
                 ? ITEM_ARG_SHELL : ITEM_ARG_HINT;
            add(a, r, n, fmt_arg_label(a, r, n), kind, 0, 0);
        }
    }
    if (no_opts) return;
    for (int i = 0; i < a->nrec; i++) {
        const splash_record *r = &a->rec[i];
        const char *n = splash_get(r, "name"), *b = splash_get(r, "abbr");
        if (strcmp(r->type, "opt") || !splash_is_valid(a, r)) continue;
        if (starts(n, typed)) add(a, r, n, fmt_opt_label(a, r, n), ITEM_INSERT, 0, 1);
        else if (starts(b, typed)) add(a, r, b, fmt_opt_label(a, r, b), ITEM_INSERT, 0, 1);
    }
}

static void sbuf_add(char **buf, size_t *len, size_t *cap, const char *s)
{
    size_t n = strlen(s);
    if (*len + n + 1 > *cap) {
        size_t need = *len + n + 1;
        *cap = *cap ? *cap * 2 : 256;
        while (*cap < need) *cap *= 2;
        *buf = realloc(*buf, *cap);
        if (!*buf) _exit(CANCEL);
    }
    memcpy(*buf + *len, s, n);
    *len += n;
    (*buf)[*len] = 0;
}

static void sbuf_sep(char **buf, size_t *len, size_t *cap, const char *s)
{
    if (*len) sbuf_add(buf, len, cap, "\t");
    sbuf_add(buf, len, cap, s);
}

/* Lazily query the binary for the highlighted subcommand's own subcommands, args and options. */
static const char *get_preview(int idx)
{
    char *pwords[2 * MAX_WORDS + 1];
    static char empty[] = "";
    splash_answer pa;
    const char *want, *what;
    int no_opts, nvals = 0, req_val = 1;
    char *buf = NULL;
    size_t len = 0, cap = 0;

    if (!items[idx].is_cmd || !g_path) return NULL;
    if (items[idx].preview) return items[idx].preview[0] ? items[idx].preview : NULL;
    if (g_nwords + 1 >= 2 * MAX_WORDS) { items[idx].preview = empty; return NULL; }

    for (int i = 0; i < g_cur; i++) pwords[i] = g_words[i];
    pwords[g_cur] = (char *)items[idx].text;
    pwords[g_cur + 1] = empty;
    for (int i = g_cur + 1; i < g_nwords; i++) pwords[i + 1] = g_words[i];

    if (splash_ask(g_path, pwords, g_nwords + 1, g_cur + 1, g_limit, &pa)) {
        items[idx].preview = empty;
        return NULL;
    }
    want = splash_get(&pa.rec[0], "want");
    what = splash_get(&pa.rec[0], "for");
    no_opts = splash_num(&pa.rec[0], "noopts");

    if (want && !strcmp(want, "cmd")) {
        for (int i = 0; i < pa.nrec; i++) {
            const char *n = splash_get(&pa.rec[i], "name");
            if (!strcmp(pa.rec[i].type, "cmd") && n) sbuf_sep(&buf, &len, &cap, n);
        }
    }
    for (int i = 0; i < pa.nrec; i++) {
        if (!strcmp(pa.rec[i].type, "val")) nvals++;
        if (what && !strcmp(pa.rec[i].type, "arg")) {
            const char *n = splash_get(&pa.rec[i], "name");
            if (n && !strcmp(n, what)) req_val = splash_is_missing(&pa, &pa.rec[i]);
        }
    }
    if (nvals > 0) {
        if (len) sbuf_add(&buf, &len, &cap, "\t");
        sbuf_add(&buf, &len, &cap, req_val ? "<" : "[");
        for (int i = 0, first = 1; i < pa.nrec; i++) {
            const char *t = splash_get(&pa.rec[i], "text");
            if (strcmp(pa.rec[i].type, "val") || !t) continue;
            if (!first) sbuf_add(&buf, &len, &cap, "|");
            sbuf_add(&buf, &len, &cap, t);
            first = 0;
        }
        sbuf_add(&buf, &len, &cap, req_val ? ">" : "]");
    } else if (want && (!strcmp(want, "arg") || !strcmp(want, "cmd"))) {
        for (int i = 0; i < pa.nrec; i++) {
            const char *n = splash_get(&pa.rec[i], "name");
            if (strcmp(pa.rec[i].type, "arg") || !n || !splash_is_valid(&pa, &pa.rec[i])) continue;
            char *lbl = fmt_arg_label(&pa, &pa.rec[i], n);
            sbuf_sep(&buf, &len, &cap, lbl);
            free(lbl);
        }
    }
    if (!no_opts && want && strcmp(want, "value") && strcmp(want, "none")) {
        for (int i = 0; i < pa.nrec; i++) {
            const char *n = splash_get(&pa.rec[i], "name");
            if (strcmp(pa.rec[i].type, "opt") || !splash_is_valid(&pa, &pa.rec[i])) continue;
            if (!n) n = splash_get(&pa.rec[i], "abbr");
            if (!n) continue;
            char *lbl = fmt_opt_label(&pa, &pa.rec[i], n);
            sbuf_sep(&buf, &len, &cap, lbl);
            free(lbl);
        }
    }
    splash_free(&pa);
    items[idx].preview = buf ? buf : empty;
    return items[idx].preview[0] ? items[idx].preview : NULL;
}

/* ---- drawing ---- */

static int tty = -1;
static struct termios before;
static int columns, room, drawn;
static char *fbuf;
static size_t flen, fcap;

static void write_all(int fd, const char *s, size_t len)
{
    size_t at = 0;
    while (at < len) {
        ssize_t n = write(fd, s + at, len - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) _exit(CANCEL);
        at += (size_t)n;
    }
}

static void frame_put(const char *s, size_t n)
{
    if (flen + n > fcap) {
        size_t need = flen + n;
        fcap = fcap ? fcap * 2 : 4096;
        while (fcap < need) fcap *= 2;
        fbuf = realloc(fbuf, fcap);
        if (!fbuf) _exit(CANCEL);
    }
    memcpy(fbuf + flen, s, n);
    flen += n;
}

static void frame_out(const char *s) { frame_put(s, strlen(s)); }

static void frame_flush(void)
{
    write_all(tty, fbuf, flen);
    flen = 0;
}

static int width(const char *s)
{
    int n = 0;
    for (; *s; s++) n += ((unsigned char)*s & 0xc0) != 0x80;
    return n;
}

/* Append at most max characters from s[0..blen) to the frame buffer. */
static int frame_cut_n(const char *s, size_t blen, int max)
{
    int n = 0;
    const char *e = s, *lim = s + blen;
    if (max <= 0) return 0;
    while (e < lim && *e) {
        if (n == max) break;
        for (e++; e < lim && ((unsigned char)*e & 0xc0) == 0x80; e++) {}
        n++;
    }
    frame_put(s, (size_t)(e - s));
    return n;
}

/* Append at most max characters to the frame buffer. */
static int frame_cut(const char *s, int max)
{
    return frame_cut_n(s, strlen(s), max);
}

static int preview_lines(const char *prev)
{
    int n = 0, at = 0;
    if (!prev || !*prev) return 0;
    while (*prev) {
        const char *sep = strchr(prev, '\t');
        size_t blen = sep ? (size_t)(sep - prev) : strlen(prev);
        int w = 0;
        for (size_t i = 0; i < blen; i++) w += ((unsigned char)prev[i] & 0xc0) != 0x80;
        if (at && at + w + 2 > columns - 1) { n++; at = 0; }
        at += w + 2;
        prev += blen + (sep != NULL);
    }
    return n + 1;
}

static void size(void)
{
    struct winsize ws;
    columns = 80; room = 24;
    if (!ioctl(tty, TIOCGWINSZ, &ws) && ws.ws_col && ws.ws_row) {
        columns = ws.ws_col; room = ws.ws_row;
    }
    if (columns < 4) columns = 4;
}

static void erase(void)
{
    const char seq[] = "\033[?2026h\0337\n\r\033[J\0338\033[?2026l";
    write_all(tty, seq, sizeof seq - 1);
}

static void erase_tty(void)
{
    int fd = open("/dev/tty", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        const char seq[] = "\033[?2026h\0337\n\r\033[J\0338\033[?2026l";
        if (write(fd, seq, sizeof seq - 1) < 0) {}
        close(fd);
    }
}

/* A plain line feed keeps the column, because output processing is off. So this
 * makes space below the cursor and comes back to the same place. */
static void make_space(int lines)
{
    char up[16];
    if (lines <= drawn) return;
    for (int i = 0; i < lines; i++) frame_out("\n");
    snprintf(up, sizeof up, "\033[%dA", lines);
    frame_out(up);
    drawn = lines;
}

static void draw(int sel)
{
    int *line = malloc((size_t)nitems * sizeof *line);
    const char *prev = get_preview(sel);
    int has_desc = ((items[sel].help && *items[sel].help)
                    || (items[sel].abbr && strcmp(items[sel].abbr, items[sel].text))
                    || items[sel].missing) && room > 3;
    int prev_rows = prev && *prev && room > 4 ? preview_lines(prev) : 0;
    int max_prev = room - 2 - has_desc;
    if (max_prev < 0) max_prev = 0;
    if (prev_rows > max_prev) prev_rows = max_prev;
    int extra = prev_rows + has_desc;
    int at = 0, n = 0, max = room - 1 - extra, first = 0, shown, col = 0;
    if (!line) _exit(CANCEL);
    if (max < 1) max = 1;
    for (int i = 0; i < nitems; i++) {          /* wrap between items only */
        int w = width(items[i].label) + 2;
        if (at && at + w > columns - 1) { n++; at = 0; }
        line[i] = n;
        at += w;
    }
    n++;
    if (line[sel] >= max) first = line[sel] - max + 1;
    shown = n - first < max ? n - first : max;
    flen = 0;
    frame_out("\033[?2026h");
    make_space(shown + extra);
    frame_out("\0337\n\r\033[J");
    for (int i = 0, now = first; i < nitems; i++) {
        if (line[i] < first || line[i] >= first + shown) continue;
        if (line[i] != now) { frame_out("\n\r"); now = line[i]; col = 0; }
        frame_out(i == sel ? "\033[1;7m" : "\033[1m");
        col += frame_cut(" ", columns - 1 - col);
        col += frame_cut(items[i].label, columns - 1 - col);
        col += frame_cut(" ", columns - 1 - col);
        frame_out("\033[0m");
    }
    if (prev_rows > 0) {
        const char *p = prev;
        int row = 0, pcol = 0;
        frame_out("\n\r");
        while (*p) {
            const char *sep = strchr(p, '\t');
            size_t blen = sep ? (size_t)(sep - p) : strlen(p);
            int w = 0;
            for (size_t i = 0; i < blen; i++) w += ((unsigned char)p[i] & 0xc0) != 0x80;
            if (pcol && pcol + w + 2 > columns - 1) {
                row++;
                if (row >= prev_rows) break;
                frame_out("\n\r");
                pcol = 0;
            }
            pcol += frame_cut(" ", columns - 1 - pcol);
            pcol += frame_cut_n(p, blen, columns - 1 - pcol);
            pcol += frame_cut(" ", columns - 1 - pcol);
            p += blen + (sep != NULL);
        }
    }
    if (has_desc) {
        int left = columns - 1;
        frame_out("\n\r");
        left -= frame_cut(" ", left);
        if (items[sel].help) left -= frame_cut(items[sel].help, left);
        if (items[sel].abbr && strcmp(items[sel].abbr, items[sel].text)) {
            if (items[sel].help) left -= frame_cut("  ", left);
            left -= frame_cut("(", left);
            left -= frame_cut(items[sel].abbr, left);
            left -= frame_cut(")", left);
        }
        if (items[sel].missing) frame_cut("  (required)", left);
    }
    frame_out("\0338\033[?2026l");
    frame_flush();
    free(line);
}

static void restore(void) { if (tty >= 0) tcsetattr(tty, TCSANOW, &before); }

static void quit(int sig)
{
    (void)sig;
    restore();
    _exit(CANCEL);
}

static int key(void)
{
    unsigned char c;
    ssize_t n;
    do n = read(tty, &c, 1); while (n < 0 && errno == EINTR);
    return n == 1 ? c : -1;
}

/* select, because poll does not work on terminals on macOS. */
static int more_soon(void)
{
    struct timeval t = {0, 40000};
    fd_set f;
    FD_ZERO(&f);
    FD_SET(tty, &f);
    return select(tty + 1, &f, NULL, NULL, &t) > 0;
}

enum { K_NEXT = 1000, K_PREV, K_ESC, K_OTHER };

static int read_key(void)
{
    int c = key();
    if (c == '\t') return K_NEXT;
    if (c == -1 || c == 3 || c == 7) return K_ESC;
    if (c != 27) return c;
    if (!more_soon()) return K_ESC;     /* a lone Esc */
    c = key();
    if (c != '[' && c != 'O') return K_OTHER;
    do c = key(); while (c != -1 && (c < 0x40 || c > 0x7e));
    if (c == 'Z' || c == 'D' || c == 'A') return K_PREV;
    if (c == 'C' || c == 'B') return K_NEXT;
    return K_OTHER;
}

/* Returns the chosen item, -1 for cancel, or -2 with *typed set. */
static int choose(int *typed)
{
    struct termios t;
    int sel = 0, result;
    tty = open("/dev/tty", O_RDWR | O_CLOEXEC);
    if (tty < 0 || tcgetattr(tty, &before)) exit(NOT_OURS);
    signal(SIGTERM, quit); signal(SIGHUP, quit); signal(SIGINT, quit);
    t = before;
    t.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN);
    t.c_iflag &= ~(tcflag_t)(ICRNL | IXON);
    t.c_oflag &= ~(tcflag_t)OPOST;
    t.c_cc[VMIN] = 1; t.c_cc[VTIME] = 0;
    tcsetattr(tty, TCSANOW, &t);
    for (;;) {
        int k;
        size();
        draw(sel);
        k = read_key();
        if (k == K_NEXT) sel = (sel + 1) % nitems;
        else if (k == K_PREV) sel = (sel + nitems - 1) % nitems;
        else if (k == '\r' || k == '\n') { result = sel; break; }
        else if (k == K_ESC) { result = -1; break; }
        else if (k == 127 || k == 8 || (k >= 32 && k < 256)) { *typed = k; result = -2; break; }
    }
    if (result != -2) erase();
    restore();
    return result;
}

/* ---- main ---- */

int main(int argc, char **argv)
{
    static words l, r;
    static char path[PATH_MAX];
    static char empty[] = "";
    splash_answer a;
    const splash_record *at, *slot = NULL;
    const char *left, *right, *want, *what, *typed, *type, *cur;
    char *all[2 * MAX_WORDS];
    int again = 0, i = 1, n, c, base = 0, from, limit, pick, ch = 0;

    if (i < argc && !strcmp(argv[i], "--again")) { again = 1; i++; }
    if (argc - i != 3 || strcmp(argv[i], "--")) {
        fputs("usage: splash [--again] -- LEFT RIGHT\n", stderr);
        return NOT_OURS;
    }
    left = argv[i + 1]; right = argv[i + 2];
    split(left, &l, 0);
    split(right, &r, 1);
    if (l.odd || l.n == 0) { if (again) erase_tty(); return again ? NO_MATCH : NOT_OURS; }
    if (!l.open_word) { l.start[l.n] = strlen(left); l.w[l.n++] = empty; }
    if (l.n < 2) { if (again) erase_tty(); return again ? NO_MATCH : NOT_OURS; } /* still typing the program */
    limit = getenv("SPLASH_TIMEOUT_MS") ? atoi(getenv("SPLASH_TIMEOUT_MS")) : 0;
    if (limit <= 0) limit = 250;

    /* "coact git st": once coact says the rest is another command, ask that one. */
    for (;;) {
        n = 0;
        for (i = base; i < l.n; i++) all[n++] = l.w[i];
        c = n - 1;
        i = *right && *right != ' ' && *right != '\t';  /* skip a cut-off word */
        for (; i < r.n; i++) all[n++] = r.w[i];
        if (c < 1 || !find_program(all[0], path, sizeof path) || !splash_has_marker(path)
            || splash_ask(path, all, n, c, limit, &a)) {
            if (again) erase_tty();
            return again ? NO_MATCH : NOT_OURS;
        }
        at = &a.rec[0];
        i = splash_num(at, "rest");
        if (i <= 0 || i > c) break;
        base += i;
        splash_free(&a);
    }

    cur = l.w[l.n - 1];
    want = splash_get(at, "want"); what = splash_get(at, "for");
    from = splash_num(at, "from");
    if (!want || from < 0 || (size_t)from > strlen(cur)) { if (again) erase_tty(); return again ? NO_MATCH : NOT_OURS; }
    typed = cur + from;
    for (i = 0; what && i < a.nrec; i++) {
        const char *name = splash_get(&a.rec[i], "name");
        if (name && !strcmp(name, what)
            && !strcmp(a.rec[i].type, !strcmp(want, "arg") ? "arg" : "opt")) slot = &a.rec[i];
    }
    type = slot ? splash_get(slot, "type") : NULL;
    if (!strcmp(want, "value") && type && (!strcmp(type, "file") || !strcmp(type, "dir"))) {
        if (again) erase_tty();
        return again ? NO_MATCH : NOT_OURS;     /* the shell is better at paths */
    }

    /* A unique whole command with no space yet: go straight on to what follows it. */
    if (!again && !strcmp(want, "cmd") && *typed && !(*right && *right != ' ')) {
        int exact = 0, matches = 0;
        for (i = 0; i < a.nrec; i++) {
            const char *name = splash_get(&a.rec[i], "name");
            if (!strcmp(a.rec[i].type, "cmd") && name && starts(name, typed)) {
                matches++;
                if (!strcmp(name, typed)) exact = 1;
            }
        }
        if (exact && matches == 1) {
            char *longer = malloc(strlen(left) + 2);
            char *args[] = {argv[0], "--again", "--", longer, argv[argc - 1], NULL};
            if (!longer) return NOT_OURS;
            sprintf(longer, "%s ", left);
            splash_free(&a);
            return main(5, args);
        }
    }

    g_path = path; g_words = all; g_nwords = n; g_cur = c; g_limit = limit;
    collect(&a, want, typed, splash_num(at, "noopts"));
    if (nitems == 0) {
        if (again) erase_tty();
        if (slot && !*typed && (!type || !strcmp(type, "number"))) {
            const char *v = splash_get(slot, "value"), *h = splash_get(slot, "help");
            const char *name = v ? v : what;
            int req = !strcmp(want, "value") || splash_is_missing(&a, slot);
            int many = splash_num(slot, "many");
            printf(req ? "<%s>%s%s%s" : "[%s%s]%s%s",
                   name, many ? "..." : "", h ? "  " : "", h ? h : "");
            return HINT;
        }
        return again ? NO_MATCH : NOT_OURS;
    }
    pick = nitems == 1 && *typed && !again ? 0 : choose(&ch);
    if (pick == -1) return CANCEL;
    if (pick == -2) {
        size_t len = strlen(left), floor = l.start[l.n - 1];
        if (ch == 127 || ch == 8) {
            if (len > floor) {
                while (len > floor && ((unsigned char)left[len - 1] & 0xc0) == 0x80) len--;
                if (len > floor) len--;
            }
            fwrite(left, 1, len, stdout);
        } else {
            fwrite(left, 1, len, stdout);
            putchar(ch);
        }
        return RETRY;
    }
    if (items[pick].kind == ITEM_ARG_SHELL) return NOT_OURS;
    if (items[pick].kind == ITEM_ARG_HINT) {
        printf("%s%s%s", items[pick].label,
               items[pick].help ? "  " : "", items[pick].help ? items[pick].help : "");
        return HINT;
    }
    {
        size_t keep = l.start[l.n - 1];
        char *word = malloc((size_t)from + strlen(items[pick].text) + 1);
        if (!word) return CANCEL;
        memcpy(word, cur, (size_t)from);
        strcpy(word + from, items[pick].text);
        fwrite(left, 1, keep, stdout);
        print_quoted(word);
        if (items[pick].space && *right != ' ') putchar(' ');
    }
    return USE;
}
