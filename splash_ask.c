#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#include "splash_ask.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_ANSWER (1 << 20)

/* ---- the marker ---- */

typedef struct { const unsigned char *p; uint64_t len; } bytes;

/* A range inside b, or an empty one if it does not fit. */
static bytes part(bytes b, uint64_t at, uint64_t len)
{
    bytes none = {NULL, 0};
    if (at > b.len || len > b.len - at) return none;
    b.p += at; b.len = len;
    return b;
}

static uint64_t num(bytes b, uint64_t at, int size, int big)
{
    uint64_t v = 0;
    b = part(b, at, (uint64_t)size);
    if (!b.p) return 0;
    for (int i = 0; i < size; i++)
        v |= (uint64_t)b.p[big ? size - 1 - i : i] << (8 * i);
    return v;
}

static int is_note(bytes b, uint64_t at)
{
    bytes name = part(b, at + 12, 8);
    return num(b, at, 4, 0) == 7 && num(b, at + 4, 4, 0) == 4
        && num(b, at + 8, 4, 0) == 1 && name.p && !memcmp(name.p, "splash\0", 8)
        && num(b, at + 20, 4, 0) == 1;
}

static int elf_marker(bytes f)
{
    uint64_t table = num(f, 32, 8, 0), size = num(f, 54, 2, 0), n = num(f, 56, 2, 0);
    if (!f.p || f.len < 64 || f.p[4] != 2 || f.p[5] != 1 || size < 56) return 0;
    for (uint64_t i = 0; i < n; i++) {
        bytes h = part(f, table + i * size, 56), notes;
        uint64_t at = 0, align;
        if (!h.p || num(h, 0, 4, 0) != 4) continue;             /* PT_NOTE */
        notes = part(f, num(h, 8, 8, 0), num(h, 32, 8, 0));
        align = num(h, 48, 8, 0) == 8 ? 8 : 4;
        while (at + 12 <= notes.len) {
            uint64_t ns = num(notes, at, 4, 0), ds = num(notes, at + 4, 4, 0);
            if (is_note(notes, at)) return 1;
            at += (12 + ns + align - 1) / align * align;
            at += (ds + align - 1) / align * align;
        }
    }
    return 0;
}

static int macho_marker(bytes f)
{
    uint64_t at = 32, ncmds = num(f, 16, 4, 0);
    if (num(f, 0, 4, 0) != 0xfeedfacf) return 0;
    for (uint64_t i = 0; i < ncmds; i++) {
        uint64_t size = num(f, at + 4, 4, 0);
        bytes c = part(f, at, size);
        if (!c.p || size < 8) return 0;
        if (num(c, 0, 4, 0) == 0x19)                            /* LC_SEGMENT_64 */
            for (uint64_t s = 0, n = num(c, 64, 4, 0); s < n; s++) {
                bytes h = part(c, 72 + s * 80, 80);
                if (!h.p) break;
                if (!memcmp(h.p, "__splash\0", 9) && !memcmp(h.p + 16, "__TEXT\0", 7))
                    return is_note(f, num(h, 48, 4, 0));
            }
        at += size;
    }
    return 0;
}

static int fat_marker(bytes f)      /* every architecture must have it */
{
    uint64_t n = num(f, 4, 4, 1);
    if (n < 1 || n > 16) return 0;
    for (uint64_t i = 0; i < n; i++)
        if (!macho_marker(part(f, num(f, 8 + i * 20 + 8, 4, 1),
                               num(f, 8 + i * 20 + 12, 4, 1)))) return 0;
    return 1;
}

int splash_has_marker(const char *path)
{
    struct stat st;
    int found = 0, fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return 0;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size >= 64
        && !(st.st_mode & (S_ISUID | S_ISGID))) {
        void *m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (m != MAP_FAILED) {
            bytes f = {m, (uint64_t)st.st_size};
            if (!memcmp(f.p, "\177ELF", 4)) found = elf_marker(f);
            else if (num(f, 0, 4, 1) == 0xcafebabe) found = fat_marker(f);
            else found = macho_marker(f);
            munmap(m, (size_t)st.st_size);
        }
    }
    close(fd);
    return found;
}

/* ---- asking ---- */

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

static char *run(const char *path, char *req, int limit_ms, size_t *len)
{
    int out[2];
    pid_t pid;
    long deadline = now_ms() + limit_ms;
    char *buf = malloc(MAX_ANSWER + 1);
    int ok = 0;

    *len = 0;
    if (!buf || pipe(out)) { free(buf); return NULL; }
    pid = fork();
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
static int clean(char *s)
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
            if (!clean(eq)) {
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

int splash_ask(const char *path, char **words, int nwords, int cur,
               int limit_ms, splash_answer *a)
{
    size_t len;
    char *req;
    memset(a, 0, sizeof *a);
    if (cur < 1 || cur >= nwords || !(req = build_request(words, nwords, cur))) return -1;
    a->text = run(path, req, limit_ms, &len);
    free(req);
    if (!a->text || parse(a, len) || a->nrec == 0 || strcmp(a->rec[0].type, "at")) {
        splash_free(a);
        return -1;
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
