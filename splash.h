/* splash: let a program tell the shell its own options.
 *
 * Copy splash.h and splash.c into your project. Describe your options in a
 * file of their own and end it with SPLASH_PROGRAM(root). You do not need to
 * touch main. See demo_splash.c for an example and FORMAT.md for the wire format.
 *
 * Every array of options, arguments or subcommands ends with an empty {0}.
 */
#ifndef SPLASH_H
#define SPLASH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SPLASH_VERSION 1

/* Flags for splash_opt.flags and splash_arg.flags. */
enum {
    SPLASH_REQUIRED       = 1, /* must be given; in a group, one member must be */
    SPLASH_MANY           = 2, /* may be given more than once */
    SPLASH_INHERIT        = 4, /* option also works in subcommands */
    SPLASH_OPTIONAL_VALUE = 8, /* value only as --name=value, never a new word */
    SPLASH_ENDS_COMMANDS  = 16 /* after this option, subcommands are not valid */
};

/* What a value is. For FILE and DIR the shell lists paths itself. COMMAND is for
 * arguments only: from there on, the line belongs to another program. */
typedef enum {
    SPLASH_TEXT, SPLASH_FILE, SPLASH_DIR, SPLASH_NUMBER, SPLASH_COMMAND
} splash_type;

/* Passed to a values function, for values worked out live. */
typedef struct splash_ctx splash_ctx;
typedef void (*splash_values_fn)(splash_ctx *ctx);

void splash_value(splash_ctx *ctx, const char *text, const char *help);
const char *splash_typed(const splash_ctx *ctx); /* what the user has so far */

typedef struct splash_opt {
    const char *name;           /* "--output" */
    const char *abbr;           /* "-o", or NULL */
    const char *help;           /* one short line */
    const char *value;          /* "FILE" if it takes a value, else NULL */
    splash_type type;
    const char *const *choices; /* SPLASH_CHOICES("gz", "zst"), or NULL */
    splash_values_fn values;    /* live values, or NULL */
    const char *group;          /* at most one option per group may be used */
    const char *excludes;       /* other conflicts: "--quiet --json" */
    const char *needs;          /* only valid once this option is used */
    unsigned flags;
} splash_opt;

typedef struct splash_arg {
    const char *name;           /* "ARCHIVE" */
    const char *help;
    splash_type type;
    const char *const *choices;
    splash_values_fn values;
    const char *group;          /* shared with options: "URL or --id" */
    unsigned flags;
} splash_arg;

typedef struct splash_cmd {
    const char *name;
    const char *help;
    const splash_opt *opts;
    const splash_arg *args;     /* in order; only the last may be MANY */
    const struct splash_cmd *subs;
} splash_cmd;

#define SPLASH_CHOICES(...) ((const char *const[]){__VA_ARGS__, NULL})

/* If the shell is asking, answer and exit. Otherwise return at once.
 * SPLASH_PROGRAM calls this for you. Other languages call it first in main. */
void splash_answer_if_asked(const splash_cmd *root);

/* The marker tells a shell that this file is safe to run for hints. It is laid
 * out as an ELF note, and the same bytes are used on macOS. */
typedef struct splash_marker {
    uint32_t name_size, data_size, type;
    char name[8];
    uint32_t version;
} splash_marker;

#ifdef __APPLE__
#define SPLASH_SECTION "__TEXT,__splash"
#define SPLASH_MARKER_DEF                                                     \
    __attribute__((used, aligned(4), section(SPLASH_SECTION)))                \
    static const splash_marker splash_marker_ =                               \
        {7, 4, 1, "splash", SPLASH_VERSION};
#else
#define SPLASH_SECTION ".note.splash"
/* Emit a genuine SHT_NOTE section so lld and ld always place it in PT_NOTE. */
#define SPLASH_MARKER_DEF                                                     \
    __asm__(                                                                  \
        ".pushsection .note.splash,\"a\",%note\n"                             \
        ".p2align 2\n"                                                        \
        ".long 7, 4, 1\n"                                                     \
        ".asciz \"splash\"\n"                                                 \
        ".byte 0\n"                                                           \
        ".long 1\n"                                                           \
        ".popsection\n"                                                       \
    );
#endif

/* The marker and the code that answers are always created together, so a
 * program can never advertise splash without supporting it. */
#define SPLASH_PROGRAM(root)                                                  \
    SPLASH_MARKER_DEF                                                         \
    __attribute__((constructor)) static void splash_start_(void)              \
    {                                                                         \
        splash_answer_if_asked(&(root));                                      \
    }                                                                         \
    typedef int splash_needs_semicolon_

/* Embed a static splash v2 spec directly in the binary section — no splash.c
 * runtime or constructor needed. The shell reads it directly from the binary. */
#define SPLASH_SPEC(text)                                                     \
    __attribute__((used, aligned(4), section(SPLASH_SECTION)))                \
    static const struct {                                                     \
        uint32_t name_size, data_size, type;                                  \
        char name[8];                                                         \
        uint32_t version;                                                     \
        char spec[sizeof(text)];                                              \
    } splash_spec_ =                                                          \
        {7, 4 + (uint32_t)(sizeof(text) - 1), 1, "splash", 2, text};          \
    typedef int splash_spec_needs_semicolon_

#ifdef __cplusplus
}
#endif
#endif
