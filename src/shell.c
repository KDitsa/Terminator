#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

#include "shell.h"
#include "protocol.h"
#include "ai_bridge.h"

Shell *shell_create(History *history, int from_gui_fd, int to_gui_fd, const char *cwd)
{
    Shell *shell = calloc(1, sizeof(Shell));

    if (shell == NULL)
        return NULL;

    shell->from_gui_fd = from_gui_fd;
    shell->to_gui_fd = to_gui_fd;
    shell->history = history;

    snprintf(shell->cwd, sizeof(shell->cwd), "%s", cwd);

    /* $0 is "terminator" until a script is run. */
    shell->arguments = calloc(1, sizeof(char *));
    shell->arguments[0] = strdup("terminator");
    shell->argument_count = 1;

    return shell;
}


void shell_destroy(Shell *shell)
{
    for (int i = 0; i < shell->variable_count; i++)
    {
        free(shell->variables[i].name);
        free(shell->variables[i].value);
    }

    for (int i = 0; i < shell->argument_count; i++)
        free(shell->arguments[i]);

    free(shell->variables);
    free(shell->arguments);
    free(shell->pending_line);
    free(shell);
}


/* Show text in the tab. Inside a subshell the text goes to the real stdout or stderr instead,
   so pipes and redirections of the script or $( ) still work. */
void shell_write(Shell *shell, int fd, const char *data, int length)
{
    if (shell->is_subshell)
    {
        int done = 0;

        while (done < length)
        {
            ssize_t written = write(fd, data + done, (size_t)(length - done));

            if (written < 0)
            {
                if (errno == EINTR)
                    continue;

                return;
            }

            done += (int)written;
        }

        return;
    }

    while (length > 0)
    {
        int chunk = length < 4096 ? length : 4096;

        if (protocol_send(shell->to_gui_fd, MSG_OUTPUT, data, chunk) == -1)
        {
            shell->quit = 1;
            return;
        }

        data += chunk;
        length -= chunk;
    }
}


void shell_say(Shell *shell, int fd, const char *format, ...)
{
    char small[512];
    va_list arguments;

    va_start(arguments, format);
    int length = vsnprintf(small, sizeof(small), format, arguments);
    va_end(arguments);

    if (length < (int)sizeof(small))
    {
        shell_write(shell, fd, small, length);
        return;
    }

    char *big = malloc((size_t)length + 1);

    if (big == NULL)
        return;

    va_start(arguments, format);
    vsnprintf(big, (size_t)length + 1, format, arguments);
    va_end(arguments);

    shell_write(shell, fd, big, length);
    free(big);
}


/* Read one message from the GUI and act on it. */
void shell_handle_message(Shell *shell)
{
    Message message;

    if (shell->from_gui_fd < 0)
        return;

    if (protocol_receive(shell->from_gui_fd, &message) == -1)
    {
        shell->quit = 1;        /* the GUI is gone */
        return;
    }

    Job *job = shell->foreground;

    switch (message.type)
    {
        case MSG_RUN_LINE:
            free(shell->pending_line);
            shell->pending_line = strdup(message.data);
            break;

        case MSG_INPUT:
            if (job != NULL)
            {
                /* the text goes to the keyboard input of the running program */
                if (job->stdin_fd >= 0)
                {
                    ssize_t written = write(job->stdin_fd, message.data, (size_t)message.length);

                    (void)written;      /* if nobody reads it anymore, the text is simply lost */
                }
            }
            else
            {
                /* the program ended just before the user pressed Enter: run it as a command */
                if (message.length > 0 && message.data[message.length - 1] == '\n')
                    message.data[message.length - 1] = '\0';

                free(shell->pending_line);
                shell->pending_line = strdup(message.data);
            }
            break;

        case MSG_INTERRUPT:
            shell->interrupted = 1;

            if (job != NULL)
                kill(-job->pgid, SIGINT);
            break;

        case MSG_SUSPEND:
            if (job != NULL)
                kill(-job->pgid, SIGTSTP);
            break;

        case MSG_EOF:
            if (job != NULL && job->stdin_fd >= 0)
            {
                close(job->stdin_fd);
                job->stdin_fd = -1;
            }
            break;

        case MSG_QUIT:
            shell->quit = 1;
            break;
    }

    free(message.data);
}


const char *shell_get_variable(Shell *shell, const char *name)
{
    for (int i = 0; i < shell->variable_count; i++)
        if (strcmp(shell->variables[i].name, name) == 0)
            return shell->variables[i].value;

    return getenv(name);
}


/* Variables with the name of an environment variable (PATH, HOME ...) stay exported. */
void shell_set_variable(Shell *shell, const char *name, const char *value, int exported)
{
    for (int i = 0; i < shell->variable_count; i++)
    {
        if (strcmp(shell->variables[i].name, name) == 0)
        {
            char *copy = strdup(value);

            free(shell->variables[i].value);
            shell->variables[i].value = copy;

            if (exported)
                shell->variables[i].exported = 1;

            return;
        }
    }

    shell->variables = realloc(shell->variables, (size_t)(shell->variable_count + 1) * sizeof(Variable));

    Variable *variable = &shell->variables[shell->variable_count++];

    variable->name = strdup(name);
    variable->value = strdup(value);
    variable->exported = exported || getenv(name) != NULL;
}


void shell_make_absolute(Shell *shell, const char *path, char *result, size_t size)
{
    if (path[0] == '/')
        snprintf(result, size, "%s", path);
    else if (strcmp(shell->cwd, "/") == 0)
        snprintf(result, size, "/%s", path);
    else
        snprintf(result, size, "%s/%s", shell->cwd, path);
}


static void send_directory(Shell *shell)
{
    if (protocol_send(shell->to_gui_fd, MSG_DIRECTORY, shell->cwd, (int)strlen(shell->cwd)) == -1)
        shell->quit = 1;
}


/* The main loop of a tab: wait for a command line, run it, tell the GUI. */
void shell_run(Shell *shell)
{
    if (ai_bridge_start(".") == -1)
        shell_say(shell, STDERR_FILENO, "Warning: AI service could not start.\n");

    send_directory(shell);

    while (!shell->quit)
    {
        /* While we wait, service_events() also forwards the output of background jobs. */
        while (shell->pending_line == NULL && !shell->quit)
            service_events(shell, 100);

        if (shell->quit)
            break;

        char *line = shell->pending_line;

        shell->pending_line = NULL;
        shell->interrupted = 0;

        history_add(shell->history, line);
        run_text(shell, line);
        free(line);

        if (shell->exit_requested)
        {
            protocol_send(shell->to_gui_fd, MSG_EXIT, NULL, 0);
            break;
        }

        send_directory(shell);

        if (protocol_send(shell->to_gui_fd, MSG_READY, NULL, 0) == -1)
            shell->quit = 1;
    }

    jobs_kill_all(shell);
    ai_bridge_stop();
}
