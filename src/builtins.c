#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <limits.h>
#include <sys/stat.h>
#include <cjson/cJSON.h>

#include "shell.h"
#include "ai_bridge.h"

static const char *builtin_names[] ={"ai", "cd", "exit", "jobs", "fg", "bg", 
    "source", ".", "export", "history", "shift", 
    "[", "test", "true", "false", ":", NULL
};


int builtin_exists(const char *name)
{
    for (int i = 0; builtin_names[i] != NULL; i++)
        if (strcmp(builtin_names[i], name) == 0)
            return 1;

    return 0;
}


/* --------- ai ----------*/



static int builtin_ai(Shell *shell, char **argv, int argc)
{
    (void)argv;
    (void)argc;

    shell_say(shell, 1, "\n  What would you like me to do?\n");
    shell_say(shell, 1, "  Requirement: ");

    /*
     * Wait for input from the Terminator GUI.
     * service_events() processes MSG_INPUT and fills pending_line.
     */
    while (shell->pending_line == NULL && !shell->quit)
        service_events(shell, 100);

    if (shell->quit)
        return 1;

    char *requirement = shell->pending_line;
    shell->pending_line = NULL;

    if (requirement == NULL || requirement[0] == '\0')
    {
        free(requirement);
        shell_say(shell, 2, "terminator: ai: empty requirement\n");
        return 1;
    }

    shell_say(shell, 1, "\n  Thinking...\n");

    char *response = ai_bridge_request(requirement);
    free(requirement);

    if (response == NULL)
    {
        shell_say(shell, 2,
            "terminator: ai: failed to get response from AI service\n");
        return 1;
    }

    cJSON *root = cJSON_Parse(response);
    free(response);

    if (root == NULL)
    {
        shell_say(shell, 2, "terminator: invalid AI response\n");
        return 1;
    }

    cJSON *scores = cJSON_GetObjectItemCaseSensitive(root, "model_scores");
    cJSON *flags = cJSON_GetObjectItemCaseSensitive(root, "safety_flags");

    cJSON *score;
    const char *labels[] = {"LOW", "MEDIUM", "HIGH"};

    #define GET_STRING(obj, key) \
        (cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, key)) ? \
         cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, key)) : "")

    #define GET_BOOL(obj, key) \
        cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(obj, key))

    shell_say(shell, 1,
        "\n"
        "  ------------------------------------------\n"
        "          TERMINATOR AI ASSISTANT\n"
        "  ------------------------------------------\n\n"
        "  YOUR REQUEST\n"
        "  ------------------------------------------\n"
        "  %s\n\n"
        "  SUGGESTED COMMAND\n"
        "  ------------------------------------------\n"
        "  $ %s\n\n"
        "  RISK ASSESSMENT\n"
        "  ------------------------------------------\n"
        "  Predicted Risk : %s\n"
        "  Adjusted Risk  : %s\n\n",
        GET_STRING(root, "request"),
        GET_STRING(root, "command"),
        GET_STRING(root, "predicted_risk"),
        GET_STRING(root, "adjusted_risk")
    );

    shell_say(shell, 1,
        "  CLASSIFIER CONFIDENCE\n"
        "  ------------------------------------------\n");

    for (int i = 0; i < 3; i++)
    {
        score = cJSON_GetObjectItemCaseSensitive(scores, labels[i]);

        if (cJSON_IsNumber(score))
            shell_say(shell, 1, "  %-8s %6.2f%%\n",
                labels[i], score->valuedouble * 100.0);
    }

    shell_say(shell, 1,
        "\n  SAFETY ANALYSIS\n"
        "  ------------------------------------------\n");

    if (cJSON_IsArray(flags) && cJSON_GetArraySize(flags) > 0)
    {
        cJSON *flag;

        cJSON_ArrayForEach(flag, flags)
        {
            if (cJSON_IsString(flag))
                shell_say(shell, 1, "  - %s\n",
                    cJSON_GetStringValue(flag));
        }
    }
    else
    {
        shell_say(shell, 1,
            "  No configured safety patterns detected.\n");
    }

    shell_say(shell, 1,
        "\n  EXECUTION STATUS\n"
        "  ------------------------------------------\n"
        "  Approval Required : %s\n"
        "  Executed          : %s\n\n"
        "  NOTE: The command has not been executed.\n"
        "  Review before approving.\n\n",
        GET_BOOL(root, "requires_approval") ? "YES" : "NO",
        GET_BOOL(root, "executed") ? "YES" : "NO"
    );

    cJSON_Delete(root);

    #undef GET_STRING
    #undef GET_BOOL

    return 0;
}



/* ---------- cd ---------- */

static int builtin_cd(Shell *shell, char **argv, int argc)
{
    const char *target = argc > 1 ? argv[1] : shell_get_variable(shell, "HOME");
    char path[PATH_MAX];
    char resolved[PATH_MAX];
    struct stat info;

    if (argc > 2)
    {
        shell_say(shell, 2, "terminator: cd: too many arguments\n");
        return 1;
    }

    if (target == NULL)
    {
        shell_say(shell, 2, "terminator: cd: HOME is not set\n");
        return 1;
    }

    if (strcmp(target, "-") == 0)
    {
        target = shell_get_variable(shell, "OLDPWD");

        if (target == NULL)
        {
            shell_say(shell, 2, "terminator: cd: OLDPWD is not set\n");
            return 1;
        }

        shell_say(shell, 1, "%s\n", target);
    }

    shell_make_absolute(shell, target, path, sizeof(path));

    if (realpath(path, resolved) == NULL)
    {
        shell_say(shell, 2, "terminator: cd: %s: %s\n", argc > 1 ? argv[1] : target, strerror(errno));
        return 1;
    }

    if (stat(resolved, &info) == -1 || !S_ISDIR(info.st_mode))
    {
        shell_say(shell, 2, "terminator: cd: %s: Not a directory\n", target);
        return 1;
    }

    shell_set_variable(shell, "OLDPWD", shell->cwd, 1);
    snprintf(shell->cwd, sizeof(shell->cwd), "%s", resolved);
    shell_set_variable(shell, "PWD", shell->cwd, 1);

    return 0;
}


/* ---------- exit, export, shift, history ---------- */

static int builtin_exit(Shell *shell, char **argv, int argc)
{
    int status = shell->last_status;

    if (argc > 1)
    {
        char *end;

        status = (int)strtol(argv[1], &end, 10);

        if (*end != '\0')
        {
            shell_say(shell, 2, "terminator: exit: %s: numeric argument required\n", argv[1]);
            status = 2;
        }
    }

    shell->exit_requested = 1;

    return status & 255;
}


static int builtin_export(Shell *shell, char **argv, int argc)
{
    for (int i = 1; i < argc; i++)
    {
        char *equals = strchr(argv[i], '=');

        if (equals != NULL)
        {
            *equals = '\0';
            shell_set_variable(shell, argv[i], equals + 1, 1);
        }
        else
        {
            const char *value = shell_get_variable(shell, argv[i]);

            shell_set_variable(shell, argv[i], value != NULL ? value : "", 1);
        }
    }

    return 0;
}


static int builtin_shift(Shell *shell, char **argv, int argc)
{
    int amount = argc > 1 ? atoi(argv[1]) : 1;

    if (amount < 0 || amount > shell->argument_count - 1)
    {
        shell_say(shell, 2, "terminator: shift: shift count out of range\n");
        return 1;
    }

    for (int i = 1; i <= amount; i++)
        free(shell->arguments[i]);

    for (int i = 1; i + amount < shell->argument_count; i++)
        shell->arguments[i] = shell->arguments[i + amount];

    shell->argument_count -= amount;

    return 0;
}


static int builtin_history(Shell *shell, char **argv, int argc)
{
    int how_many = argc > 1 ? atoi(argv[1]) : HISTORY_SHOWN;

    if (how_many <= 0 || how_many > HISTORY_SHOWN)
        how_many = HISTORY_SHOWN;

    char *text = history_format_recent(shell->history, how_many);

    if (text != NULL)
    {
        shell_write(shell, 1, text, (int)strlen(text));
        free(text);
    }

    return 0;
}


/* ---------- jobs, fg, bg ---------- */

static int builtin_jobs(Shell *shell)
{
    Job *current = job_find(shell, "%+");
    Job *previous = job_find(shell, "%-");

    for (int number = 1; number < 10000; number++)
    {
        char spec[16];

        snprintf(spec, sizeof(spec), "%d", number);

        Job *job = job_find(shell, spec);

        if (job == NULL)
        {
            /* stop after the highest number */
            int more = 0;

            for (int i = 0; i < MAX_JOBS; i++)
                if (shell->jobs[i] != NULL && shell->jobs[i]->number > number)
                    more = 1;

            if (!more)
                break;

            continue;
        }

        shell_say(shell, 1, "[%d]%c %s %s%s\n", job->number,
                  job == current ? '+' : (job == previous ? '-' : ' '),
                  job->state == JOB_STOPPED ? "Stopped" : "Running",
                  job->text, job->state == JOB_STOPPED ? "" : " &");
    }

    return 0;
}


static int builtin_fg(Shell *shell, char **argv, int argc)
{
    Job *job = job_find(shell, argc > 1 ? argv[1] : NULL);

    if (job == NULL)
    {
        shell_say(shell, 2, "terminator: fg: %s: no such job\n", argc > 1 ? argv[1] : "current");
        return 1;
    }

    shell_say(shell, 1, "%s\n", job->text);

    if (job->state == JOB_STOPPED)
        job_continue(job);

    int status = job_wait_foreground(shell, job);

    if (job->state == JOB_DONE)
        job_free(shell, job);

    return status;
}


static int builtin_bg(Shell *shell, char **argv, int argc)
{
    Job *job = job_find(shell, argc > 1 ? argv[1] : NULL);

    if (job == NULL)
    {
        shell_say(shell, 2, "terminator: bg: %s: no such job\n", argc > 1 ? argv[1] : "current");
        return 1;
    }

    if (job->state != JOB_STOPPED)
    {
        shell_say(shell, 2, "terminator: bg: job %d is already running\n", job->number);
        return 1;
    }

    /* a background job cannot read the keyboard */
    if (job->stdin_fd >= 0)
    {
        close(job->stdin_fd);
        job->stdin_fd = -1;
    }

    job->background = 1;
    job_continue(job);
    shell_say(shell, 1, "[%d]+ %s &\n", job->number, job->text);

    return 0;
}


/* ---------- source ---------- */

static int builtin_source(Shell *shell, char **argv, int argc)
{
    char path[PATH_MAX];

    if (argc < 2)
    {
        shell_say(shell, 2, "terminator: %s: filename argument required\n", argv[0]);
        return 2;
    }

    snprintf(path, sizeof(path), "%s", argv[1]);

    /* a name without / is also searched in PATH, like bash does */
    if (strchr(argv[1], '/') == NULL)
    {
        char full[PATH_MAX];
        struct stat info;

        shell_make_absolute(shell, argv[1], full, sizeof(full));

        if (stat(full, &info) == -1 && shell_get_variable(shell, "PATH") != NULL)
        {
            char *paths = strdup(shell_get_variable(shell, "PATH"));
            char *save = NULL;

            for (char *directory = strtok_r(paths, ":", &save); directory != NULL; directory = strtok_r(NULL, ":", &save))
            {
                snprintf(full, sizeof(full), "%s/%s", directory, argv[1]);

                if (stat(full, &info) == 0)
                {
                    snprintf(path, sizeof(path), "%s", full);
                    break;
                }
            }

            free(paths);
        }
    }

    int status = run_script_file(shell, path, argc > 2 ? argv + 1 : NULL, argc - 1);

    /* exit inside a sourced file ends only the file */
    shell->exit_requested = 0;

    return status;
}


/* ---------- test and [ ---------- */

/* Returns 0 for true, 1 for false and 2 for an error. */
static int test_primary(Shell *shell, char **args, int count)
{
    char path[PATH_MAX];
    struct stat info;

    if (count > 0 && strcmp(args[0], "!") == 0)
    {
        int result = test_primary(shell, args + 1, count - 1);

        return result == 2 ? 2 : !result;
    }

    if (count == 0)
        return 1;

    if (count == 1)
        return args[0][0] != '\0' ? 0 : 1;

    if (count == 2)
    {
        const char *operator = args[0];
        const char *value = args[1];

        shell_make_absolute(shell, value, path, sizeof(path));

        if (strcmp(operator, "-n") == 0)
            return value[0] != '\0' ? 0 : 1;
        if (strcmp(operator, "-z") == 0)
            return value[0] == '\0' ? 0 : 1;
        if (strcmp(operator, "-e") == 0)
            return stat(path, &info) == 0 ? 0 : 1;
        if (strcmp(operator, "-f") == 0)
            return stat(path, &info) == 0 && S_ISREG(info.st_mode) ? 0 : 1;
        if (strcmp(operator, "-d") == 0)
            return stat(path, &info) == 0 && S_ISDIR(info.st_mode) ? 0 : 1;
        if (strcmp(operator, "-s") == 0)
            return stat(path, &info) == 0 && info.st_size > 0 ? 0 : 1;
        if (strcmp(operator, "-L") == 0 || strcmp(operator, "-h") == 0)
            return lstat(path, &info) == 0 && S_ISLNK(info.st_mode) ? 0 : 1;
        if (strcmp(operator, "-r") == 0)
            return access(path, R_OK) == 0 ? 0 : 1;
        if (strcmp(operator, "-w") == 0)
            return access(path, W_OK) == 0 ? 0 : 1;
        if (strcmp(operator, "-x") == 0)
            return access(path, X_OK) == 0 ? 0 : 1;

        shell_say(shell, 2, "terminator: [: %s: unary operator expected\n", operator);
        return 2;
    }

    if (count == 3)
    {
        const char *left = args[0];
        const char *operator = args[1];
        const char *right = args[2];

        if (strcmp(operator, "=") == 0 || strcmp(operator, "==") == 0)
            return strcmp(left, right) == 0 ? 0 : 1;
        if (strcmp(operator, "!=") == 0)
            return strcmp(left, right) != 0 ? 0 : 1;

        if (strcmp(operator, "-eq") == 0 || strcmp(operator, "-ne") == 0 ||
            strcmp(operator, "-lt") == 0 || strcmp(operator, "-le") == 0 ||
            strcmp(operator, "-gt") == 0 || strcmp(operator, "-ge") == 0)
        {
            char *left_end;
            char *right_end;
            long a = strtol(left, &left_end, 10);
            long b = strtol(right, &right_end, 10);

            if (left[0] == '\0' || right[0] == '\0' || *left_end != '\0' || *right_end != '\0')
            {
                shell_say(shell, 2, "terminator: [: integer expression expected\n");
                return 2;
            }

            int result = 0;

            if (strcmp(operator, "-eq") == 0) result = a == b;
            if (strcmp(operator, "-ne") == 0) result = a != b;
            if (strcmp(operator, "-lt") == 0) result = a < b;
            if (strcmp(operator, "-le") == 0) result = a <= b;
            if (strcmp(operator, "-gt") == 0) result = a > b;
            if (strcmp(operator, "-ge") == 0) result = a >= b;

            return result ? 0 : 1;
        }

        shell_say(shell, 2, "terminator: [: %s: binary operator expected\n", operator);
        return 2;
    }

    shell_say(shell, 2, "terminator: [: too many arguments\n");
    return 2;
}


/* -o (or) and -a (and) join several tests. */
static int test_expression(Shell *shell, char **args, int count)
{
    if (count > 3)
    {
        const char *joiners[2] = { "-o", "-a" };

        for (int j = 0; j < 2; j++)
        {
            for (int k = 1; k < count - 1; k++)
            {
                if (strcmp(args[k], joiners[j]) != 0)
                    continue;

                int left = test_expression(shell, args, k);
                int right = test_expression(shell, args + k + 1, count - k - 1);

                if (left == 2 || right == 2)
                    return 2;

                if (j == 0)
                    return (left == 0 || right == 0) ? 0 : 1;

                return (left == 0 && right == 0) ? 0 : 1;
            }
        }
    }

    return test_primary(shell, args, count);
}


static int builtin_test(Shell *shell, char **argv, int argc)
{
    if (strcmp(argv[0], "[") == 0)
    {
        if (strcmp(argv[argc - 1], "]") != 0)
        {
            shell_say(shell, 2, "terminator: [: missing `]'\n");
            return 2;
        }

        return test_expression(shell, argv + 1, argc - 2);
    }

    return test_expression(shell, argv + 1, argc - 1);
}


int builtin_run(Shell *shell, char **argv, int argc)
{
    const char *name = argv[0];

    if (strcmp(name, "ai") == 0)                                return builtin_ai(shell, argv, argc);
    if (strcmp(name, "cd") == 0)                                return builtin_cd(shell, argv, argc);
    if (strcmp(name, "exit") == 0)                              return builtin_exit(shell, argv, argc);
    if (strcmp(name, "jobs") == 0)                              return builtin_jobs(shell);
    if (strcmp(name, "fg") == 0)                                return builtin_fg(shell, argv, argc);
    if (strcmp(name, "bg") == 0)                                return builtin_bg(shell, argv, argc);
    if (strcmp(name, "source") == 0 || strcmp(name, ".") == 0)  return builtin_source(shell, argv, argc);
    if (strcmp(name, "export") == 0)                            return builtin_export(shell, argv, argc);
    if (strcmp(name, "history") == 0)                           return builtin_history(shell, argv, argc);
    if (strcmp(name, "shift") == 0)                             return builtin_shift(shell, argv, argc);
    if (strcmp(name, "[") == 0 || strcmp(name, "test") == 0)    return builtin_test(shell, argv, argc);
    if (strcmp(name, "false") == 0)                             return 1;

    return 0;       /* true and : */
}
