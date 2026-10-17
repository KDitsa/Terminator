#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "builtins.h"
#include "tabs.h"

static int builtin_cd(Tab *tab, char **argv) 
{
    if (argv[1] == NULL) 
    {
        const char *home = getenv("HOME");
        if (home == NULL) 
        {
            tabs_add_output(tab, "cd: HOME not set\n");
            return 1;
        }
        if (chdir(home) == -1) 
        {
            tabs_add_output(tab, "cd: failed to change directory\n");
            return 1;
        }
    } 
    else 
    {
        if (chdir(argv[1]) == -1) 
        {
            char err[PATH_MAX + 64];
            snprintf(err, sizeof(err), "cd: %s: No such file or directory\n", argv[1]);
            tabs_add_output(tab, err);
            return 1;
        }
    }

    if (getcwd(tab->cwd, sizeof(tab->cwd)) == NULL) 
    {
        tabs_add_output(tab, "cd: unable to determine current directory\n");
        return 1;
    }
    return 0;
}

static int builtin_exit(Tab *tab, char **argv) 
{
    // Suppress unused parameter warning
    (void)tab;
    (void)argv;

    // Close the current tab instead of abrupt termination if multiple tabs exist
    tabs_close(tabs_current_index()); 
    if (tabs_count() == 0) {
        exit(0);
    }
    return 0;
}

int builtin_execute(Tab *tab, char **argv) 
{
    if (tab == NULL || argv == NULL || argv[0] == NULL)
        return 0;

    if (strcmp(argv[0], "cd") == 0) {
        builtin_cd(tab, argv);
        return 1;
    }

    if (strcmp(argv[0], "exit") == 0) {
        builtin_exit(tab, argv);
        return 1;
    }

    return 0;
}