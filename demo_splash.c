/* The options of "pail", a pretend archiver. This file is all a developer adds. */
#include "splash.h"

#include <stdio.h>
#include <unistd.h>

/* Live values: offer up to as many jobs as this machine has cores. */
static void job_counts(splash_ctx *ctx)
{
    long cores = sysconf(_SC_NPROCESSORS_ONLN);
    char n[24];
    for (long i = 1; i <= cores && i <= 64; i *= 2) {
        snprintf(n, sizeof n, "%ld", i);
        splash_value(ctx, n, i == 1 ? "one at a time" : NULL);
    }
}

static const splash_opt create_opts[] = {
    {.name = "--output", .abbr = "-o", .value = "FILE", .type = SPLASH_FILE,
     .help = "Archive to write", .flags = SPLASH_REQUIRED},
    {.name = "--format", .abbr = "-f", .value = "FORMAT",
     .choices = SPLASH_CHOICES("gz", "xz", "zst"), .help = "Compression to use",
     .excludes = "--store"},
    {.name = "--store", .abbr = "-s", .help = "Do not compress"},
    {.name = "--jobs", .abbr = "-j", .value = "N", .type = SPLASH_NUMBER,
     .values = job_counts, .help = "Files to compress at once"},
    {.name = "--exclude", .abbr = "-x", .value = "PATTERN",
     .help = "Skip matching files", .flags = SPLASH_MANY},
    {0}
};
static const splash_arg create_args[] = {
    {.name = "PATH", .type = SPLASH_FILE, .help = "What to put in the pail",
     .flags = SPLASH_REQUIRED | SPLASH_MANY},
    {0}
};

static const splash_opt extract_opts[] = {
    {.name = "--into", .abbr = "-C", .value = "DIR", .type = SPLASH_DIR,
     .help = "Where to unpack"},
    {.name = "--overwrite", .help = "Replace existing files", .group = "existing"},
    {.name = "--keep", .help = "Leave existing files alone", .group = "existing"},
    {0}
};
static const splash_arg extract_args[] = {
    {.name = "ARCHIVE", .type = SPLASH_FILE, .help = "Archive to open",
     .flags = SPLASH_REQUIRED},
    {0}
};

static const splash_cmd commands[] = {
    {"create", "Make a new archive", create_opts, create_args, NULL},
    {"extract", "Unpack an archive", extract_opts, extract_args, NULL},
    {0}
};
static const splash_opt root_opts[] = {
    {.name = "--quiet", .abbr = "-q", .help = "Print only errors",
     .group = "noise", .flags = SPLASH_INHERIT},
    {.name = "--verbose", .abbr = "-v", .help = "Print every file",
     .group = "noise", .flags = SPLASH_INHERIT},
    {.name = "--color", .value = "WHEN",
     .choices = SPLASH_CHOICES("auto", "always", "never"), .help = "Use color",
     .flags = SPLASH_INHERIT | SPLASH_OPTIONAL_VALUE},
    {0}
};
static const splash_cmd root = {"pail", "A pretend archiver", root_opts, NULL, commands};

SPLASH_PROGRAM(root);
