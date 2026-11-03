#include <stdio.h>
#include <string.h>
#include <signal.h>

#include "window.h"
#include "history.h"

int main(int argc, char *argv[])
{
    ExecutionMode mode = THREAD_MODE;

    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "useProcess=True") == 0)
            mode = PROCESS_MODE;
        else
            mode = THREAD_MODE;
    }

    /* Terminator itself must never stop: Ctrl+C and Ctrl+Z in the window are sent
       to the running command by the shell, not to us. */
    signal(SIGINT, SIG_IGN);
    signal(SIGQUIT, SIG_IGN);
    signal(SIGTSTP, SIG_IGN);
    signal(SIGTTIN, SIG_IGN);
    signal(SIGTTOU, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);

    History *history = history_create();

    if (history == NULL)
    {
        fprintf(stderr, "terminator: cannot create the shared history\n");
        return 1;
    }

    return window_run(mode, history);
}
