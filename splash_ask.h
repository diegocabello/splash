/* The shell side of splash, shared by every integration: check that a program
 * supports splash, ask it, and work out which options are still valid. */
#ifndef SPLASH_ASK_H
#define SPLASH_ASK_H

#define SPLASH_MAX_FIELDS 20

typedef struct {
    const char *type;                       /* "opt", "cmd", ... */
    const char *key[SPLASH_MAX_FIELDS], *val[SPLASH_MAX_FIELDS];
    int nfields;
} splash_record;

typedef struct {
    splash_record *rec;
    int nrec;
    char *text;
} splash_answer;

/* Does this file carry the marker? Never runs it. */
int splash_has_marker(const char *path);

/* Ask a program. words[cur] must be cut off at the cursor. Returns 0 if a
 * complete answer arrived within the time limit. */
int splash_ask(const char *path, char **words, int nwords, int cur,
               int limit_ms, splash_answer *out);
void splash_free(splash_answer *a);

const char *splash_get(const splash_record *r, const char *key); /* or NULL */
int splash_num(const splash_record *r, const char *key);         /* or 0 */

/* May this option or argument still be used on the line? */
int splash_is_valid(const splash_answer *a, const splash_record *r);
/* Must it still be given? */
int splash_is_missing(const splash_answer *a, const splash_record *r);

/* Undo \\, \t, \n, \r escapes in place. Returns 0 if control characters appear. */
int splash_unescape(char *s);

#endif
