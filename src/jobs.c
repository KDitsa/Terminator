#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <errno.h>
#include <sys/wait.h>

#include "shell.h"

Job *job_create(Shell *shell, const char *text, int process_count)
{
    int slot = 0;

    while (slot < MAX_JOBS && shell->jobs[slot] != NULL)
        slot++;

    if (slot == MAX_JOBS)
        return NULL;

    Job *job = calloc(1, sizeof(Job));

    job->processes = calloc((size_t)process_count, sizeof(Process));
    job->process_count = process_count;
    job->state = JOB_RUNNING;
    job->output_fd = -1;
    job->error_fd = -1;
    job->stdin_fd = -1;
    job->text = strdup(text);

    shell->jobs[slot] = job;

    return job;
}


void job_free(Shell *shell, Job *job)
{
    for (int i = 0; i < MAX_JOBS; i++)
        if (shell->jobs[i] == job)
            shell->jobs[i] = NULL;

    if (job->output_fd >= 0)
        close(job->output_fd);

    if (job->error_fd >= 0)
        close(job->error_fd);

    if (job->stdin_fd >= 0)
        close(job->stdin_fd);

    free(job->processes);
    free(job->captured);
    free(job->text);
    free(job);
}


/* The number a job gets when it is stopped or sent to the background. */
static int next_job_number(Shell *shell)
{
    int highest = 0;

    for (int i = 0; i < MAX_JOBS; i++)
        if (shell->jobs[i] != NULL && shell->jobs[i]->number > highest)
            highest = shell->jobs[i]->number;

    return highest + 1;
}


/* resume a stopped job or process */
void job_continue(Job *job)
{
    kill(-job->pgid, SIGCONT);

    for (int i = 0; i < job->process_count; i++)
        if (job->processes[i].state == JOB_STOPPED)
            job->processes[i].state = JOB_RUNNING;

    job->state = JOB_RUNNING;
}


/* %n, n, %%, %+ and %- (empty means the current job). */
Job *job_find(Shell *shell, const char *spec)
{
    Job *newest = NULL;
    Job *second = NULL;

    for (int i = 0; i < MAX_JOBS; i++)
    {
        Job *job = shell->jobs[i];

        if (job == NULL || job->number == 0)
            continue;

        if (newest == NULL || job->number > newest->number)
        {
            second = newest;
            newest = job;
        }
        else if (second == NULL || job->number > second->number)
            second = job;
    }

    if (spec == NULL || strcmp(spec, "%") == 0 || strcmp(spec, "%%") == 0 || strcmp(spec, "%+") == 0)
        return newest;

    if (strcmp(spec, "%-") == 0)
        return second;

    if (spec[0] == '%')
        spec++;

    int number = atoi(spec);

    for (int i = 0; i < MAX_JOBS; i++)
        if (shell->jobs[i] != NULL && shell->jobs[i]->number == number && number > 0)
            return shell->jobs[i];

    return NULL;
}


/* Collect the state changes of the job's processes without waiting. */
static void reap_job(Job *job)
{
    int status;
    pid_t pid;

    if (job->state == JOB_DONE)
        return;

    while ((pid = waitpid(-job->pgid, &status, WNOHANG | WUNTRACED)) > 0)
    {
        for (int i = 0; i < job->process_count; i++)
        {
            Process *process = &job->processes[i];

            if (process->pid != pid)
                continue;

            if (WIFSTOPPED(status))
                process->state = JOB_STOPPED;
            else
            {
                process->state = JOB_DONE;
                process->status = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
            }
        }
    }

    int running = 0;
    int done = 0;

    for (int i = 0; i < job->process_count; i++)
    {
        if (job->processes[i].state == JOB_RUNNING)
            running++;
        else if (job->processes[i].state == JOB_DONE)
            done++;
    }

    if (done == job->process_count)
    {
        job->state = JOB_DONE;
        job->status = job->processes[job->process_count - 1].status;
    }
    else if (running == 0)
        job->state = JOB_STOPPED;
    else
        job->state = JOB_RUNNING;
}


/* Read what is available on one output pipe of a job. */
static void read_job_output(Shell *shell, Job *job, int *fd)
{
    char buffer[4096];
    ssize_t bytes = read(*fd, buffer, sizeof(buffer));

    if (bytes > 0)
    {
        /* $( ) keeps stdout (the first pipe) and shows stderr. Everything else is shown. */
        if (job->capture && fd == &job->output_fd)
        {
            job->captured = realloc(job->captured, (size_t)job->captured_length + (size_t)bytes + 1);
            memcpy(job->captured + job->captured_length, buffer, (size_t)bytes);
            job->captured_length += (int)bytes;
            job->captured[job->captured_length] = '\0';
        }
        else
            shell_write(shell, 1, buffer, (int)bytes);
    }
    else if (bytes == 0 || (errno != EAGAIN && errno != EINTR))
    {
        close(*fd);
        *fd = -1;
    }
}


/* Read whatever is left on the pipes of a finished job. */
static void drain_job_output(Shell *shell, Job *job)
{
    int *pipes[2] = { &job->output_fd, &job->error_fd };

    for (int k = 0; k < 2; k++)
    {
        while (*pipes[k] >= 0)
        {
            struct pollfd check = { *pipes[k], POLLIN, 0 };

            /* stop when nothing more can be read right now */
            if (poll(&check, 1, 0) <= 0)
                break;

            read_job_output(shell, job, pipes[k]);
        }
    }
}


/* Wait for the next thing that can happen in this tab (a message from the GUI, output of a job,
   a child that stopped or ended) and handle it. poll() sleeps, so nothing is busy-waiting. */
void service_events(Shell *shell, int timeout_ms)
{
    struct pollfd fds[1 + 2 * MAX_JOBS];
    int *fd_owners[1 + 2 * MAX_JOBS];
    Job *job_owners[1 + 2 * MAX_JOBS];
    int count = 0;

    if (shell->from_gui_fd >= 0)
    {
        fds[count].fd = shell->from_gui_fd;
        fds[count].events = POLLIN;
        fd_owners[count] = NULL;
        job_owners[count] = NULL;
        count++;
    }

    for (int i = 0; i < MAX_JOBS; i++)
    {
        Job *job = shell->jobs[i];

        if (job == NULL)
            continue;

        int *pipes[2] = { &job->output_fd, &job->error_fd };

        for (int k = 0; k < 2; k++)
        {
            if (*pipes[k] < 0)
                continue;

            fds[count].fd = *pipes[k];
            fds[count].events = POLLIN;
            fd_owners[count] = pipes[k];
            job_owners[count] = job;
            count++;
        }
    }

    for (int i = 0; i < count; i++)
        fds[i].revents = 0;

    poll(fds, (nfds_t)count, timeout_ms);

    for (int i = 0; i < count; i++)
    {
        /*
        POLLIN:	    Data is available to read
        POLLHUP:	The other end of the pipe has closed its connection
        POLLERR:	An error occurred on the descriptor
        */
        if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR)))
            continue;

        if (fd_owners[i] == NULL)
            shell_handle_message(shell);
        else if (*fd_owners[i] >= 0)
            read_job_output(shell, job_owners[i], fd_owners[i]);
    }

    /* children that stopped or finished */
    for (int i = 0; i < MAX_JOBS; i++)
    {
        Job *job = shell->jobs[i];

        if (job == NULL)
            continue;

        reap_job(job);

        /* a background job that finished: show its last output and report it */
        if (job->state == JOB_DONE && job->background)
        {
            drain_job_output(shell, job);

            if (job->number > 0)
            {
                if (job->status == 0)
                    shell_say(shell, 1, "[%d]+ Done %s\n", job->number, job->text);
                else
                    shell_say(shell, 1, "[%d]+ Exit %d %s\n", job->number, job->status, job->text);
            }

            job_free(shell, job);
        }
    }
}


/* Wait until the job ends or is stopped with Ctrl+Z. The exit status is returned. */
int job_wait_foreground(Shell *shell, Job *job)
{
    shell->foreground = job;
    job->background = 0;

    while (job->state == JOB_RUNNING && !shell->quit)
        service_events(shell, 20);

    shell->foreground = NULL;

    if (shell->quit)
    {
        kill(-job->pgid, SIGKILL);
        return 137;
    }

    drain_job_output(shell, job);

    if (job->state == JOB_STOPPED)
    {
        /* it now lives in the background list and keeps being serviced */
        job->background = 1;

        if (job->number == 0)
            job->number = next_job_number(shell);

        shell_say(shell, 1, "[%d]+ Stopped %s\n", job->number, job->text);

        return 128 + SIGTSTP;
    }

    return job->status;
}


/* Give a background job a number and print "[1] pid". */
void job_announce_background(Shell *shell, Job *job)
{
    job->background = 1;
    job->number = next_job_number(shell);

    shell_say(shell, 1, "[%d] %d\n", job->number, (int)job->pgid);
}


void jobs_kill_all(Shell *shell)
{
    for (int i = 0; i < MAX_JOBS; i++)
    {
        Job *job = shell->jobs[i];

        if (job == NULL)
            continue;

        kill(-job->pgid, SIGKILL);

        for (int k = 0; k < job->process_count; k++)
            waitpid(job->processes[k].pid, NULL, 0);

        job_free(shell, job);
    }
}
