#define _GNU_SOURCE

#include "ai_bridge.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <stdint.h>

static pid_t ai_pid = -1;
static FILE *ai_input = NULL;
static FILE *ai_output = NULL;

/* Escape user text so it can safely be embedded in a JSON string. */
static char *json_escape(const char *text)
{
    size_t length = strlen(text);

    if (length > (SIZE_MAX - 1) / 6)
        return NULL;

    char *escaped = malloc(length * 6 + 1);

    if (escaped == NULL)
        return NULL;

    char *out = escaped;

    for (const unsigned char *p = (const unsigned char *)text; *p; p++)
    {
        switch (*p)
        {
            case '"':  *out++ = '\\'; *out++ = '"';  break;
            case '\\': *out++ = '\\'; *out++ = '\\'; break;
            case '\n': *out++ = '\\'; *out++ = 'n';  break;
            case '\r': *out++ = '\\'; *out++ = 'r';  break;
            case '\t': *out++ = '\\'; *out++ = 't';  break;

            default:
                if (*p < 0x20)
                {
                    sprintf(out, "\\u%04x", *p);
                    out += 6;
                }
                else
                {
                    *out++ = (char)*p;
                }
        }
    }

    *out = '\0';
    return escaped;
}


/* Start the Python AI service. Call once in the persistent shell process. */
int ai_bridge_start(const char *project_root)
{
    if (ai_pid > 0)
        return 0;

    if (project_root == NULL)
    {
        fprintf(stderr, "terminator: AI: project root is missing\n");
        return -1;
    }

    char root[PATH_MAX];
    char script[PATH_MAX];

    if (realpath(project_root, root) == NULL)
    {
        fprintf(stderr, "terminator: AI: cannot resolve project root: %s\n",
                strerror(errno));
        return -1;
    }

    int written = snprintf(script, sizeof(script),
                           "%s/terminator_ai/ai.py", root);

    if (written < 0 || (size_t)written >= sizeof(script))
    {
        fprintf(stderr, "terminator: AI: Python script path is too long\n");
        return -1;
    }

    int to_child[2];
    int from_child[2];

    if (pipe(to_child) == -1)
    {
        perror("terminator: AI: pipe");
        return -1;
    }

    if (pipe(from_child) == -1)
    {
        perror("terminator: AI: pipe");
        close(to_child[0]);
        close(to_child[1]);
        return -1;
    }

    pid_t pid = fork();

    if (pid == -1)
    {
        perror("terminator: AI: fork");
        close(to_child[0]);
        close(to_child[1]);
        close(from_child[0]);
        close(from_child[1]);
        return -1;
    }

    if (pid == 0)
    {
        /* Child: Python service. */

        close(to_child[1]);
        close(from_child[0]);

        if (dup2(to_child[0], STDIN_FILENO) == -1 ||
            dup2(from_child[1], STDOUT_FILENO) == -1)
        {
            _exit(127);
        }

        close(to_child[0]);
        close(from_child[1]);

        /* Keep Python's diagnostics away from the JSON response stream. */
        setenv("PYTHONUNBUFFERED", "1", 1);

        if (chdir(root) == -1)
            _exit(127);

        execlp("python3", "python3", script, (char *)NULL);

        perror("terminator: AI: cannot start Python");
        _exit(127);
    }

    /* Parent: C shell. */

    close(to_child[0]);
    close(from_child[1]);

    /*
     * Ignore SIGPIPE so a dead Python process does not terminate
     * the entire Terminator process when a request is written.
     */
    signal(SIGPIPE, SIG_IGN);

    ai_input = fdopen(to_child[1], "w");
    ai_output = fdopen(from_child[0], "r");

    if (ai_input == NULL || ai_output == NULL)
    {
        perror("terminator: AI: fdopen");

        if (ai_input != NULL)
            fclose(ai_input);
        else
            close(to_child[1]);

        if (ai_output != NULL)
            fclose(ai_output);
        else
            close(from_child[0]);

        kill(pid, SIGTERM);
        waitpid(pid, NULL, 0);
        return -1;
    }

    setvbuf(ai_input, NULL, _IOLBF, 0);

    ai_pid = pid;

    return 0;
}


/* Send one request and receive one JSON response. */
char *ai_bridge_request(const char *request)
{
    if (ai_pid <= 0 || ai_input == NULL || ai_output == NULL)
    {
        fprintf(stderr, "terminator: AI service is not running\n");
        return NULL;
    }

    if (request == NULL || request[0] == '\0')
        return NULL;

    char *escaped = json_escape(request);

    if (escaped == NULL)
        return NULL;

    if (fprintf(ai_input,
                "{\"action\":\"suggest\",\"request\":\"%s\"}\n",
                escaped) < 0 || fflush(ai_input) == EOF)
    {
        free(escaped);
        fprintf(stderr, "terminator: AI: failed to send request\n");
        return NULL;
    }

    free(escaped);

    char *response = NULL;
    size_t capacity = 0;

    ssize_t length = getline(&response, &capacity, ai_output);

    if (length < 0)
    {
        free(response);
        fprintf(stderr, "terminator: AI: failed to receive response\n");
        return NULL;
    }

    /* Remove the trailing newline from the JSON response. */
    while (length > 0 &&
           (response[length - 1] == '\n' || response[length - 1] == '\r'))
    {
        response[--length] = '\0';
    }

    return response;
}


/* Stop the Python service during shell shutdown. */
void ai_bridge_stop(void)
{
    if (ai_input != NULL)
    {
        fclose(ai_input);
        ai_input = NULL;
    }

    if (ai_output != NULL)
    {
        fclose(ai_output);
        ai_output = NULL;
    }

    if (ai_pid > 0)
    {
        kill(ai_pid, SIGTERM);
        waitpid(ai_pid, NULL, 0);
        ai_pid = -1;
    }
}
