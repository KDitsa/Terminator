#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <limits.h>
#include <errno.h>

#include "executor.h"
#include "tabs.h"
#include "builtins.h"

static int handle_redirection(int argc, char **argv) 
{
    for (int i = 0; i < argc; i++) 
    {
        if (argv[i] == NULL)
            continue;

        if (strcmp(argv[i], "<") == 0) 
        {
            if (i + 1 < argc && argv[i + 1] != NULL) 
            {
                int fd = open(argv[i + 1], O_RDONLY);
                if (fd < 0) 
                {
                    perror("open input file");
                    return -1;
                }

                if (dup2(fd, STDIN_FILENO) < 0)
                {
                    perror("dup2");
                    close(fd);
                    return -1;
                }

                if (close(fd) < 0)
                {
                    perror("close");
                    return -1;
                }

                argv[i] = NULL;
                argv[i + 1] = NULL;
            }
        } 
        else if (strcmp(argv[i], ">") == 0) 
        {
            if (i + 1 < argc && argv[i + 1] != NULL) 
            {
                int fd = open(argv[i + 1], O_WRONLY | O_CREAT | O_TRUNC, 0644);
                if (fd < 0) 
                {
                    perror("open output file");
                    return -1;
                }

                if (dup2(fd, STDOUT_FILENO) < 0)
                {
                    perror("dup2");
                    close(fd);
                    return -1;
                }

                if (close(fd) < 0)
                {
                    perror("close");
                    return -1;
                }

                argv[i] = NULL;
                argv[i + 1] = NULL;
            }
        }
    }

    return 0;
}

// Execute pipeline or single command
int executor_execute(Tab *tab, char **argv) 
{
    if (tab == NULL || argv == NULL || argv[0] == NULL)
        return -1;

    // Check built-ins first
    if (builtin_execute(tab, argv)) 
    {
        return 0;
    }

    // Count commands separated by pipes '|'
    int num_cmds = 1;
    for (int i = 0; argv[i] != NULL; i++) 
    {
        if (strcmp(argv[i], "|") == 0) {
            num_cmds++;
        }
    }

    if (num_cmds == 1) 
    {
        // Single external command execution with redirection support
        int pipe_fd[2];
        if (pipe(pipe_fd) == -1) {
            perror("pipe");
            return -1;
        }

        pid_t pid = fork();
        if (pid == -1) {
            perror("fork");
            close(pipe_fd[0]);
            close(pipe_fd[1]);
            return -1;
        }

        if (pid == 0) {
            close(pipe_fd[0]);
            dup2(pipe_fd[1], STDOUT_FILENO);
            dup2(pipe_fd[1], STDERR_FILENO);
            close(pipe_fd[1]);

            if (chdir(tab->cwd) == -1) {
                perror("chdir");
                exit(1);
            }

            // Handle redirection inside single command
            int argc = 0;
            while (argv[argc] != NULL) argc++;
            if (handle_redirection(argc, argv) < 0)
                exit(1);

            execvp(argv[0], argv);
            fprintf(stderr, "terminator: %s: command not found\n", argv[0]);
            exit(127);
        }

        close(pipe_fd[1]);
        tab->pid = pid;
        tab->out_fd = pipe_fd[0];
        tab->running = 1;

        char buffer[4096];
        ssize_t bytes_read;
        while ((bytes_read = read(tab->out_fd, buffer, sizeof(buffer) - 1)) > 0) 
        {
            buffer[bytes_read] = '\0';
            tabs_add_output(tab, buffer);
        }

        close(tab->out_fd);
        tab->out_fd = -1;

        int status;
        pid_t result;
        do {
            result = waitpid(pid, &status, 0);
        } while (result < 0 && errno == EINTR);

        tab->pid = -1;
        tab->running = 0;

        if (result < 0) 
        {
            perror("waitpid");
            tab->last_status = 1;
            return -1;
        }

        if (WIFEXITED(status)) 
        {
            tab->last_status = WEXITSTATUS(status);
        } 
        else if (WIFSIGNALED(status)) 
        {
            tab->last_status = 128 + WTERMSIG(status);
        } 
        else 
        {
            tab->last_status = 1;
        }

        return tab->last_status;
    } 
    else 
    {
        // Multi-command pipeline implementation
        char **cmd_args[32];
        int cmd_count = 0;
        cmd_args[0] = &argv[0];
        cmd_count++;

        for (int i = 0; argv[i] != NULL; i++) 
        {
            if (strcmp(argv[i], "|") == 0) {
                argv[i] = NULL; // Split tokens
                cmd_args[cmd_count++] = &argv[i + 1];
            }
        }

        int pipefds[32][2];
        for (int i = 0; i < cmd_count - 1; i++) 
        {
            if (pipe(pipefds[i]) < 0) {
                perror("pipe");
                return -1;
            }
        }

        // Create a capture pipe so the final output goes to Terminator's window instead of the Ubuntu terminal
        int capture_pipe[2];
        if (pipe(capture_pipe) < 0) {
            perror("pipe");
            return -1;
        }

        pid_t pids[32];
        int status = 0;

        for (int i = 0; i < cmd_count; i++) {
            pids[i] = fork();
            if (pids[i] < 0) {
                perror("fork");
                return -1;
            }

            if (pids[i] == 0) {
                // If not first command, read from previous pipe
                if (i > 0) 
                {
                    if (dup2(pipefds[i - 1][0], STDIN_FILENO) < 0) 
                    {
                        perror("dup2");
                        exit(1);
                    }
                }

                // If not last command, write to next pipe. If last command, write to capture pipe.
                if (i < cmd_count - 1) 
                {
                    if (dup2(pipefds[i][1], STDOUT_FILENO) < 0) 
                    {
                        perror("dup2");
                        exit(1);
                    }
                } 
                else 
                {
                    if (dup2(capture_pipe[1], STDOUT_FILENO) < 0) 
                    {
                        perror("dup2");
                        exit(1);
                    }
                    if (dup2(capture_pipe[1], STDERR_FILENO) < 0) 
                    {
                        perror("dup2");
                        exit(1);
                    }
                }

                // Close all pipe fds in child
                for (int j = 0; j < cmd_count - 1; j++) 
                {
                    close(pipefds[j][0]);
                    close(pipefds[j][1]);
                }

                close(capture_pipe[0]);
                close(capture_pipe[1]);

                if (chdir(tab->cwd) == -1) 
                {
                    perror("chdir");
                    exit(1);
                }

                int argc = 0;
                while (cmd_args[i][argc] != NULL) argc++;
                if (handle_redirection(argc, argv) < 0)
                    exit(1);

                execvp(cmd_args[i][0], cmd_args[i]);
                fprintf(stderr, "terminator: %s: command not found\n", cmd_args[i][0]);
                exit(127);
            }
        }

        // Parent process
        for (int i = 0; i < cmd_count - 1; i++) 
        {
            close(pipefds[i][0]);
            close(pipefds[i][1]);
        }

        close(capture_pipe[1]); // Close write end so read() unblocks on EOF

        tab->out_fd = capture_pipe[0];
        tab->running = 1;

        char buffer[4096];
        ssize_t bytes_read;
        while ((bytes_read = read(tab->out_fd, buffer, sizeof(buffer) - 1)) > 0) 
        {
            buffer[bytes_read] = '\0';
            tabs_add_output(tab, buffer);
        }

        close(tab->out_fd);
        tab->out_fd = -1;
        tab->running = 0;

        int last_status = 0;
        int wait_failed = 0;

        for (int i = 0; i < cmd_count; i++) {
            int child_status;
            pid_t result;

            do {
                result = waitpid(pids[i], &child_status, 0);
            } while (result < 0 && errno == EINTR);

            if (result < 0) {
                perror("waitpid");
                wait_failed = 1;
                continue;
            }

            if (i == cmd_count - 1) 
            {
                if (WIFEXITED(child_status)) 
                {
                    last_status = WEXITSTATUS(child_status);
                } 
                else if (WIFSIGNALED(child_status)) 
                {
                    last_status = 128 + WTERMSIG(child_status);
                } 
                else 
                {
                    last_status = 1;
                }
            }
        }

        tab->pid = -1;
        tab->running = 0;

        if (wait_failed) 
        {
            tab->last_status = 1;
            return -1;
        }

        tab->last_status = last_status;
        return tab->last_status;
    }
}