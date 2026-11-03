#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <errno.h>
#include <sys/wait.h>

#include "shell.h"

#define SEPARATOR_LINE "----------------------------------------------------"

typedef struct
{
    char *command;
    pid_t pid;
    int fd;             /* read end of this command's pipe, -1 once it was closed */
    int running;        /* started and not yet collected with waitpid */
    time_t next_run;

} Watched;


/* Read ["cmd1", "cmd2", ...] from the text. Returns the number of commands or -1. */
static int parse_command_list(const char *text, char ***commands)
{
    int count = 0;
    int i = 1;      /* text[0] is the [ */

    *commands = NULL;

    while (1)
    {
        while (text[i] == ' ' || text[i] == '\t' || text[i] == '\n')
            i++;

        if (text[i] != '"' && text[i] != '\'')
            return -1;

        char quote = text[i++];
        char *command = malloc(strlen(text) + 1);
        int length = 0;

        while (text[i] != '\0' && text[i] != quote)
        {
            if (quote == '"' && text[i] == '\\' && strchr("\"\\$`", text[i + 1]) != NULL && text[i + 1] != '\0')
                i++;

            command[length++] = text[i++];
        }

        if (text[i] == '\0')
        {
            free(command);
            return -1;
        }

        command[length] = '\0';
        i++;

        *commands = realloc(*commands, (size_t)(count + 1) * sizeof(char *));
        (*commands)[count++] = command;

        while (text[i] == ' ' || text[i] == '\t' || text[i] == '\n')
            i++;

        if (text[i] == ']')
            return count;

        if (text[i] != ',')
            return -1;

        i++;
    }
}


static void start_command(Shell *shell, Watched *watched)
{
    int output_pipe[2];

    if (pipe2(output_pipe, O_CLOEXEC) == -1)
        return;

    pid_t pid = fork();

    if (pid == -1)
    {
        close(output_pipe[0]);
        close(output_pipe[1]);
        return;
    }

    if (pid == 0)
    {
        // creates a new process group for the child
        setpgid(0, 0);          /* own group: Ctrl+C can kill it with all its children */

        shell->is_subshell = 1;
        shell->from_gui_fd = -1;
        shell->to_gui_fd = -1;
        shell->foreground = NULL;

        reset_signals();
        dup2(output_pipe[1], STDOUT_FILENO);
        dup2(output_pipe[1], STDERR_FILENO);
        dup2(open("/dev/null", O_RDONLY), STDIN_FILENO);
        close_inherited_fds();

        _exit(run_text(shell, watched->command));
    }

    setpgid(pid, pid);
    close(output_pipe[1]);
    fcntl(output_pipe[0], F_SETFL, fcntl(output_pipe[0], F_GETFL, 0) | O_NONBLOCK);

    watched->pid = pid;
    watched->fd = output_pipe[0];
    watched->running = 1;
}


static void print_block(Shell *shell, const char *command, const char *data, int length)
{
    shell_say(shell, 1, "\"%s\", %ld:\n%s\n", command, (long)time(NULL), SEPARATOR_LINE);
    shell_write(shell, 1, data, length);

    if (length == 0 || data[length - 1] != '\n')
        shell_write(shell, 1, "\n", 1);

    shell_say(shell, 1, "%s\n", SEPARATOR_LINE);
}


int run_multiwatch(Shell *shell, char **raw_words, int raw_count)
{
    char **commands = NULL;
    int count = 0;
    size_t total = 1;

    for (int i = 0; i < raw_count; i++)
        total += strlen(raw_words[i]) + 1;

    char *joined = calloc(total, 1);

    for (int i = 0; i < raw_count; i++)
    {
        if (i > 0)
            strcat(joined, " ");

        strcat(joined, raw_words[i]);
    }

    if (joined[0] == '[')
        count = parse_command_list(joined, &commands);
    else
    {
        /* multiWatch "cmd1" "cmd2" without the brackets */
        for (int i = 0; i < raw_count; i++)
        {
            int field_count;
            char **fields = expand_word(shell, raw_words[i], 0, &field_count);

            commands = realloc(commands, (size_t)(count + 1) * sizeof(char *));
            commands[count++] = strdup(fields[0]);
            expand_free(fields, field_count);
        }
    }

    free(joined);

    if (count <= 0)
    {
        shell_say(shell, 2, "usage: multiWatch [\"cmd1\", \"cmd2\", ...]\n");
        return 1;
    }

    Watched *watched = calloc((size_t)count, sizeof(Watched));

    for (int i = 0; i < count; i++)
    {
        watched[i].command = commands[i];
        watched[i].fd = -1;
        watched[i].next_run = 0;
    }

    free(commands);

    while (!shell->interrupted && !shell->quit)
    {
        time_t now = time(NULL);
        struct pollfd fds[1 + 64];
        int owners[1 + 64];
        int poll_count = 0;
        int timeout = -1;

        /* start every command that is due: all of them run in parallel */
        for (int i = 0; i < count; i++)
            if (!watched[i].running && now >= watched[i].next_run)
                start_command(shell, &watched[i]);

        if (shell->from_gui_fd >= 0)
        {
            fds[poll_count].fd = shell->from_gui_fd;
            fds[poll_count].events = POLLIN;
            owners[poll_count++] = -1;
        }

        for (int i = 0; i < count && poll_count < 65; i++)
        {
            if (watched[i].fd >= 0)
            {
                fds[poll_count].fd = watched[i].fd;
                fds[poll_count].events = POLLIN;
                owners[poll_count++] = i;
            }

            /* sleep until the next command is due (poll never spins) */
            if (!watched[i].running)
            {
                int wait_ms = (int)(watched[i].next_run - now) * 1000;

                if (wait_ms < 1)
                    wait_ms = 1;

                if (timeout == -1 || wait_ms < timeout)
                    timeout = wait_ms;
            }
            else if (watched[i].fd < 0)     /* the pipe closed, waiting for the process to end */
                timeout = 20;
        }

        poll(fds, (nfds_t)poll_count, timeout);

        for (int k = 0; k < poll_count; k++)
        {
            if (!(fds[k].revents & (POLLIN | POLLHUP | POLLERR)))
                continue;

            if (owners[k] == -1)
            {
                shell_handle_message(shell);
                continue;
            }

            Watched *w = &watched[owners[k]];
            char buffer[4096];
            ssize_t bytes = read(w->fd, buffer, sizeof(buffer));

            if (bytes > 0)
                print_block(shell, w->command, buffer, (int)bytes);
            else if (bytes == 0 || (errno != EAGAIN && errno != EINTR))
            {
                close(w->fd);
                w->fd = -1;
            }
        }

        /* a command whose output ended is collected and scheduled again */
        for (int i = 0; i < count; i++)
        {
            if (watched[i].running && watched[i].fd < 0)
            {
                pid_t result = waitpid(watched[i].pid, NULL, WNOHANG);

                if (result == watched[i].pid || result == -1)
                {
                    watched[i].running = 0;
                    watched[i].next_run = time(NULL) + MULTIWATCH_INTERVAL;
                }
            }
        }
    }

    /* Ctrl+C: kill every command (and everything it started). The shell itself keeps running. */
    for (int i = 0; i < count; i++)
    {
        if (watched[i].running)
        {
            kill(-watched[i].pid, SIGKILL);
            waitpid(watched[i].pid, NULL, 0);
        }

        if (watched[i].fd >= 0)
            close(watched[i].fd);

        free(watched[i].command);
    }

    free(watched);

    return 130;
}
