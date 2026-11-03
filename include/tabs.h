#ifndef TABS_H
#define TABS_H

#include <limits.h>
#include <pthread.h>
#include <sys/types.h>

#include "config.h"
#include "history.h"

struct Shell;

typedef enum
{
    THREAD_MODE,
    PROCESS_MODE

} ExecutionMode;

typedef enum
{
    INPUT_NORMAL,
    INPUT_SEARCH,       /* Ctrl+R: typing the search term */
    INPUT_CHOOSE        /* Tab: choosing one of the listed file names */

} InputMode;

typedef struct
{
    char *text;
    int length;
    int capacity;

} OutputLine;

typedef struct
{
    /* how the GUI talks to this tab's shell */
    ExecutionMode mode;
    int to_shell_fd;
    int from_shell_fd;
    pthread_t thread_id;            /* thread mode */
    pid_t process_id;               /* process mode */
    struct Shell *shell;            /* thread mode: the shell the thread runs */
    History *history;

    /* what is shown: the last line is the one output is added to */
    OutputLine *lines;
    int line_count;
    int line_capacity;
    int column;
    int escape_state;
    int scroll_offset;              /* rows scrolled up from the bottom */

    /* the command being typed */
    char input[MAX_INPUT_SIZE];
    int input_length;
    int cursor;
    char *pending;                  /* earlier lines of a command that is not finished */
    int busy;                       /* a command is running */
    char cwd[PATH_MAX];

    /* history browsing, search and completion */
    char saved_input[MAX_INPUT_SIZE];
    int history_steps;              /* 0 = not browsing */
    InputMode input_mode;
    char search_term[256];
    int search_length;
    char **choices;
    int choice_count;
    int choice_start;
    int choice_number;

} Tab;

typedef struct
{
    Tab *tabs[MAX_TABS];
    int count;
    int active_index;
    ExecutionMode mode;
    History *history;

} TabManager;

void tabs_init(TabManager *manager, ExecutionMode mode, History *history);
int tabs_create(TabManager *manager);
void tabs_close(TabManager *manager, int index);
void tabs_cleanup(TabManager *manager);

Tab *tabs_get_active(TabManager *manager);

/* messages to and from the shell of a tab */
int tabs_send(Tab *tab, char type, const char *data, int length);
int tabs_receive(Tab *tab);         /* 0 = ok, 1 = the shell exited, -1 = the shell is gone */

/* text in the output area */
void tab_append_text(Tab *tab, const char *text, int length);
void tab_print_line(Tab *tab, const char *text);
void tab_clear_output(Tab *tab);

#endif
