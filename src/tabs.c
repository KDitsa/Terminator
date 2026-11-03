#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <errno.h>
#include <time.h>
#include <sys/wait.h>

#include "tabs.h"
#include "shell.h"
#include "protocol.h"

/* output text of a tab */
static void add_empty_line(Tab *tab)
{
    if (tab->line_count == MAX_OUTPUT_LINES)
    {
        free(tab->lines[0].text);
        memmove(tab->lines, tab->lines + 1, (size_t)(tab->line_count - 1) * sizeof(OutputLine));
        tab->line_count--;
    }

    if (tab->line_count == tab->line_capacity)
    {
        tab->line_capacity = tab->line_capacity == 0 ? 64 : tab->line_capacity * 2;
        tab->lines = realloc(tab->lines, (size_t)tab->line_capacity * sizeof(OutputLine));
    }

    OutputLine *line = &tab->lines[tab->line_count++];

    line->capacity = 64;
    line->length = 0;
    line->text = malloc((size_t)line->capacity);
    line->text[0] = '\0';
    tab->column = 0;
}


/* Put one character at the writing position of the last line. */
static void put_character(Tab *tab, char c)
{
    OutputLine *line = &tab->lines[tab->line_count - 1];

    if (tab->column < line->length)
    {
        line->text[tab->column++] = c;
        return;
    }

    if (line->length + 2 > line->capacity)
    {
        line->capacity *= 2;
        line->text = realloc(line->text, (size_t)line->capacity);
    }

    line->text[line->length++] = c;
    line->text[line->length] = '\0';
    tab->column = line->length;
}


void tab_append_text(Tab *tab, const char *text, int length)
{
    for (int i = 0; i < length; i++)
    {
        unsigned char c = (unsigned char)text[i];

        /* colour codes and other escape sequences are skipped */
        if (tab->escape_state == 1)
        {
            tab->escape_state = c == '[' ? 2 : (c == ']' ? 3 : 0);
            continue;
        }

        if (tab->escape_state == 2)
        {
            if (c >= 0x40 && c <= 0x7e)
                tab->escape_state = 0;

            continue;
        }

        if (tab->escape_state == 3)
        {
            if (c == 7 || c == 27)
                tab->escape_state = c == 27 ? 1 : 0;

            continue;
        }

        if (c == 27)
            tab->escape_state = 1;
        else if (c == '\n')
            add_empty_line(tab);
        else if (c == '\r')
            tab->column = 0;
        else if (c == '\b')
        {
            if (tab->column > 0)
                tab->column--;
        }
        else if (c == '\t')
        {
            do
                put_character(tab, ' ');
            while (tab->column % 8 != 0);
        }
        else if (c >= 0xC0)
            put_character(tab, '?');        /* the window font cannot draw UTF-8 */
        else if (c >= 0x80)
            continue;
        else if (c >= 32 && c != 127)
            put_character(tab, (char)c);
    }

    tab->scroll_offset = 0;
}


/* Print a whole line. If the last line is not empty a new one is started first. */
void tab_print_line(Tab *tab, const char *text)
{
    if (tab->lines[tab->line_count - 1].length > 0)
        tab_append_text(tab, "\n", 1);

    tab_append_text(tab, text, (int)strlen(text));
    tab_append_text(tab, "\n", 1);
}


void tab_clear_output(Tab *tab)
{
    for (int i = 0; i < tab->line_count; i++)
        free(tab->lines[i].text);

    tab->line_count = 0;
    tab->scroll_offset = 0;
    add_empty_line(tab);
}


/* ---------- tabs ---------- */

void tabs_init(TabManager *manager, ExecutionMode mode, History *history)
{
    memset(manager, 0, sizeof(*manager));
    manager->mode = mode;
    manager->history = history;
}


Tab *tabs_get_active(TabManager *manager)
{
    if (manager->count == 0)
        return NULL;

    return manager->tabs[manager->active_index];
}


static void *thread_entry(void *argument)
{
    shell_run(argument);

    return NULL;
}


int tabs_create(TabManager *manager)
{
    int to_shell[2];
    int from_shell[2];
    char cwd[PATH_MAX];

    if (manager->count == MAX_TABS)
        return -1;

    if (pipe2(to_shell, O_CLOEXEC) == -1)
        return -1;

    if (pipe2(from_shell, O_CLOEXEC) == -1)
    {
        close(to_shell[0]);
        close(to_shell[1]);
        return -1;
    }

    /* a new tab starts in the directory of the tab that is open now */
    Tab *current = tabs_get_active(manager);

    if (current != NULL && current->cwd[0] != '\0')
        snprintf(cwd, sizeof(cwd), "%s", current->cwd);
    else if (getcwd(cwd, sizeof(cwd)) == NULL)
        snprintf(cwd, sizeof(cwd), "/");

    Tab *tab = calloc(1, sizeof(Tab));
    Shell *shell = shell_create(manager->history, to_shell[0], from_shell[1], cwd);

    tab->mode = manager->mode;
    tab->history = manager->history;
    tab->to_shell_fd = to_shell[1];
    tab->from_shell_fd = from_shell[0];
    snprintf(tab->cwd, sizeof(tab->cwd), "%s", cwd);
    add_empty_line(tab);

    if (manager->mode == THREAD_MODE)
    {
        /* the tab is a thread: it shares our memory, the pipes still carry the messages */
        tab->shell = shell;

        if (pthread_create(&tab->thread_id, NULL, thread_entry, shell) != 0)
        {
            tab->shell = NULL;
            shell_destroy(shell);
            close(to_shell[0]);
            close(to_shell[1]);
            close(from_shell[0]);
            close(from_shell[1]);
            free(tab->lines[0].text);
            free(tab->lines);
            free(tab);
            return -1;
        }
    }
    else
    {
        fflush(NULL);

        pid_t pid = fork();

        if (pid == -1)
        {
            shell_destroy(shell);
            close(to_shell[0]);
            close(to_shell[1]);
            close(from_shell[0]);
            close(from_shell[1]);
            free(tab->lines[0].text);
            free(tab->lines);
            free(tab);
            return -1;
        }

        if (pid == 0)
        {
            /* the tab process keeps only its own two pipe ends: not the X11 connection,
               not the pipes of the other tabs */
            for (int fd = 3; fd < 1024; fd++)
                if (fd != to_shell[0] && fd != from_shell[1])
                    close(fd);

            shell_run(shell);
            _exit(0);
        }

        tab->process_id = pid;
        close(to_shell[0]);
        close(from_shell[1]);
        shell_destroy(shell);
    }

    manager->tabs[manager->count] = tab;
    manager->active_index = manager->count;
    manager->count++;

    return 0;
}


int tabs_send(Tab *tab, char type, const char *data, int length)
{
    return protocol_send(tab->to_shell_fd, type, data, length);
}


/* Read one message of the shell and update the tab. */
int tabs_receive(Tab *tab)
{
    Message message;

    if (protocol_receive(tab->from_shell_fd, &message) == -1)
        return -1;

    int result = 0;

    if (message.type == MSG_OUTPUT)
        tab_append_text(tab, message.data, message.length);
    else if (message.type == MSG_DIRECTORY)
        snprintf(tab->cwd, sizeof(tab->cwd), "%s", message.data);
    else if (message.type == MSG_READY)
    {
        tab->busy = 0;

        /* the prompt always starts on a new line */
        if (tab->lines[tab->line_count - 1].length > 0)
            tab_append_text(tab, "\n", 1);
    }
    else if (message.type == MSG_EXIT)
        result = 1;

    free(message.data);

    return result;
}


void tabs_close(TabManager *manager, int index)
{
    Tab *tab = manager->tabs[index];

    tabs_send(tab, MSG_QUIT, NULL, 0);

    /* closing both pipes also wakes up a shell that is blocked while writing */
    close(tab->to_shell_fd);
    close(tab->from_shell_fd);

    if (tab->mode == THREAD_MODE)
    {
        pthread_join(tab->thread_id, NULL);
        close(tab->shell->from_gui_fd);
        close(tab->shell->to_gui_fd);
        shell_destroy(tab->shell);
    }
    else
    {
        /* the shell process ends by itself; if it does not, it is killed after one second */
        for (int tries = 0; tries < 100; tries++)
        {
            if (waitpid(tab->process_id, NULL, WNOHANG) != 0)
                break;

            if (tries == 99)
            {
                kill(tab->process_id, SIGKILL);
                waitpid(tab->process_id, NULL, 0);
            }
            else
            {
                struct timespec pause = { 0, 10000000 };

                nanosleep(&pause, NULL);
            }
        }
    }

    for (int i = 0; i < tab->line_count; i++)
        free(tab->lines[i].text);

    for (int i = 0; i < tab->choice_count; i++)
        free(tab->choices[i]);

    free(tab->lines);
    free(tab->choices);
    free(tab->pending);
    free(tab);

    for (int i = index; i < manager->count - 1; i++)
        manager->tabs[i] = manager->tabs[i + 1];

    manager->count--;

    if (index < manager->active_index)
        manager->active_index--;

    if (manager->active_index >= manager->count)
        manager->active_index = manager->count > 0 ? manager->count - 1 : 0;
}


void tabs_cleanup(TabManager *manager)
{
    while (manager->count > 0)
        tabs_close(manager, manager->count - 1);
}
