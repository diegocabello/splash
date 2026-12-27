/* coact's options, taken from its usage text. Add this file, splash.h and
 * splash.c to coact's build. main does not change. */
#include "splash.h"

#define SOCKET {.name = "--socket", .value = "PATH", .type = SPLASH_FILE, .help = "Daemon socket"}
#define SERVER {.name = "--server", .value = "URL", .help = "Server to use"}
#define TOKEN  {.name = "--token", .value = "32-HEX", .help = "Session token"}
#define FILE_REQ(h) {.name = "--file", .value = "PATH", .type = SPLASH_FILE, .help = h, .flags = SPLASH_REQUIRED}
#define FILE_OPT(h) {.name = "--file", .value = "PATH", .type = SPLASH_FILE, .help = h}
#define AGENT  {.name = "--agent", .value = "ID", .help = "Agent id", .flags = SPLASH_REQUIRED}
#define LEASE  {.name = "--lease", .value = "SEC", .type = SPLASH_NUMBER, .help = "Lease length in seconds"}
#define MOUNTPOINT {.name = "--dir", .value = "MOUNTPOINT", .type = SPLASH_DIR, .help = "Mount point", .flags = SPLASH_REQUIRED}
#define DIR_OPT {.name = "--dir", .value = "DIR", .type = SPLASH_DIR, .help = "Session directory"}
#define END {0}

static const splash_opt connect_opts[] = {
    {.name = "--token", .value = "TOKEN", .help = "Access token"}, SERVER, END};
static const splash_arg connect_args[] = {
    {.name = "SERVICE", .help = "Account to connect",
     .choices = SPLASH_CHOICES("github", "gitlab"), .flags = SPLASH_REQUIRED}, END};

/* ---- coact sesh ---- */
static const splash_opt new_opts[] = {
    {.name = "--repo", .value = "github:OWNER/REPO", .help = "Repository to use"},
    {.name = "--branch", .value = "NAME", .help = "Branch to use"},
    {.name = "--private", .help = "Make the session private"},
    SERVER,
    {.name = "--exclude", .value = "NAME", .help = "Name to leave out", .flags = SPLASH_MANY}, END};
static const splash_arg new_args[] = {
    {.name = "DIR", .type = SPLASH_DIR, .help = "Directory to use"}, END};
static const splash_opt join_opts[] = {
    {.name = "--id", .value = "ID", .help = "Session id", .group = "which", .flags = SPLASH_REQUIRED},
    TOKEN, DIR_OPT, SERVER,
    {.name = "--serve", .help = "Serve session in the foreground"},
    {.name = "--no-clone", .help = "Skip automatic repository clone"}, END};
static const splash_arg join_args[] = {
    {.name = "SESH", .help = "Session URL or id", .group = "which", .flags = SPLASH_REQUIRED},
    {.name = "COMMAND", .type = SPLASH_COMMAND, .help = "Command to run"}, END};
static const splash_opt invite_opts[] = {
    {.name = "--id", .value = "ID", .help = "Session id"},
    DIR_OPT, SERVER, END};
static const splash_arg invite_args[] = {
    {.name = "WHO", .help = "@vanity, github:user, gitlab:user or nest:user",
     .flags = SPLASH_REQUIRED}, END};
static const splash_opt git_opts[] = {
    {.name = "--id", .value = "ID", .help = "Session id"},
    DIR_OPT, SERVER, END};
static const splash_opt git_commit_opts[] = {
    {.name = "--message", .abbr = "-m", .value = "MSG", .help = "Commit message",
     .group = "msg", .flags = SPLASH_REQUIRED},
    {.name = "-am", .value = "MSG", .help = "Stage and commit message",
     .group = "msg", .flags = SPLASH_REQUIRED}, END};
static const splash_cmd git_cmds[] = {
    {"commit", "Commit the session's changes", git_commit_opts, NULL, NULL},
    {"status", "Run git status", NULL, NULL, NULL},
    {"log", "Run git log", NULL, NULL, NULL},
    {"diff", "Run git diff", NULL, NULL, NULL}, END};
static const splash_opt list_opts[] = {
    {.name = "--json", .help = "Print JSON"}, SERVER, END};
static const splash_opt sync_opts[] = {DIR_OPT, SERVER, END};
static const splash_opt leave_opts[] = {DIR_OPT, END};
static const splash_opt sesh_opts[] = {
    {.name = "--id", .value = "ID", .help = "Session id, for join, invite and git"}, END};
static const splash_cmd sesh_cmds[] = {
    {"new", "Start a session", new_opts, new_args, NULL},
    {"create", "Start a session", new_opts, new_args, NULL},
    {"join", "Join a session", join_opts, join_args, NULL},
    {"invite", "Invite someone", invite_opts, invite_args, NULL},
    {"git", "Run git in the session", git_opts, NULL, git_cmds},
    {"list", "List sessions", list_opts, NULL, NULL},
    {"ls", "List sessions", list_opts, NULL, NULL},
    {"sync", "Sync the session", sync_opts, NULL, NULL},
    {"leave", "Leave the session", leave_opts, NULL, NULL}, END};

/* ---- locks ---- */
static const splash_opt lock_opts[] = {
    SOCKET,
    {.name = "--path", .value = "FILE", .type = SPLASH_FILE, .help = "File to lock", .flags = SPLASH_REQUIRED},
    {.name = "--lines", .value = "START-END", .help = "Lock these lines", .group = "range", .flags = SPLASH_REQUIRED},
    {.name = "--bytes", .value = "START+LENGTH", .help = "Lock these bytes", .group = "range", .flags = SPLASH_REQUIRED},
    {.name = "--to-eof", .help = "Lock to the end of the file", .group = "range", .flags = SPLASH_REQUIRED},
    {.name = "--from", .value = "START", .type = SPLASH_NUMBER, .help = "Where --to-eof starts", .needs = "--to-eof"},
    LEASE,
    {.name = "--author", .value = "NAME", .help = "Author name"},
    {.name = "--base", .value = "FILE", .type = SPLASH_FILE, .help = "Base file", .group = "base"},
    {.name = "--blake3", .value = "HASH", .help = "BLAKE3 hash", .group = "base"}, END};
static const splash_opt renew_opts[] = {
    SOCKET, {.name = "--path", .value = "FILE", .type = SPLASH_FILE, .help = "Locked file"}, LEASE, END};
static const splash_opt unlock_opts[] = {
    SOCKET, {.name = "--path", .value = "FILE", .type = SPLASH_FILE, .help = "Locked file"}, END};
static const splash_opt mount_opts[] = {SOCKET, MOUNTPOINT, END};

/* ---- staging ---- */
static const splash_opt stage_opts[] = {
    FILE_REQ("File to stage"),
    {.name = "--lines", .value = "START-END", .help = "Lines to stage", .flags = SPLASH_REQUIRED},
    AGENT,
    {.name = "--delete", .help = "Delete the lines", .group = "how"},
    {.name = "--to", .value = "PATH", .type = SPLASH_FILE, .help = "Destination", .group = "how"}, END};
static const splash_opt commit_opts[] = {
    FILE_REQ("File to commit"),
    {.name = "--stage", .value = "TEMP-PATH", .type = SPLASH_FILE, .help = "Staged file", .flags = SPLASH_REQUIRED},
    AGENT,
    {.name = "--author", .value = "NAME", .help = "Author name", .flags = SPLASH_REQUIRED}, END};
static const splash_opt release_opts[] = {
    AGENT, FILE_OPT("File to release"),
    {.name = "--stage", .value = "TEMP-PATH", .type = SPLASH_FILE, .help = "Staged file", .needs = "--file"}, END};
static const splash_opt history_opts[] = {
    FILE_REQ("File to look up"), {.name = "--retry", .help = "Retry"}, END};
static const splash_opt status_opts[] = {FILE_OPT("File to check"), END};
static const splash_opt events_opts[] = {{.name = "--ensure", .help = "Ensure"}, END};
static const splash_opt billing_opts[] = {SERVER, END};

static const splash_opt watch_opts[] = {
    {.name = "--id", .value = "ID", .help = "Session id"},
    SERVER, TOKEN,
    {.name = "--json", .help = "Print raw JSON events"}, END};
static const splash_opt watch_sesh_opts[] = {
    {.name = "--id", .value = "ID", .help = "Session id", .flags = SPLASH_REQUIRED},
    SERVER, TOKEN,
    {.name = "--json", .help = "Print raw JSON events"}, END};
static const splash_arg watch_args[] = {
    {.name = "ARGS", .help = "Passed to watch", .flags = SPLASH_MANY}, END};
static const splash_cmd watch_cmds[] = {
    {"sesh", "Watch a session", watch_sesh_opts, watch_args, NULL}, END};

/* ---- coact ---- */
static const splash_cmd commands[] = {
    {"login", "Log in", NULL, NULL, NULL},
    {"connect", "Connect a GitHub or GitLab account", connect_opts, connect_args, NULL},
    {"sesh", "Work with shared sessions", sesh_opts, NULL, sesh_cmds},
    {"billing", "Billing", billing_opts, NULL, NULL},
    {"lock", "Lock part of a file", lock_opts, NULL, NULL},
    {"renew", "Renew a lock", renew_opts, NULL, NULL},
    {"unlock", "Release a lock", unlock_opts, NULL, NULL},
    {"mount", "Mount", mount_opts, NULL, NULL},
    {"unmount", "Unmount", mount_opts, NULL, NULL},
    {"stage", "Stage a change", stage_opts, NULL, NULL},
    {"commit", "Commit a staged change", commit_opts, NULL, NULL},
    {"release", "Release an agent's hold", release_opts, NULL, NULL},
    {"history", "Show a file's history", history_opts, NULL, NULL},
    {"status", "Show status", status_opts, NULL, NULL},
    {"events", "Show events", events_opts, NULL, NULL},
    {"watch", "Watch activity", watch_opts, watch_args, watch_cmds},
    {"help", "Show usage", NULL, NULL, NULL}, END};
static const splash_opt root_opts[] = {
    {.name = "--prefix", .abbr = "-p", .help = "Run another command through coact",
     .flags = SPLASH_ENDS_COMMANDS},
    {.name = "--help", .abbr = "-h", .help = "Show usage",
     .flags = SPLASH_ENDS_COMMANDS}, END};
static const splash_arg root_args[] = {
    {.name = "COMMAND", .type = SPLASH_COMMAND, .help = "Command to run"}, END};
static const splash_cmd root = {"coact", "coact", root_opts, root_args, commands};

SPLASH_PROGRAM(root);
