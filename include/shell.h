#ifndef SHELL_H
#define SHELL_H

#include <limits.h>
#include <stdarg.h>
#include <sys/types.h>

#include "config.h"
#include "history.h"
#include "parser.h"

/* ---------- Commands ---------- */

typedef struct
{
    RedirectKind kind;
    int fd;
    int source_fd;
    int both;
    const char *target;         /* raw file word, expanded when the command runs */

} Redirection;

typedef struct
{
    char **words;               /* raw words: quotes and $ are still there */
    int word_count;
    Redirection *redirections;
    int redirection_count;

} Command;

typedef struct
{
    Command *commands;          /* N commands joined by N-1 pipes */
    int command_count;
    int background;             /* ends with & */
    int negate;                 /* starts with ! */
    char *text;                 /* the source text, used when listing jobs */

} Pipeline;


/* ---------- Jobs ---------- */

typedef enum
{
    JOB_RUNNING,
    JOB_STOPPED,
    JOB_DONE

} JobState;

typedef struct
{
    pid_t pid;
    JobState state;
    int status;

} Process;

typedef struct
{
    int number;                 /* the n in [n]; 0 while it runs in the foreground */
    pid_t pgid;                 /* process group, used to signal the whole pipeline */
    Process *processes;
    int process_count;
    JobState state;
    int status;                 /* exit status of the last command */
    int background;

    int output_fd;              /* read end: output of the job */
    int error_fd;               /* read end: stderr, only for command substitution */
    int stdin_fd;               /* write end: what the user types for a foreground job */

    int capture;                /* keep the output instead of showing it ($(...)) */
    char *captured;
    int captured_length;

    char *text;

} Job;


/* ---------- The shell of one tab ---------- */

typedef struct
{
    char *name;
    char *value;
    int exported;

} Variable;

typedef struct Shell
{
    int from_gui_fd;            /* -1 inside a subshell */
    int to_gui_fd;
    History *history;

    char cwd[PATH_MAX];         /* every tab has its own directory */
    Variable *variables;
    int variable_count;
    char **arguments;           /* $0 $1 $2 ... */
    int argument_count;
    int last_status;            /* $? */

    Job *jobs[MAX_JOBS];
    Job *foreground;

    char *pending_line;         /* a line the GUI sent while the shell was idle */

    int is_subshell;            /* true in a forked child that interprets a script or $( ) */
    int quit;                   /* the tab is closing */
    int interrupted;            /* Ctrl+C was pressed */
    int exit_requested;         /* the exit command ran */

} Shell;


/* shell.c */
Shell *shell_create(History *history, int from_gui_fd, int to_gui_fd, const char *cwd);
void shell_run(Shell *shell);
void shell_destroy(Shell *shell);
void shell_write(Shell *shell, int fd, const char *data, int length);
void shell_say(Shell *shell, int fd, const char *format, ...) __attribute__((format(printf, 3, 4)));
void shell_handle_message(Shell *shell);
const char *shell_get_variable(Shell *shell, const char *name);
void shell_set_variable(Shell *shell, const char *name, const char *value, int exported);
void shell_make_absolute(Shell *shell, const char *path, char *result, size_t size);

/* expander.c */
char **expand_word(Shell *shell, const char *raw, int split, int *count);
void expand_free(char **fields, int count);

/* interpreter.c */
int run_text(Shell *shell, const char *text);
int run_script_file(Shell *shell, const char *path, char **arguments, int argument_count);

/* executor.c */
int run_pipeline(Shell *shell, Pipeline *pipeline);
char *run_substitution(Shell *shell, const char *command);
void reset_signals(void);
void close_inherited_fds(void);

/* jobs.c */
Job *job_create(Shell *shell, const char *text, int process_count);
void job_free(Shell *shell, Job *job);
void job_continue(Job *job);
void job_announce_background(Shell *shell, Job *job);
int job_wait_foreground(Shell *shell, Job *job);
Job *job_find(Shell *shell, const char *spec);
void jobs_kill_all(Shell *shell);
void service_events(Shell *shell, int timeout_ms);

/* builtins.c */
int builtin_exists(const char *name);
int builtin_run(Shell *shell, char **argv, int argc);

/* multiwatch.c */
int run_multiwatch(Shell *shell, char **raw_words, int raw_count);

#endif
