#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tabs.h"

static Tab tabs[MAX_TABS];
static int tab_count = 0;
static int current_tab = 0;


void tabs_init(void)
{
    tab_count = 0;
    current_tab = 0;
    memset(tabs, 0, sizeof(tabs));
}


Tab *tabs_create(void)
{
    if (tab_count >= MAX_TABS)
        return NULL;

    Tab *tab = &tabs[tab_count];

    memset(tab, 0, sizeof(Tab));

    tab->lines = NULL;
    tab->line_count = 0;

    tab->input[0] = '\0';
    tab->cursor = 0;

    if (getcwd(tab->cwd, sizeof(tab->cwd)) == NULL)
        strcpy(tab->cwd, "/");

    tab->out_fd = -1;
    tab->pid = -1;
    tab->running = 0;

    tab->is_multiline = 0;
    tab->multiline_buffer[0] = '\0';

    tab_count++;
    current_tab = tab_count - 1;
    return tab;
}


Tab *tabs_get(int index)
{
    if (index < 0 || index >= tab_count)
        return NULL;

    return &tabs[index];
}


Tab *tabs_current(void)
{
    if (tab_count == 0)
        return NULL;

    return &tabs[current_tab];
}


void tabs_switch(int index)
{
    if (index < 0 || index >= tab_count)
        return;

    current_tab = index;
}


int tabs_current_index(void)
{
    return current_tab;
}


void tabs_close(int index)
{
    if (index < 0 || index >= tab_count)
        return;

    for (int i = 0; i < tabs[index].line_count; i++)
        free(tabs[index].lines[i]);

    free(tabs[index].lines);

    for (int i = index; i < tab_count - 1; i++)
    {
        tabs[i] = tabs[i + 1];
    }

    tab_count--;

    if (tab_count == 0)
    {
        current_tab = 0;
        return;
    }

    if (current_tab >= tab_count)
        current_tab = tab_count - 1;
}


int tabs_count(void)
{
    return tab_count;
}


void tabs_add_line(Tab *tab, const char *text)
{
    if (tab == NULL || text == NULL)
        return;

    char *line = malloc(strlen(text) + 1);

    if (line == NULL)
        return;

    strcpy(line, text);

    char **new_lines = realloc(
        tab->lines,
        (tab->line_count + 1) * sizeof(char *)
    );

    if (new_lines == NULL)
    {
        free(line);
        return;
    }

    tab->lines = new_lines;

    tab->lines[tab->line_count] = line;
    tab->line_count++;
}


void tabs_add_output(Tab *tab, const char *text)
{
    if (tab == NULL || text == NULL)
        return;

    /* Find each line in the supplied text.*/
    const char *start = text;
    const char *end;

    while (*start != '\0')
    {
        end = strchr(start, '\n');

        size_t length;

        if (end != NULL)
            length = (size_t)(end - start);
        else
            length = strlen(start);

        /* Allocate space for the new line.*/
        char *line = malloc(length + 1);

        if (line == NULL)
            return;

        memcpy(line, start, length);
        line[length] = '\0';

        /* Add the line to the tab.*/
        char **new_lines = realloc(
            tab->lines,
            (tab->line_count + 1) * sizeof(char *)
        );

        if (new_lines == NULL)
        {
            free(line);
            return;
        }

        tab->lines = new_lines;

        tab->lines[tab->line_count] = line;
        tab->line_count++;

        /* Move to the next line.*/
        if (end == NULL)
            break;

        start = end + 1;
    }
}