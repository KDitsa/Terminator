#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <ctype.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "shell.h"

/* A command after expansion: what the child process will really use. */
typedef struct
{
    char **argv;
    int argc;
    char **assignments;         /* "NAME=value" typed in front of the command */
    int assignment_count;
    char **targets;             /* expanded file names of the redirections */

} ExpandedCommand;


void reset_signals(void)
{
    /* The terminator process ignores these. A child must get the normal behaviour back. */
    signal(SIGINT, SIG_DFL);
    signal(SIGQUIT, SIG_DFL);
    signal(SIGTSTP, SIG_DFL);
    signal(SIGTTIN, SIG_DFL);
    signal(SIGTTOU, SIG_DFL);
    signal(SIGPIPE, SIG_DFL);
}


/* A child must not keep pipes of the GUI, of other jobs or of other tabs open. */
void close_inherited_fds(void)
{
    for (int fd = 3; fd < 1024; fd++)
        close(fd);
}


static void set_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);

    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}


/* NAME=value */
static int is_assignment(const char *word)
{
    if (!isalpha((unsigned char)word[0]) && word[0] != '_')
        return 0;

    int i = 1;

    while (isalnum((unsigned char)word[i]) || word[i] == '_')
        i++;

    return word[i] == '=';
}


static void free_expanded(ExpandedCommand *expanded, int redirection_count)
{
    for (int i = 0; i < expanded->argc; i++)
        free(expanded->argv[i]);

    for (int i = 0; i < expanded->assignment_count; i++)
        free(expanded->assignments[i]);

    for (int i = 0; i < redirection_count && expanded->targets != NULL; i++)
        free(expanded->targets[i]);

    free(expanded->argv);
    free(expanded->assignments);
    free(expanded->targets);
}


/* Expand all words of a command ($VAR, $(...), quotes, * ...). */
static void expand_command(Shell *shell, Command *command, ExpandedCommand *expanded)
{
    int first = 0;

    memset(expanded, 0, sizeof(*expanded));

    while (first < command->word_count && is_assignment(command->words[first]))
        first++;

    expanded->assignments = calloc((size_t)first + 1, sizeof(char *));

    for (int i = 0; i < first; i++)
    {
        const char *equals = strchr(command->words[i], '=');
        int count;
        char **value = expand_word(shell, equals + 1, 0, &count);
        size_t name_length = (size_t)(equals - command->words[i]);
        char *assignment = malloc(name_length + strlen(value[0]) + 2);

        sprintf(assignment, "%.*s=%s", (int)name_length, command->words[i], value[0]);
        expanded->assignments[expanded->assignment_count++] = assignment;
        expand_free(value, count);
    }

    expanded->argv = calloc(1, sizeof(char *));

    for (int i = first; i < command->word_count; i++)
    {
        int count;
        char **fields = expand_word(shell, command->words[i], 1, &count);

        expanded->argv = realloc(expanded->argv, (size_t)(expanded->argc + count + 1) * sizeof(char *));

        for (int k = 0; k < count; k++)
            expanded->argv[expanded->argc++] = fields[k];

        free(fields);
    }

    expanded->argv[expanded->argc] = NULL;
    expanded->targets = calloc((size_t)command->redirection_count + 1, sizeof(char *));

    for (int i = 0; i < command->redirection_count; i++)
    {
        if (command->redirections[i].target == NULL)
            continue;

        int count;
        char **fields = expand_word(shell, command->redirections[i].target, 0, &count);

        expanded->targets[i] = strdup(fields[0]);
        expand_free(fields, count);
    }
}


/* Does the file look like a shell script that Terminator should interpret itself? */
static int looks_like_script(const char *path)
{
    struct stat info;
    size_t length = strlen(path);

    if (stat(path, &info) == -1 || !S_ISREG(info.st_mode) || access(path, X_OK) == -1)
        return 0;

    if (length > 3 && strcmp(path + length - 3, ".sh") == 0)
        return 1;

    char first_line[128] = "";
    FILE *file = fopen(path, "r");

    if (file == NULL)
        return 0;

    if (fgets(first_line, sizeof(first_line), file) == NULL)
        first_line[0] = '\0';

    fclose(file);

    return strncmp(first_line, "#!", 2) == 0 &&
           (strstr(first_line, "bash") != NULL || strstr(first_line, "/sh") != NULL ||
            strstr(first_line, " sh") != NULL || strstr(first_line, "dash") != NULL);
}


/* Runs in the child process after fork(). It never returns. */
static void run_child(Shell *shell, Command *command, ExpandedCommand *expanded,
                      int stdin_fd, int stdout_fd, int stderr_fd, pid_t pgid)
{
    char **argv = expanded->argv;

    /* A top level job gets its own process group, so Ctrl+C and Ctrl+Z reach only this job.
       Inside a subshell the group of the subshell is kept. */
    if (!shell->is_subshell)
        setpgid(0, pgid);

    shell->is_subshell = 1;
    shell->from_gui_fd = -1;
    shell->to_gui_fd = -1;
    shell->foreground = NULL;

    reset_signals();

    if (stdin_fd >= 0)
        dup2(stdin_fd, STDIN_FILENO);

    if (stdout_fd >= 0)
        dup2(stdout_fd, STDOUT_FILENO);

    if (stderr_fd >= 0)
        dup2(stderr_fd, STDERR_FILENO);

    /* the directory belongs to the tab, so it is set in the child, never in the shell */
    if (chdir(shell->cwd) == -1)
    {
        shell_say(shell, 2, "terminator: %s: %s\n", shell->cwd, strerror(errno));
        _exit(1);
    }

    for (int i = 0; i < command->redirection_count; i++)
    {
        Redirection *redirection = &command->redirections[i];
        const char *target = expanded->targets[i];
        int fd = -1;

        if (redirection->kind == REDIRECT_DUPLICATE)
        {
            if (redirection->source_fd == -1)
                close(redirection->fd);
            else if (dup2(redirection->source_fd, redirection->fd) == -1)
            {
                shell_say(shell, 2, "terminator: %d: Bad file descriptor\n", redirection->source_fd);
                _exit(1);
            }

            continue;
        }

        /* Every job opens its own file, so two jobs reading the same file never share a position. */
        if (redirection->kind == REDIRECT_INPUT)
            fd = open(target, O_RDONLY);
        else if (redirection->kind == REDIRECT_OUTPUT)
            fd = open(target, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        else
            fd = open(target, O_WRONLY | O_CREAT | O_APPEND, 0666);

        if (fd == -1)
        {
            shell_say(shell, 2, "terminator: %s: %s\n", target, strerror(errno));
            _exit(1);
        }

        dup2(fd, redirection->fd);

        if (redirection->both)
            dup2(fd, STDERR_FILENO);

        if (fd != redirection->fd)
            close(fd);
    }

    if (expanded->argc == 0)
        _exit(0);       /* only redirections, like "> file" */

    for (int i = 0; i < shell->variable_count; i++)
        if (shell->variables[i].exported)
            setenv(shell->variables[i].name, shell->variables[i].value, 1);

    for (int i = 0; i < expanded->assignment_count; i++)
    {
        char *equals = strchr(expanded->assignments[i], '=');

        *equals = '\0';
        setenv(expanded->assignments[i], equals + 1, 1);
    }

    if (builtin_exists(argv[0]))
    {
        close_inherited_fds();
        _exit(builtin_run(shell, argv, expanded->argc));
    }

    /* bash script.sh, sh script.sh, bash -c "...", ./script.sh: Terminator interprets them itself */
    const char *base = strrchr(argv[0], '/') != NULL ? strrchr(argv[0], '/') + 1 : argv[0];

    if ((strcmp(base, "bash") == 0 || strcmp(base, "sh") == 0) && expanded->argc >= 2)
    {
        close_inherited_fds();

        if (strcmp(argv[1], "-c") == 0 && expanded->argc >= 3)
            _exit(run_text(shell, argv[2]));

        if (argv[1][0] != '-')
            _exit(run_script_file(shell, argv[1], argv + 1, expanded->argc - 1));
    }
    else if (strchr(argv[0], '/') != NULL && looks_like_script(argv[0]))
    {
        close_inherited_fds();
        _exit(run_script_file(shell, argv[0], argv, expanded->argc));
    }

    execvp(argv[0], argv);

    if (errno == ENOENT && strchr(argv[0], '/') == NULL)
        shell_say(shell, 2, "terminator: %s: command not found\n", argv[0]);
    else
        shell_say(shell, 2, "terminator: %s: %s\n", argv[0], strerror(errno));

    _exit(errno == ENOENT ? 127 : 126);
}


int run_pipeline(Shell *shell, Pipeline *pipeline)
{
    int count = pipeline->command_count;
    ExpandedCommand *expanded = calloc((size_t)count, sizeof(ExpandedCommand));
    int expanded_count = 0;
    int status = 0;

    /* multiWatch gets its arguments exactly as typed (the commands inside must not run yet) */
    if (count == 1 && pipeline->commands[0].word_count > 0 &&
        strcmp(pipeline->commands[0].words[0], "multiWatch") == 0)
    {
        free(expanded);
        return run_multiwatch(shell, pipeline->commands[0].words + 1, pipeline->commands[0].word_count - 1);
    }

    for (int c = 0; c < count; c++)
    {
        expand_command(shell, &pipeline->commands[c], &expanded[c]);
        expanded_count++;

        if (shell->interrupted || shell->quit)
        {
            status = 130;
            goto cleanup;
        }
    }

    /* NAME=value alone sets a variable of this shell */
    if (count == 1 && expanded[0].argc == 0 && expanded[0].assignment_count > 0)
    {
        for (int i = 0; i < expanded[0].assignment_count; i++)
        {
            char *equals = strchr(expanded[0].assignments[i], '=');

            *equals = '\0';
            shell_set_variable(shell, expanded[0].assignments[i], equals + 1, 0);
        }

        goto cleanup;
    }

    /* cd, exit, fg ... must change this shell, so they run here and not in a child */
    if (count == 1 && !pipeline->background && expanded[0].argc > 0 &&
        pipeline->commands[0].redirection_count == 0 && builtin_exists(expanded[0].argv[0]))
    {
        status = builtin_run(shell, expanded[0].argv, expanded[0].argc);
        goto cleanup;
    }

    /* ---- start one child per command ---- */
    int (*pipes)[2] = calloc((size_t)count, sizeof(int[2]));
    pid_t *pids = calloc((size_t)count, sizeof(pid_t));
    int output_pipe[2] = { -1, -1 };
    int stdin_pipe[2] = { -1, -1 };
    int dev_null = -1;
    pid_t pgid = 0;
    int started = 0;
    Job *job = NULL;

    for (int c = 0; c < count - 1; c++)
        if (pipe2(pipes[c], O_CLOEXEC) == -1)
            pipes[c][0] = pipes[c][1] = -1;

    if (!shell->is_subshell)
    {
        job = job_create(shell, pipeline->text, count);

        if (job == NULL)
        {
            shell_say(shell, 2, "terminator: too many jobs\n");
            status = 1;
            goto free_pipes;
        }

        if (pipe2(output_pipe, O_CLOEXEC) == -1)
            output_pipe[0] = output_pipe[1] = -1;

        if (!pipeline->background && pipe2(stdin_pipe, O_CLOEXEC) == -1)
            stdin_pipe[0] = stdin_pipe[1] = -1;
    }

    if (pipeline->background)
        dev_null = open("/dev/null", O_RDONLY | O_CLOEXEC);

    for (int c = 0; c < count; c++)
    {
        int stdin_fd = -1;
        int stdout_fd = -1;
        int stderr_fd = output_pipe[1];

        if (c == 0)
            stdin_fd = pipeline->background ? dev_null : stdin_pipe[0];
        else
            stdin_fd = pipes[c - 1][0];

        stdout_fd = c == count - 1 ? output_pipe[1] : pipes[c][1];

        pid_t pid = fork();

        if (pid == -1)
        {
            shell_say(shell, 2, "terminator: fork failed: %s\n", strerror(errno));
            break;
        }

        if (pid == 0)
            run_child(shell, &pipeline->commands[c], &expanded[c], stdin_fd, stdout_fd, stderr_fd, pgid);

        if (c == 0)
            pgid = pid;

        pids[c] = pid;
        started++;

        if (job != NULL)
        {
            setpgid(pid, pgid);
            job->processes[c].pid = pid;
        }
    }

    /* the parent keeps only the ends it needs */
    for (int c = 0; c < count - 1; c++)
    {
        if (pipes[c][0] >= 0)
            close(pipes[c][0]);

        if (pipes[c][1] >= 0)
            close(pipes[c][1]);
    }

    if (output_pipe[1] >= 0)
        close(output_pipe[1]);

    if (stdin_pipe[0] >= 0)
        close(stdin_pipe[0]);

    if (dev_null >= 0)
        close(dev_null);

    if (started == 0)
    {
        if (job != NULL)
        {
            job->output_fd = output_pipe[0];
            job->stdin_fd = stdin_pipe[1];
            job_free(shell, job);
        }

        status = 1;
        goto free_pipes;
    }

    if (started < count)            /* some fork failed: stop what already runs */
    {
        if (pgid > 0)
            kill(-pgid, SIGKILL);

        for (int c = started; job != NULL && c < count; c++)
            job->processes[c].state = JOB_DONE;
    }

    if (job == NULL)
    {
        /* subshell: just wait for the children, the output goes to our own stdout */
        for (int c = 0; c < started && !pipeline->background; c++)
        {
            int wait_status = 0;

            while (waitpid(pids[c], &wait_status, 0) == -1 && errno == EINTR)
                ;

            status = WIFEXITED(wait_status) ? WEXITSTATUS(wait_status) : 128 + WTERMSIG(wait_status);
        }
    }
    else
    {
        job->pgid = pgid;
        job->output_fd = output_pipe[0];
        job->stdin_fd = stdin_pipe[1];

        if (job->output_fd >= 0)
            set_nonblocking(job->output_fd);

        if (job->stdin_fd >= 0)
            set_nonblocking(job->stdin_fd);

        if (pipeline->background)
            job_announce_background(shell, job);
        else
        {
            status = job_wait_foreground(shell, job);

            if (job->state == JOB_DONE)
                job_free(shell, job);
        }
    }

free_pipes:
    free(pipes);
    free(pids);

cleanup:
    for (int c = 0; c < expanded_count; c++)
        free_expanded(&expanded[c], pipeline->commands[c].redirection_count);

    free(expanded);

    return status;
}


char *run_substitution(Shell *shell, const char *command)
{
    int output_pipe[2];
    int error_pipe[2] = { -1, -1 };
    int top_level = !shell->is_subshell;

    if (pipe2(output_pipe, O_CLOEXEC) == -1)
        return strdup("");

    if (top_level && pipe2(error_pipe, O_CLOEXEC) == -1)
        error_pipe[0] = error_pipe[1] = -1;

    pid_t pid = fork();

    if (pid == -1)
    {
        close(output_pipe[0]);
        close(output_pipe[1]);
        return strdup("");
    }

    if (pid == 0)
    {
        if (top_level)
            setpgid(0, 0);

        shell->is_subshell = 1;
        shell->from_gui_fd = -1;
        shell->to_gui_fd = -1;
        shell->foreground = NULL;

        reset_signals();
        dup2(output_pipe[1], STDOUT_FILENO);

        if (error_pipe[1] >= 0)
            dup2(error_pipe[1], STDERR_FILENO);

        int dev_null = open("/dev/null", O_RDONLY);

        dup2(dev_null, STDIN_FILENO);
        close_inherited_fds();

        _exit(run_text(shell, command));
    }

    close(output_pipe[1]);

    if (error_pipe[1] >= 0)
        close(error_pipe[1]);

    if (!top_level)
    {
        /* inside a subshell nobody needs to be serviced, just read until the end */
        char *result = strdup("");
        size_t length = 0;
        char buffer[4096];
        ssize_t bytes;

        while ((bytes = read(output_pipe[0], buffer, sizeof(buffer))) > 0 || (bytes == -1 && errno == EINTR))
        {
            if (bytes <= 0)
                continue;

            result = realloc(result, length + (size_t)bytes + 1);
            memcpy(result + length, buffer, (size_t)bytes);
            length += (size_t)bytes;
            result[length] = '\0';
        }

        close(output_pipe[0]);
        waitpid(pid, NULL, 0);

        return result;
    }

    setpgid(pid, pid);

    Job *job = job_create(shell, command, 1);

    if (job == NULL)
    {
        close(output_pipe[0]);
        close(error_pipe[0]);
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return strdup("");
    }

    job->capture = 1;
    job->pgid = pid;
    job->processes[0].pid = pid;
    job->output_fd = output_pipe[0];
    job->error_fd = error_pipe[0];
    set_nonblocking(job->output_fd);

    if (job->error_fd >= 0)
        set_nonblocking(job->error_fd);

    job_wait_foreground(shell, job);

    char *result = job->captured != NULL ? job->captured : strdup("");

    job->captured = NULL;

    if (job->state == JOB_DONE)
        job_free(shell, job);

    return result;
}
