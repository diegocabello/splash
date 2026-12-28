/* splash: answers the shell's questions about a program's options.
 * See splash.h for use and FORMAT.md for the wire format. */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#include "splash.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_DEPTH 16
#define MAX_GROUPS 32

struct splash_ctx {
    char **words;
    int nwords, cur;            /* cur: the word under the cursor */

    /* Where walk() ended up. */
    const splash_cmd *path[MAX_DEPTH];
    int depth;
    const splash_opt *pending;  /* option still waiting for its value */
    int no_opts;                /* "--" was seen */
    int no_subs;                /* an option ruled out subcommands */
    int rest;                   /* word where another program's line begins */
    int npos;                   /* positional arguments so far */
    const char *seen_groups[MAX_GROUPS];
    int nseen_groups;

    const char *typed;
    char *out;
    size_t len, cap;
};

/* ---- output ---- */

/* Always leave the program: falling through to main could do real work. */
static void die(void) { _exit(1); }

static void put(splash_ctx *c, char ch)
{
    if (c->len == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 4096;
        c->out = realloc(c->out, c->cap);
        if (!c->out) die();
    }
    c->out[c->len++] = ch;
}

static void raw(splash_ctx *c, const char *s) { while (*s) put(c, *s++); }

static void escaped(splash_ctx *c, const char *s)
{
    for (; *s; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch == '\\') raw(c, "\\\\");
        else if (ch == '\t') raw(c, "\\t");
        else if (ch == '\n') raw(c, "\\n");
        else if (ch == '\r') raw(c, "\\r");
        else if (ch < 0x20 || ch == 0x7f) put(c, '?');
        else put(c, (char)ch);
    }
}

static void field(splash_ctx *c, const char *key, const char *val)
{
    if (!val) return;
    put(c, '\t'); raw(c, key); put(c, '='); escaped(c, val);
}

static void number(splash_ctx *c, const char *key, int n)
{
    char buf[16];
    if (!n) return;             /* a missing number means 0 */
    snprintf(buf, sizeof buf, "%d", n);
    field(c, key, buf);
}

static void send_and_exit(splash_ctx *c)
{
    size_t at = 0;
    raw(c, "end\n");
    while (at < c->len) {
        ssize_t n = write(STDOUT_FILENO, c->out + at, c->len - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) die();
        at += (size_t)n;
    }
    _exit(0);
}

static void fail(splash_ctx *c, const char *why)
{
    c->len = 0;
    raw(c, "splash\t1\nerr"); field(c, "text", why); put(c, '\n');
    send_and_exit(c);
}

/* ---- reading the request ---- */

static void unescape(char *s)
{
    char *to = s;
    for (; *s; s++) {
        if (*s == '\\' && s[1]) {
            s++;
            *to++ = *s == 't' ? '\t' : *s == 'n' ? '\n' : *s == 'r' ? '\r' : *s;
        } else {
            *to++ = *s;
        }
    }
    *to = 0;
}

/* version TAB cursor-index TAB word0 TAB word1 ... */
static void read_request(splash_ctx *c, char *req)
{
    int nfields = 1, i;
    char **f, *end;
    long cur;

    for (char *p = req; *p; p++) nfields += *p == '\t';
    f = malloc((size_t)nfields * sizeof *f);
    if (!f) die();
    for (i = 0; i < nfields; i++) {
        f[i] = req;
        req += strcspn(req, "\t");
        if (*req) *req++ = 0;
    }
    if (strcmp(f[0], "1") != 0) fail(c, "unsupported request version");
    if (nfields < 4) fail(c, "request is too short");
    cur = strtol(f[1], &end, 10);
    if (end == f[1] || *end || cur < 1 || cur >= nfields - 2)
        fail(c, "bad cursor index");
    c->words = f + 2;
    c->nwords = nfields - 2;
    c->cur = (int)cur;
    for (i = 0; i < c->nwords; i++) unescape(c->words[i]);
}

/* ---- understanding the line ---- */

static int takes_value(const splash_opt *o)
{
    return o->value || o->choices || o->values || o->type != SPLASH_TEXT;
}

static int same(const char *name, const char *s, size_t n)
{
    return name && strlen(name) == n && memcmp(name, s, n) == 0;
}

/* Is option o, declared at this depth, usable in the current command? */
static int visible(const splash_ctx *c, int level, const splash_opt *o)
{
    return level == c->depth - 1 || (o->flags & SPLASH_INHERIT);
}

static const splash_opt *find_opt(const splash_ctx *c, const char *s, size_t n)
{
    for (int d = c->depth - 1; d >= 0; d--)
        for (const splash_opt *o = c->path[d]->opts; o && o->name; o++)
            if (visible(c, d, o) && (same(o->name, s, n) || same(o->abbr, s, n)))
                return o;
    return NULL;
}

static void mark_group(splash_ctx *c, const char *g)
{
    if (!g) return;
    for (int i = 0; i < c->nseen_groups; i++)
        if (strcmp(c->seen_groups[i], g) == 0) return;
    if (c->nseen_groups < MAX_GROUPS) c->seen_groups[c->nseen_groups++] = g;
}

static int group_seen(const splash_ctx *c, const char *g)
{
    if (!g) return 0;
    for (int i = 0; i < c->nseen_groups; i++)
        if (strcmp(c->seen_groups[i], g) == 0) return 1;
    return 0;
}

static const splash_arg *nth_arg(const splash_ctx *c, const splash_cmd *cmd, int npos)
{
    const splash_arg *a = cmd->args, *last = NULL;
    int k = 0;
    for (; a && a->name; a++) {
        if (group_seen(c, a->group)) continue;
        if (k == npos) return a;
        last = a;
        k++;
    }
    if (last && (last->flags & SPLASH_MANY)) return last;
    return NULL;
}

static void option_word(splash_ctx *c, const char *w,
                        const splash_opt *target, int *seen)
{
    const char *eq = strchr(w, '=');
    const splash_opt *o = find_opt(c, w, eq ? (size_t)(eq - w) : strlen(w));

    if (o) {
        if (o == target) ++*seen;
        mark_group(c, o->group);
        if (o->flags & SPLASH_ENDS_COMMANDS) c->no_subs = 1;
        if (!eq && takes_value(o) && !(o->flags & SPLASH_OPTIONAL_VALUE))
            c->pending = o;
        return;
    }
    if (w[1] == '-') return;
    for (const char *p = w + 1; *p; p++) {      /* -xvf, -ofile */
        char one[3] = {'-', *p, 0};
        o = find_opt(c, one, 2);
        if (!o) return;
        if (o == target) ++*seen;
        mark_group(c, o->group);
        if (o->flags & SPLASH_ENDS_COMMANDS) c->no_subs = 1;
        if (takes_value(o)) {
            if (!p[1] && !(o->flags & SPLASH_OPTIONAL_VALUE)) c->pending = o;
            return;
        }
    }
}

/* Read words 1..stop-1. The word under the cursor is unfinished, so it is
 * never counted. Returns how often target was used. */
static int walk(splash_ctx *c, const splash_cmd *root, int stop,
                const splash_opt *target)
{
    int seen = 0;
    c->path[0] = root;
    c->depth = 1;
    c->pending = NULL;
    c->no_opts = c->no_subs = c->npos = c->rest = c->nseen_groups = 0;

    for (int i = 1; i < stop; i++) {
        const char *w = c->words[i];
        const splash_cmd *sub;
        if (c->pending) { c->pending = NULL; continue; }
        if (i == c->cur) continue;
        if (!c->no_opts && strcmp(w, "--") == 0) {
            c->no_opts = 1;
            continue;
        }
        if (!c->no_opts && w[0] == '-' && w[1]) {
            option_word(c, w, target, &seen);
            continue;
        }
        sub = c->npos == 0 && !c->no_opts && !c->no_subs ? c->path[c->depth - 1]->subs : NULL;
        while (sub && sub->name && strcmp(sub->name, w) != 0) sub++;
        if (sub && sub->name && c->depth < MAX_DEPTH) c->path[c->depth++] = sub;
        else {
            const splash_arg *a = nth_arg(c, c->path[c->depth - 1], c->npos);
            if (a && a->type == SPLASH_COMMAND) {
                c->rest = i;
                return seen;
            }
            c->npos++;
        }
    }
    return seen;
}

/* ---- the answer ---- */

static const char *type_name(splash_type t)
{
    return t == SPLASH_FILE ? "file" : t == SPLASH_DIR ? "dir"
         : t == SPLASH_NUMBER ? "number"
         : t == SPLASH_COMMAND ? "command" : NULL;
}

void splash_value(splash_ctx *c, const char *text, const char *help)
{
    if (!text) return;
    raw(c, "val"); field(c, "text", text); field(c, "help", help); put(c, '\n');
}

const char *splash_typed(const splash_ctx *c) { return c->typed; }

static void answer(splash_ctx *c, const splash_cmd *root)
{
    const char *w = c->words[c->cur], *eq, *want = "opt", *what = NULL;
    const char *const *choices = NULL;
    splash_values_fn values = NULL;
    const splash_opt *vopt = NULL;
    const splash_arg *arg = NULL;
    const splash_cmd *cmd;
    int from = 0, npos, nargs = 0, d;

    walk(c, root, c->cur, NULL);
    cmd = c->path[c->depth - 1];
    npos = c->npos;
    while (cmd->args && cmd->args[nargs].name) nargs++;

    if (c->rest) {
        want = "none";
    } else if (c->pending) {
        vopt = c->pending;
    } else if (!c->no_opts && w[0] == '-') {
        eq = strchr(w, '=');
        if (eq) vopt = find_opt(c, w, (size_t)(eq - w));
        if (vopt && !takes_value(vopt)) vopt = NULL;
        if (vopt) from = (int)(eq + 1 - w);
    } else if (cmd->subs && npos == 0 && !c->no_opts && !c->no_subs) {
        want = "cmd";
    } else if ((arg = nth_arg(c, cmd, npos)) != NULL) {
    } else if (c->no_opts) {
        want = "none";
    }
    if (vopt) {
        want = "value"; what = vopt->name;
        choices = vopt->choices; values = vopt->values;
    } else if (arg) {
        want = "arg"; what = arg->name;
        choices = arg->choices; values = arg->values;
    }

    raw(c, "splash\t1\nat");
    field(c, "want", want);
    field(c, "for", what);
    number(c, "from", from);
    number(c, "noopts", c->no_opts);
    number(c, "rest", c->rest);
    number(c, "live", values != NULL);
    put(c, '\n');
    for (d = 0; d < c->depth; d++) {
        raw(c, "in"); field(c, "name", c->path[d]->name); put(c, '\n');
    }

    for (const splash_cmd *s = c->no_subs ? NULL : cmd->subs; s && s->name; s++) {
        raw(c, "cmd"); field(c, "name", s->name); field(c, "help", s->help);
        put(c, '\n');
    }

    for (d = c->depth - 1; d >= 0; d--) {
        for (const splash_opt *o = c->path[d]->opts; o && o->name; o++) {
            int seen;
            if (!visible(c, d, o)) continue;
            seen = walk(c, root, c->nwords, o);
            walk(c, root, c->cur, NULL);        /* put the position back */
            raw(c, "opt");
            field(c, "name", o->name);
            field(c, "abbr", o->abbr);
            field(c, "help", o->help);
            if (takes_value(o)) field(c, "value", o->value ? o->value : "VALUE");
            field(c, "type", type_name(o->type));
            field(c, "group", o->group);
            field(c, "excludes", o->excludes);
            field(c, "needs", o->needs);
            number(c, "required", !!(o->flags & SPLASH_REQUIRED));
            number(c, "many", !!(o->flags & SPLASH_MANY));
            number(c, "optional", !!(o->flags & SPLASH_OPTIONAL_VALUE));
            number(c, "seen", seen);
            put(c, '\n');
        }
    }

    for (int i = 0, pos = 0; i < nargs; i++) {
        const splash_arg *a = &cmd->args[i];
        int seen = 0;
        if (!group_seen(c, a->group)) {
            if (npos > pos) seen = (a->flags & SPLASH_MANY) ? npos - pos : 1;
            pos++;
        }
        raw(c, "arg");
        field(c, "name", a->name);
        field(c, "help", a->help);
        field(c, "type", type_name(a->type));
        field(c, "group", a->group);
        number(c, "required", !!(a->flags & SPLASH_REQUIRED));
        number(c, "many", !!(a->flags & SPLASH_MANY));
        number(c, "seen", seen);
        put(c, '\n');
    }

    c->typed = w + from;
    while (choices && *choices) splash_value(c, *choices++, NULL);
    if (values) values(c);
}

void splash_answer_if_asked(const splash_cmd *root)
{
    const char *req = getenv("SPLASH_REQUEST");
    splash_ctx c = {0};
    char *copy;

    if (!req) return;
    copy = strdup(req);
    if (!copy) die();
    /* So that commands run by a values function behave normally. */
    unsetenv("SPLASH_REQUEST");
    if (!root) fail(&c, "no options declared");
    if (getuid() != geteuid() || getgid() != getegid())
        fail(&c, "refusing to answer with raised privileges");
    read_request(&c, copy);
    answer(&c, root);
    send_and_exit(&c);
}
