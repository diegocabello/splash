#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#include "splash_ask.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

#define MAX_ANSWER (1 << 20)
#define SPEC_CACHE_SIZE 64
#define ANSWER_CACHE_SIZE 64
#define MAX_DEPTH 16
#define MAX_GROUPS 32

typedef struct {
    dev_t dev;
    ino_t ino;
    off_t size;
    time_t mtime_sec;
    long mtime_nsec;
} file_id;

static int stat_id(const char *path, file_id *id)
{
    struct stat st;
    if (stat(path, &st) || !S_ISREG(st.st_mode) || st.st_size < 64
        || (st.st_mode & (S_ISUID | S_ISGID))) return 0;
    id->dev = st.st_dev;
    id->ino = st.st_ino;
    id->size = st.st_size;
#ifdef __APPLE__
    id->mtime_sec = st.st_mtimespec.tv_sec;
    id->mtime_nsec = st.st_mtimespec.tv_nsec;
#else
    id->mtime_sec = st.st_mtim.tv_sec;
    id->mtime_nsec = st.st_mtim.tv_nsec;
#endif
    return 1;
}

static int same_id(const file_id *a, const file_id *b)
{
    return a->dev == b->dev && a->ino == b->ino && a->size == b->size
        && a->mtime_sec == b->mtime_sec && a->mtime_nsec == b->mtime_nsec;
}

static uint64_t ule(const unsigned char *p, int n)
{
    uint64_t v = 0;
    for (int i = 0; i < n; i++) v |= (uint64_t)p[i] << (8 * i);
    return v;
}

static uint64_t ube(const unsigned char *p, int n)
{
    uint64_t v = 0;
    for (int i = 0; i < n; i++) v = (v << 8) | p[i];
    return v;
}

static int pread_full(int fd, void *buf, size_t n, off_t off)
{
    unsigned char *p = buf;
    while (n) {
        ssize_t r = pread(fd, p, n, off);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return 0;
        p += (size_t)r;
        off += r;
        n -= (size_t)r;
    }
    return 1;
}

/* ---- reading the marker or embedded v2 spec directly from the binary ---- */

static int parse_note_at(int fd, uint64_t off, uint64_t limit,
                         int *kind, char **spec, size_t *spec_len)
{
    unsigned char hdr[24];
    uint64_t ns, ds, ty, ver;
    if (limit < 24 || !pread_full(fd, hdr, 24, (off_t)off)) return 0;
    ns = ule(hdr, 4); ds = ule(hdr + 4, 4); ty = ule(hdr + 8, 4); ver = ule(hdr + 20, 4);
    if (ns != 7 || ty != 1 || memcmp(hdr + 12, "splash\0", 8) != 0) return 0;
    if (ver == 1 && ds == 4) {
        *kind = 1;
        return 1;
    }
    if (ver == 2 && ds > 4 && ds - 4 <= MAX_ANSWER && 24 + (ds - 4) <= limit) {
        size_t slen = (size_t)(ds - 4);
        char *buf = malloc(slen + 1);
        if (!buf) return 0;
        if (!pread_full(fd, buf, slen, (off_t)(off + 24))) { free(buf); return 0; }
        buf[slen] = 0;
        *kind = 2;
        if (spec) *spec = buf; else free(buf);
        if (spec_len) *spec_len = slen;
        return 1;
    }
    return 0;
}

static int macho_read_splash(int fd, uint64_t base, uint64_t flen,
                             int *kind, char **spec, size_t *spec_len)
{
    unsigned char hdr[32], *cmds;
    uint64_t ncmds, sizeofcmds, at = 0;
    int found = 0;
    if (flen < 32 || !pread_full(fd, hdr, 32, (off_t)base)) return 0;
    if (ule(hdr, 4) != 0xfeedfacf) return 0;
    ncmds = ule(hdr + 16, 4);
    sizeofcmds = ule(hdr + 20, 4);
    if (sizeofcmds > MAX_ANSWER || 32 + sizeofcmds > flen) return 0;
    cmds = malloc((size_t)sizeofcmds);
    if (!cmds) return 0;
    if (pread_full(fd, cmds, (size_t)sizeofcmds, (off_t)(base + 32))) {
        for (uint64_t i = 0; i < ncmds && !found; i++) {
            uint64_t csize;
            if (at + 8 > sizeofcmds) break;
            csize = ule(cmds + at + 4, 4);
            if (csize < 8 || at + csize > sizeofcmds) break;
            if (ule(cmds + at, 4) == 0x19 && csize >= 72) { /* LC_SEGMENT_64 */
                uint64_t nsects = ule(cmds + at + 64, 4);
                for (uint64_t s = 0; s < nsects && 72 + (s + 1) * 80 <= csize; s++) {
                    const unsigned char *h = cmds + at + 72 + s * 80;
                    if (!memcmp(h, "__splash\0", 9) && !memcmp(h + 16, "__TEXT\0", 7)) {
                        uint64_t ssize = ule(h + 40, 8), soff = ule(h + 48, 4);
                        if (soff <= flen && ssize <= flen - soff)
                            found = parse_note_at(fd, base + soff, ssize, kind, spec, spec_len);
                        break;
                    }
                }
            }
            at += csize;
        }
    }
    free(cmds);
    return found;
}

static int fat_read_splash(int fd, uint64_t flen, int *kind, char **spec, size_t *spec_len)
{
    unsigned char hdr[8], archs[16 * 20];
    uint64_t n;
    int got_spec = 0;
    if (flen < 8 || !pread_full(fd, hdr, 8, 0)) return 0;
    n = ube(hdr + 4, 4);
    if (n < 1 || n > 16 || 8 + n * 20 > flen || !pread_full(fd, archs, (size_t)(n * 20), 8))
        return 0;
    for (uint64_t i = 0; i < n; i++) {
        uint64_t off = ube(archs + i * 20 + 8, 4), sz = ube(archs + i * 20 + 12, 4);
        int k = 0;
        if (off > flen || sz > flen - off
            || !macho_read_splash(fd, off, sz, &k, got_spec ? NULL : spec, got_spec ? NULL : spec_len)) {
            if (got_spec && spec) { free(*spec); *spec = NULL; }
            return 0;
        }
        if (k == 2 && !got_spec) { got_spec = 1; *kind = 2; }
        else if (!got_spec) *kind = k;
    }
    return 1;
}

static int elf_read_splash(int fd, uint64_t flen, int *kind, char **spec, size_t *spec_len)
{
    unsigned char hdr[64];
    uint64_t phoff, phent, phnum, shoff, shent, shnum, shstr;
    if (flen < 64 || !pread_full(fd, hdr, 64, 0) || hdr[4] != 2 || hdr[5] != 1) return 0;
    phoff = ule(hdr + 32, 8); phent = ule(hdr + 54, 2); phnum = ule(hdr + 56, 2);
    if (phent >= 56 && phnum <= 256 && phoff <= flen && phnum * phent <= flen - phoff) {
        unsigned char *ph = malloc((size_t)(phnum * phent));
        if (ph && pread_full(fd, ph, (size_t)(phnum * phent), (off_t)phoff)) {
            for (uint64_t i = 0; i < phnum; i++) {
                const unsigned char *h = ph + i * phent;
                uint64_t off, sz, align, at = 0;
                if (ule(h, 4) != 4) continue; /* PT_NOTE */
                off = ule(h + 8, 8); sz = ule(h + 32, 8);
                align = ule(h + 48, 8) == 8 ? 8 : 4;
                if (off > flen || sz > flen - off || sz > MAX_ANSWER + 4096) continue;
                while (at + 12 <= sz) {
                    unsigned char nh[12];
                    uint64_t ns, ds;
                    if (parse_note_at(fd, off + at, sz - at, kind, spec, spec_len)) {
                        free(ph);
                        return 1;
                    }
                    if (!pread_full(fd, nh, 12, (off_t)(off + at))) break;
                    ns = ule(nh, 4); ds = ule(nh + 4, 4);
                    at += (12 + ns + align - 1) / align * align;
                    at += (ds + align - 1) / align * align;
                }
            }
        }
        free(ph);
    }
    /* Fallback: check .note.splash section header (e.g. Zig/Rust SHT_PROGBITS on ELF). */
    shoff = ule(hdr + 40, 8); shent = ule(hdr + 58, 2);
    shnum = ule(hdr + 60, 2); shstr = ule(hdr + 62, 2);
    if (shent >= 64 && shnum > 0 && shnum <= 4096 && shstr < shnum
        && shoff <= flen && shnum * shent <= flen - shoff) {
        unsigned char *sh = malloc((size_t)(shnum * shent));
        char *strtab = NULL;
        int found = 0;
        if (sh && pread_full(fd, sh, (size_t)(shnum * shent), (off_t)shoff)) {
            const unsigned char *st = sh + shstr * shent;
            uint64_t soff = ule(st + 24, 8), ssz = ule(st + 32, 8);
            if (soff <= flen && ssz <= flen - soff && ssz <= MAX_ANSWER) {
                strtab = malloc((size_t)ssz + 1);
                if (strtab && pread_full(fd, strtab, (size_t)ssz, (off_t)soff)) {
                    strtab[ssz] = 0;
                    for (uint64_t i = 0; i < shnum; i++) {
                        const unsigned char *h = sh + i * shent;
                        uint64_t noff = ule(h, 4), foff = ule(h + 24, 8), fsz = ule(h + 32, 8);
                        if (noff < ssz && !strcmp(strtab + noff, ".note.splash")
                            && foff <= flen && fsz <= flen - foff) {
                            found = parse_note_at(fd, foff, fsz, kind, spec, spec_len);
                            break;
                        }
                    }
                }
            }
        }
        free(strtab);
        free(sh);
        return found;
    }
    return 0;
}

static int read_binary_splash(const char *path, int *kind, char **spec, size_t *spec_len)
{
    struct stat st;
    unsigned char magic[4];
    int fd, found = 0;
    *kind = 0;
    if (spec) *spec = NULL;
    if (spec_len) *spec_len = 0;
    fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return 0;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size >= 64
        && !(st.st_mode & (S_ISUID | S_ISGID)) && pread_full(fd, magic, 4, 0)) {
        uint64_t flen = (uint64_t)st.st_size;
        if (!memcmp(magic, "\177ELF", 4)) found = elf_read_splash(fd, flen, kind, spec, spec_len);
        else if (ube(magic, 4) == 0xcafebabe) found = fat_read_splash(fd, flen, kind, spec, spec_len);
        else found = macho_read_splash(fd, 0, flen, kind, spec, spec_len);
    }
    close(fd);
    return found;
}

/* ---- parsing & evaluating embedded v2 specs ---- */

typedef struct { const char *text, *help; } sval;

typedef struct {
    const char *name, *abbr, *help, *value, *type, *group, *excludes, *needs;
    int required, many, inherit, optional, ends, live;
    sval *vals;
    int nvals;
} sopt;

typedef struct {
    const char *name, *help, *type, *group;
    int required, many, live;
    sval *vals;
    int nvals;
} sarg;

typedef struct scmd {
    const char *name, *help;
    sopt *opts; int nopts;
    sarg *args; int nargs;
    struct scmd **subs; int nsubs;
} scmd;

typedef struct {
    char *buf;
    scmd *root;
} spec_tree;

static void free_cmd(scmd *c)
{
    if (!c) return;
    for (int i = 0; i < c->nopts; i++) free(c->opts[i].vals);
    for (int i = 0; i < c->nargs; i++) free(c->args[i].vals);
    for (int i = 0; i < c->nsubs; i++) free_cmd(c->subs[i]);
    free(c->opts);
    free(c->args);
    free(c->subs);
    free(c);
}

static void free_spec(spec_tree *st)
{
    if (!st) return;
    free_cmd(st->root);
    free(st->buf);
    free(st);
}

static scmd *find_or_add_cmd(scmd **root, char *path)
{
    scmd *cur = NULL;
    for (char *p = path; *p; ) {
        char *sp = strchr(p, ' ');
        if (sp) *sp = 0;
        if (!cur) {
            if (!*root) {
                *root = calloc(1, sizeof **root);
                if (!*root) return NULL;
                (*root)->name = p;
            }
            cur = *root;
        } else {
            scmd *found = NULL;
            for (int i = 0; i < cur->nsubs; i++)
                if (!strcmp(cur->subs[i]->name, p)) { found = cur->subs[i]; break; }
            if (!found) {
                scmd **ns = realloc(cur->subs, (size_t)(cur->nsubs + 1) * sizeof *ns);
                if (!ns) return NULL;
                cur->subs = ns;
                found = calloc(1, sizeof *found);
                if (!found) return NULL;
                found->name = p;
                cur->subs[cur->nsubs++] = found;
            }
            cur = found;
        }
        if (!sp) break;
        p = sp + 1;
        while (*p == ' ') p++;
    }
    return cur;
}

static int next_kv(char **more, char **k, char **v)
{
    while (*more) {
        char *f = *more, *eq;
        *more = strchr(f, '\t');
        if (*more) *(*more)++ = 0;
        if (!(eq = strchr(f, '='))) continue;
        *eq++ = 0;
        splash_unescape(eq);
        *k = f;
        *v = eq;
        return 1;
    }
    return 0;
}

static spec_tree *parse_spec(char *buf, size_t len)
{
    spec_tree *st;
    scmd *cur = NULL;
    int last_kind = 0; /* 1=opt, 2=arg */
    int last_idx = -1, started = 0, ended = 0;
    char *line = buf, *next;

    if (!buf || memchr(buf, 0, len)) { free(buf); return NULL; }
    buf[len] = 0;
    st = calloc(1, sizeof *st);
    if (!st) { free(buf); return NULL; }
    st->buf = buf;

    for (; *line; line = next) {
        char *nl = strchr(line, '\n');
        char *more, *k, *v;
        if (nl) { *nl = 0; next = nl + 1; } else next = line + strlen(line);
        if (!*line || *line == '#') continue;
        if (!started) {
            if (strcmp(line, "splash\t2")) { free_spec(st); return NULL; }
            started = 1;
            continue;
        }
        if (!strcmp(line, "end")) { ended = 1; break; }
        more = strchr(line, '\t');
        if (more) *more++ = 0;
        if (!strcmp(line, "cmd")) {
            char *name = NULL, *help = NULL;
            while (next_kv(&more, &k, &v)) {
                if (!strcmp(k, "name")) name = v;
                else if (!strcmp(k, "help")) help = v;
            }
            if (!name || !(cur = find_or_add_cmd(&st->root, name))) { free_spec(st); return NULL; }
            if (help) cur->help = help;
            last_kind = 0;
        } else if (!strcmp(line, "opt") && cur) {
            sopt *no = realloc(cur->opts, (size_t)(cur->nopts + 1) * sizeof *no), *o;
            if (!no) { free_spec(st); return NULL; }
            cur->opts = no;
            o = &cur->opts[cur->nopts++];
            memset(o, 0, sizeof *o);
            while (next_kv(&more, &k, &v)) {
                if (!strcmp(k, "name")) o->name = v;
                else if (!strcmp(k, "abbr")) o->abbr = v;
                else if (!strcmp(k, "help")) o->help = v;
                else if (!strcmp(k, "value")) o->value = v;
                else if (!strcmp(k, "type")) o->type = v;
                else if (!strcmp(k, "group")) o->group = v;
                else if (!strcmp(k, "excludes")) o->excludes = v;
                else if (!strcmp(k, "needs")) o->needs = v;
                else if (!strcmp(k, "required")) o->required = atoi(v);
                else if (!strcmp(k, "many")) o->many = atoi(v);
                else if (!strcmp(k, "inherit")) o->inherit = atoi(v);
                else if (!strcmp(k, "optional")) o->optional = atoi(v);
                else if (!strcmp(k, "ends")) o->ends = atoi(v);
                else if (!strcmp(k, "live")) o->live = atoi(v);
            }
            last_kind = 1; last_idx = cur->nopts - 1;
        } else if (!strcmp(line, "arg") && cur) {
            sarg *na = realloc(cur->args, (size_t)(cur->nargs + 1) * sizeof *na), *a;
            if (!na) { free_spec(st); return NULL; }
            cur->args = na;
            a = &cur->args[cur->nargs++];
            memset(a, 0, sizeof *a);
            while (next_kv(&more, &k, &v)) {
                if (!strcmp(k, "name")) a->name = v;
                else if (!strcmp(k, "help")) a->help = v;
                else if (!strcmp(k, "type")) a->type = v;
                else if (!strcmp(k, "group")) a->group = v;
                else if (!strcmp(k, "required")) a->required = atoi(v);
                else if (!strcmp(k, "many")) a->many = atoi(v);
                else if (!strcmp(k, "live")) a->live = atoi(v);
            }
            last_kind = 2; last_idx = cur->nargs - 1;
        } else if (!strcmp(line, "val") && cur && last_kind) {
            sval sv = {0};
            while (next_kv(&more, &k, &v)) {
                if (!strcmp(k, "text")) sv.text = v;
                else if (!strcmp(k, "help")) sv.help = v;
            }
            if (sv.text) {
                sval **vp = last_kind == 1 ? &cur->opts[last_idx].vals : &cur->args[last_idx].vals;
                int *np = last_kind == 1 ? &cur->opts[last_idx].nvals : &cur->args[last_idx].nvals;
                sval *nv = realloc(*vp, (size_t)(*np + 1) * sizeof *nv);
                if (!nv) { free_spec(st); return NULL; }
                *vp = nv;
                (*vp)[(*np)++] = sv;
            }
        }
    }
    if (!ended || !st->root) { free_spec(st); return NULL; }
    return st;
}

typedef struct {
    char **words;
    int nwords, cur;
    const scmd *path[MAX_DEPTH];
    int depth;
    const sopt *pending;
    int no_opts, no_subs, rest, npos;
    const char *seen_groups[MAX_GROUPS];
    int nseen_groups;
    char *out;
    size_t len, cap;
} eval_ctx;

static int ec_put(eval_ctx *c, char ch)
{
    if (c->len + 1 >= c->cap) {
        size_t nc = c->cap ? c->cap * 2 : 4096;
        char *p = realloc(c->out, nc);
        if (!p) return 0;
        c->out = p; c->cap = nc;
    }
    c->out[c->len++] = ch;
    return 1;
}

static void ec_raw(eval_ctx *c, const char *s) { while (*s) ec_put(c, *s++); }

static void ec_field(eval_ctx *c, const char *key, const char *val)
{
    if (!val) return;
    ec_put(c, '\t'); ec_raw(c, key); ec_put(c, '=');
    for (; *val; val++) {
        unsigned char ch = (unsigned char)*val;
        if (ch == '\\') ec_raw(c, "\\\\");
        else if (ch == '\t') ec_raw(c, "\\t");
        else if (ch == '\n') ec_raw(c, "\\n");
        else if (ch == '\r') ec_raw(c, "\\r");
        else if (ch < 0x20 || ch == 0x7f) ec_put(c, '?');
        else ec_put(c, (char)ch);
    }
}

static void ec_num(eval_ctx *c, const char *key, int n)
{
    char buf[16];
    if (!n) return;
    snprintf(buf, sizeof buf, "%d", n);
    ec_field(c, key, buf);
}

static int sopt_takes_value(const sopt *o)
{
    return o->value || o->nvals > 0 || o->live || (o->type && strcmp(o->type, "text"));
}

static int same_str(const char *name, const char *s, size_t n)
{
    return name && strlen(name) == n && !memcmp(name, s, n);
}

static int sopt_visible(const eval_ctx *c, int lvl, const sopt *o)
{
    return lvl == c->depth - 1 || o->inherit;
}

static const sopt *ec_find_opt(const eval_ctx *c, const char *s, size_t n)
{
    for (int d = c->depth - 1; d >= 0; d--)
        for (int i = 0; i < c->path[d]->nopts; i++) {
            const sopt *o = &c->path[d]->opts[i];
            if (sopt_visible(c, d, o) && (same_str(o->name, s, n) || same_str(o->abbr, s, n)))
                return o;
        }
    return NULL;
}

static void ec_mark_group(eval_ctx *c, const char *g)
{
    if (!g) return;
    for (int i = 0; i < c->nseen_groups; i++)
        if (!strcmp(c->seen_groups[i], g)) return;
    if (c->nseen_groups < MAX_GROUPS) c->seen_groups[c->nseen_groups++] = g;
}

static int ec_group_seen(const eval_ctx *c, const char *g)
{
    if (!g) return 0;
    for (int i = 0; i < c->nseen_groups; i++)
        if (!strcmp(c->seen_groups[i], g)) return 1;
    return 0;
}

static const sarg *ec_nth_arg(const eval_ctx *c, const scmd *cmd, int npos)
{
    const sarg *last = NULL;
    int k = 0;
    for (int i = 0; i < cmd->nargs; i++) {
        const sarg *a = &cmd->args[i];
        if (ec_group_seen(c, a->group)) continue;
        if (k == npos) return a;
        last = a;
        k++;
    }
    return last && last->many ? last : NULL;
}

static void ec_opt_word(eval_ctx *c, const char *w, const sopt *target, int *seen)
{
    const char *eq = strchr(w, '=');
    const sopt *o = ec_find_opt(c, w, eq ? (size_t)(eq - w) : strlen(w));
    if (o) {
        if (o == target) ++*seen;
        ec_mark_group(c, o->group);
        if (o->ends) c->no_subs = 1;
        if (!eq && sopt_takes_value(o) && !o->optional) c->pending = o;
        return;
    }
    if (w[1] == '-') return;
    for (const char *p = w + 1; *p; p++) {
        char one[3] = {'-', *p, 0};
        if (!(o = ec_find_opt(c, one, 2))) return;
        if (o == target) ++*seen;
        ec_mark_group(c, o->group);
        if (o->ends) c->no_subs = 1;
        if (sopt_takes_value(o)) {
            if (!p[1] && !o->optional) c->pending = o;
            return;
        }
    }
}

static int ec_walk(eval_ctx *c, const scmd *root, int stop, const sopt *target)
{
    int seen = 0;
    c->path[0] = root;
    c->depth = 1;
    c->pending = NULL;
    c->no_opts = c->no_subs = c->npos = c->rest = c->nseen_groups = 0;
    for (int i = 1; i < stop; i++) {
        const char *w = c->words[i];
        const scmd *sub = NULL;
        if (c->pending) { c->pending = NULL; continue; }
        if (i == c->cur) continue;
        if (!c->no_opts && !strcmp(w, "--")) { c->no_opts = 1; continue; }
        if (!c->no_opts && w[0] == '-' && w[1]) { ec_opt_word(c, w, target, &seen); continue; }
        if (c->npos == 0 && !c->no_opts && !c->no_subs) {
            const scmd *cur = c->path[c->depth - 1];
            for (int j = 0; j < cur->nsubs; j++)
                if (!strcmp(cur->subs[j]->name, w)) { sub = cur->subs[j]; break; }
        }
        if (sub && c->depth < MAX_DEPTH) c->path[c->depth++] = sub;
        else {
            const sarg *a = ec_nth_arg(c, c->path[c->depth - 1], c->npos);
            if (a && a->type && !strcmp(a->type, "command")) { c->rest = i; return seen; }
            c->npos++;
        }
    }
    return seen;
}

static int parse(splash_answer *a, size_t len);

/* Returns 0 on success, 1 if live exec is required, -1 on error. */
static int eval_spec(const spec_tree *st, char **words, int nwords, int cur, splash_answer *out)
{
    eval_ctx c = {0};
    const char *w = words[cur], *eq, *want = "opt", *what = NULL;
    const sopt *vopt = NULL;
    const sarg *arg = NULL;
    const scmd *cmd;
    const sval *vals = NULL;
    int nvals = 0, from = 0, npos;

    c.words = words; c.nwords = nwords; c.cur = cur;
    ec_walk(&c, st->root, cur, NULL);
    cmd = c.path[c.depth - 1];
    npos = c.npos;

    if (c.rest) {
        want = "none";
    } else if (c.pending) {
        vopt = c.pending;
    } else if (!c.no_opts && w[0] == '-') {
        eq = strchr(w, '=');
        if (eq) vopt = ec_find_opt(&c, w, (size_t)(eq - w));
        if (vopt && !sopt_takes_value(vopt)) vopt = NULL;
        if (vopt) from = (int)(eq + 1 - w);
    } else if (cmd->nsubs > 0 && npos == 0 && !c.no_opts && !c.no_subs) {
        want = "cmd";
    } else if ((arg = ec_nth_arg(&c, cmd, npos)) != NULL) {
    } else if (c.no_opts) {
        want = "none";
    }

    if (vopt) {
        if (vopt->live) return 1;
        want = "value"; what = vopt->name; vals = vopt->vals; nvals = vopt->nvals;
    } else if (arg) {
        if (arg->live) return 1;
        want = "arg"; what = arg->name; vals = arg->vals; nvals = arg->nvals;
    }

    ec_raw(&c, "splash\t1\nat");
    ec_field(&c, "want", want);
    ec_field(&c, "for", what);
    ec_num(&c, "from", from);
    ec_num(&c, "noopts", c.no_opts);
    ec_num(&c, "rest", c.rest);
    ec_put(&c, '\n');

    for (int d = 0; d < c.depth; d++) {
        ec_raw(&c, "in"); ec_field(&c, "name", c.path[d]->name); ec_put(&c, '\n');
    }
    if (!c.no_subs) {
        for (int i = 0; i < cmd->nsubs; i++) {
            ec_raw(&c, "cmd");
            ec_field(&c, "name", cmd->subs[i]->name);
            ec_field(&c, "help", cmd->subs[i]->help);
            ec_put(&c, '\n');
        }
    }
    for (int d = c.depth - 1; d >= 0; d--) {
        for (int i = 0; i < c.path[d]->nopts; i++) {
            const sopt *o = &c.path[d]->opts[i];
            int seen;
            if (!sopt_visible(&c, d, o)) continue;
            seen = ec_walk(&c, st->root, nwords, o);
            ec_walk(&c, st->root, cur, NULL);
            ec_raw(&c, "opt");
            ec_field(&c, "name", o->name);
            ec_field(&c, "abbr", o->abbr);
            ec_field(&c, "help", o->help);
            if (sopt_takes_value(o)) ec_field(&c, "value", o->value ? o->value : "VALUE");
            ec_field(&c, "type", o->type);
            ec_field(&c, "group", o->group);
            ec_field(&c, "excludes", o->excludes);
            ec_field(&c, "needs", o->needs);
            ec_num(&c, "required", o->required);
            ec_num(&c, "many", o->many);
            ec_num(&c, "optional", o->optional);
            ec_num(&c, "seen", seen);
            ec_put(&c, '\n');
        }
    }
    for (int i = 0, pos = 0; i < cmd->nargs; i++) {
        const sarg *a = &cmd->args[i];
        int seen = 0;
        if (!ec_group_seen(&c, a->group)) {
            if (npos > pos) seen = a->many ? npos - pos : 1;
            pos++;
        }
        ec_raw(&c, "arg");
        ec_field(&c, "name", a->name);
        ec_field(&c, "help", a->help);
        ec_field(&c, "type", a->type);
        ec_field(&c, "group", a->group);
        ec_num(&c, "required", a->required);
        ec_num(&c, "many", a->many);
        ec_num(&c, "seen", seen);
        ec_put(&c, '\n');
    }
    for (int i = 0; i < nvals; i++) {
        ec_raw(&c, "val");
        ec_field(&c, "text", vals[i].text);
        ec_field(&c, "help", vals[i].help);
        ec_put(&c, '\n');
    }
    ec_raw(&c, "end\n");
    if (!c.out) return -1;
    out->text = c.out;
    if (parse(out, c.len) || out->nrec == 0 || strcmp(out->rec[0].type, "at")) {
        splash_free(out);
        return -1;
    }
    return 0;
}

/* ---- in-RAM spec cache (validated by stat_id; zero disk cache) ---- */

typedef struct {
    char *path;
    file_id id;
    int kind;       /* 0=none, 1=v1 marker, 2=v2 embedded spec */
    spec_tree *spec;
} spec_entry;

static spec_entry scache[SPEC_CACHE_SIZE];
static int scache_next;

static spec_entry *load_binary(const char *path)
{
    file_id id;
    int kind = 0;
    char *raw = NULL;
    size_t raw_len = 0;
    spec_tree *st = NULL;
    spec_entry *e;

    if (!stat_id(path, &id)) return NULL;
    for (int i = 0; i < SPEC_CACHE_SIZE; i++)
        if (scache[i].path && !strcmp(scache[i].path, path) && same_id(&scache[i].id, &id))
            return &scache[i];

    if (read_binary_splash(path, &kind, &raw, &raw_len) && kind == 2) {
        st = parse_spec(raw, raw_len);
        if (!st) kind = 0;
    } else {
        free(raw);
    }

    e = &scache[scache_next];
    free(e->path);
    free_spec(e->spec);
    e->path = strdup(path);
    e->id = id;
    e->kind = kind;
    e->spec = st;
    scache_next = (scache_next + 1) % SPEC_CACHE_SIZE;
    return e;
}

int splash_has_marker(const char *path)
{
    spec_entry *e = load_binary(path);
    return e && e->kind > 0;
}

/* ---- asking (v1 / live fallback via SPLASH_REQUEST) ---- */

static char *build_request(char **words, int n, int cur)
{
    size_t len = 64;
    char *req, *p;
    for (int i = 0; i < n; i++) len += 2 * strlen(words[i]) + 1;
    p = req = malloc(len);
    if (!req) return NULL;
    p += sprintf(p, "SPLASH_REQUEST=1\t%d", cur);
    for (int i = 0; i < n; i++) {
        *p++ = '\t';
        for (const char *s = words[i]; *s; s++) {
            const char *e = strchr("\\\\\tt\nn\rr", *s);
            if (*s == '\\' || *s == '\t' || *s == '\n' || *s == '\r') {
                *p++ = '\\'; *p++ = e[1];
            } else *p++ = *s;
        }
    }
    *p = 0;
    return req;
}

static long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static pid_t spawn_target(const char *path, char *req, int out[2])
{
#ifdef POSIX_SPAWN_SETSID
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    pid_t pid = -1;
    size_t nenv = 0, k = 0;
    char **envp;
    char *argv[] = {(char *)path, NULL};
    int rc;

    while (environ && environ[nenv]) nenv++;
    envp = malloc((nenv + 2) * sizeof *envp);
    if (!envp) return -1;
    for (size_t i = 0; i < nenv; i++)
        if (strncmp(environ[i], "SPLASH_REQUEST=", 15) != 0) envp[k++] = environ[i];
    envp[k++] = req;
    envp[k] = NULL;

    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDWR, 0);
    posix_spawn_file_actions_adddup2(&fa, out[1], 1);
    posix_spawn_file_actions_adddup2(&fa, 0, 2);
    posix_spawn_file_actions_addclose(&fa, out[0]);
    posix_spawn_file_actions_addclose(&fa, out[1]);

    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);

    rc = posix_spawn(&pid, path, &fa, &attr, argv, envp);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    free(envp);
    return rc == 0 ? pid : -1;
#else
    pid_t pid = fork();
    if (pid == 0) {
        int nul = open("/dev/null", O_RDWR);
        if (nul < 0) _exit(127);
        setsid();       /* no terminal to scribble on, and easy to kill */
        dup2(nul, 0); dup2(out[1], 1); dup2(nul, 2);
        close(out[0]); close(out[1]);
        if (nul > 2) close(nul);
        putenv(req);
        execl(path, path, (char *)NULL);
        _exit(127);
    }
    return pid;
#endif
}

static char *run(const char *path, char *req, int limit_ms, size_t *len)
{
    int out[2];
    pid_t pid;
    long deadline = now_ms() + limit_ms;
    char *buf = malloc(MAX_ANSWER + 1);
    int ok = 0;

    *len = 0;
    if (!buf || pipe(out)) { free(buf); return NULL; }
    pid = spawn_target(path, req, out);
    close(out[1]);
    while (pid > 0) {
        struct pollfd p = {out[0], POLLIN, 0};
        long left = deadline - now_ms();
        ssize_t n;
        if (left <= 0) break;
        if (poll(&p, 1, (int)left) <= 0) { if (errno == EINTR) continue; break; }
        n = read(out[0], buf + *len, MAX_ANSWER + 1 - *len);
        if (n < 0) { if (errno == EINTR) continue; break; }
        if (n == 0) { ok = 1; break; }
        *len += (size_t)n;
        if (*len > MAX_ANSWER) break;
    }
    close(out[0]);
    if (pid > 0) {
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    }
    if (!ok) { free(buf); return NULL; }
    return buf;
}

/* Undo escapes in place. Returns 0 if the text holds control characters,
 * which could otherwise send commands to the terminal. */
int splash_unescape(char *s)
{
    char *to = s;
    int ok = 1;
    for (; *s; s++) {
        unsigned char ch;
        if (*s == '\\' && s[1]) {
            s++;
            *to = *s == 't' ? '\t' : *s == 'n' ? '\n' : *s == 'r' ? '\r' : *s;
        } else *to = *s;
        ch = (unsigned char)*to++;
        if (ch < 0x20 || ch == 0x7f
            || (ch == 0xc2 && (unsigned char)s[1] >= 0x80 && (unsigned char)s[1] < 0xa0))
            ok = 0;
    }
    *to = 0;
    return ok;
}

static int parse(splash_answer *a, size_t len)
{
    char *line = a->text, *next;
    int lines = 0, first = 1;
    if (memchr(a->text, 0, len)) return -1;
    a->text[len] = 0;
    for (char *p = a->text; *p; p++) lines += *p == '\n';
    a->rec = calloc((size_t)lines + 1, sizeof *a->rec);
    if (!a->rec) return -1;
    for (; (next = strchr(line, '\n')); line = next) {
        splash_record *r = &a->rec[a->nrec];
        char *f, *more;
        *next++ = 0;
        if (first) {
            if (strcmp(line, "splash\t1")) return -1;
            first = 0;
            continue;
        }
        if (!strcmp(line, "end")) return *next ? -1 : 0;
        more = strchr(line, '\t');
        if (more) *more++ = 0;
        r->type = line;
        while ((f = more)) {
            char *eq;
            more = strchr(f, '\t');
            if (more) *more++ = 0;
            eq = strchr(f, '=');
            if (!eq || r->nfields == SPLASH_MAX_FIELDS) continue;
            *eq++ = 0;
            if (!splash_unescape(eq)) {
                if (!strcmp(f, "help")) continue;       /* do without the help */
                r->type = "bad";
            }
            r->key[r->nfields] = f;
            r->val[r->nfields++] = eq;
        }
        a->nrec++;
    }
    return -1;      /* no "end": the answer was cut short */
}

static struct {
    char *path, *req, *raw;
    size_t len;
    file_id id;
} acache[ANSWER_CACHE_SIZE];
static int acache_next;

int splash_ask(const char *path, char **words, int nwords, int cur,
               int limit_ms, splash_answer *a)
{
    spec_entry *e;
    size_t len = 0;
    char *req, *raw = NULL;
    memset(a, 0, sizeof *a);
    if (cur < 1 || cur >= nwords) return -1;

    /* Fast path: evaluate embedded v2 spec directly from the binary without exec. */
    e = load_binary(path);
    if (!e || e->kind == 0) return -1;
    if (e->kind == 2 && e->spec) {
        int rc = eval_spec(e->spec, words, nwords, cur, a);
        if (rc <= 0) return rc;
        /* rc == 1: cursor is on a live=1 option/arg, fall through to exec. */
    }

    if (!(req = build_request(words, nwords, cur))) return -1;
    for (int i = 0; i < ANSWER_CACHE_SIZE; i++) {
        if (acache[i].path && !strcmp(acache[i].path, path)
            && same_id(&acache[i].id, &e->id) && !strcmp(acache[i].req, req)) {
            a->text = malloc(acache[i].len + 1);
            if (a->text) {
                memcpy(a->text, acache[i].raw, acache[i].len + 1);
                if (!parse(a, acache[i].len) && a->nrec > 0 && !strcmp(a->rec[0].type, "at")) {
                    free(req);
                    return 0;
                }
                splash_free(a);
            }
            break;
        }
    }
    a->text = run(path, req, limit_ms, &len);
    if (a->text && len <= MAX_ANSWER) {
        raw = malloc(len + 1);
        if (raw) { memcpy(raw, a->text, len); raw[len] = 0; }
    }
    if (!a->text || parse(a, len) || a->nrec == 0 || strcmp(a->rec[0].type, "at")) {
        free(raw);
        free(req);
        splash_free(a);
        return -1;
    }
    if (raw && !splash_num(&a->rec[0], "live")) {
        free(acache[acache_next].path);
        free(acache[acache_next].req);
        free(acache[acache_next].raw);
        acache[acache_next].path = strdup(path);
        acache[acache_next].req = req;
        acache[acache_next].raw = raw;
        acache[acache_next].len = len;
        acache[acache_next].id = e->id;
        acache_next = (acache_next + 1) % ANSWER_CACHE_SIZE;
    } else {
        free(raw);
        free(req);
    }
    return 0;
}

void splash_free(splash_answer *a)
{
    free(a->rec); free(a->text);
    memset(a, 0, sizeof *a);
}

/* ---- working out what is valid ---- */

const char *splash_get(const splash_record *r, const char *key)
{
    for (int i = 0; i < r->nfields; i++)
        if (!strcmp(r->key[i], key)) return r->val[i];
    return NULL;
}

int splash_num(const splash_record *r, const char *key)
{
    const char *v = splash_get(r, key);
    return v ? atoi(v) : 0;
}

static int listed(const char *list, const char *name)
{
    size_t n = name ? strlen(name) : 0;
    while (list && n && *list) {
        size_t w = strcspn(list, " ");
        if (w == n && !memcmp(list, name, n)) return 1;
        list += w + (list[w] == ' ');
    }
    return 0;
}

static int names(const char *list, const splash_record *r)
{
    return listed(list, splash_get(r, "name")) || listed(list, splash_get(r, "abbr"));
}

static int same_group(const splash_record *a, const splash_record *b)
{
    const char *x = splash_get(a, "group"), *y = splash_get(b, "group");
    return x && y && !strcmp(x, y);
}

int splash_is_valid(const splash_answer *a, const splash_record *r)
{
    const char *needs = splash_get(r, "needs");
    int met = !needs;
    if (!strcmp(r->type, "bad")) return 0;
    if (splash_num(r, "seen") && !splash_num(r, "many")) return 0;
    for (int i = 0; i < a->nrec; i++) {
        const splash_record *o = &a->rec[i];
        if (o == r || !strcmp(o->type, "bad") || !splash_num(o, "seen")) continue;
        if (same_group(o, r) || names(splash_get(o, "excludes"), r)
            || names(splash_get(r, "excludes"), o)) return 0;
        if (names(needs, o)) met = 1;
    }
    return met;
}

int splash_is_missing(const splash_answer *a, const splash_record *r)
{
    if (!strcmp(r->type, "bad") || !splash_num(r, "required") || splash_num(r, "seen")) return 0;
    for (int i = 0; i < a->nrec; i++)
        if (strcmp(a->rec[i].type, "bad") && splash_num(&a->rec[i], "seen")
            && same_group(&a->rec[i], r)) return 0;
    return 1;
}
