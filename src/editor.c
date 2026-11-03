#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>

#include <X11/keysym.h>

#include "editor.h"
#include "keybindings.h"
#include "protocol.h"
#include "parser.h"

#define SEARCH_PROMPT "Enter search term: "


/* ---------- what is drawn ---------- */
const char *editor_prompt(Tab *tab)
{
    if (tab->input_mode == INPUT_SEARCH)
        return SEARCH_PROMPT;

    if (tab->busy)
        return "";

    if (tab->pending != NULL)
        return CONTINUATION_PROMPT;

    static char prompt[PATH_MAX + 128];

    const char *username = getenv("USER");
    const char *home = getenv("HOME");

    if (username == NULL)
        username = "user";

    char path[PATH_MAX];

    if (tab->cwd[0] == '\0')
    {
        snprintf(path, sizeof(path), "/");
    }
    else if (home != NULL &&
             strncmp(tab->cwd, home, strlen(home)) == 0 &&
             (tab->cwd[strlen(home)] == '/' ||
              tab->cwd[strlen(home)] == '\0'))
    {
        snprintf(path, sizeof(path), "~%s",
                 tab->cwd + strlen(home));
    }
    else
    {
        snprintf(path, sizeof(path), "%s", tab->cwd);
    }

    snprintf(prompt, sizeof(prompt),
             "%s@terminator:%s$ ", username, path);

    return prompt;
}


const char *editor_text(Tab *tab, int *cursor)
{
    if (tab->input_mode == INPUT_SEARCH)
    {
        *cursor = tab->search_length;
        return tab->search_term;
    }

    *cursor = tab->cursor;

    return tab->input;
}


/* ---------- editing the line ---------- */
void editor_insert_text(Tab *tab, const char *text, int length)
{
    for (int i = 0; i < length; i++)
    {
        char c = text[i];

        if (c == '\r')
            continue;

        if (c == '\t')
            c = ' ';

        if (tab->input_mode == INPUT_SEARCH)
        {
            if (c == '\n' || c < 32 || tab->search_length >= (int)sizeof(tab->search_term) - 1)
                continue;

            tab->search_term[tab->search_length++] = c;
            tab->search_term[tab->search_length] = '\0';
            continue;
        }

        if ((c < 32 && c != '\n') || c == 127 || tab->input_length >= MAX_INPUT_SIZE - 1)
            continue;

        memmove(tab->input + tab->cursor + 1, tab->input + tab->cursor, (size_t)(tab->input_length - tab->cursor + 1));
        tab->input[tab->cursor++] = c;
        tab->input_length++;
    }

}


static void delete_range(Tab *tab, int from, int to)
{
    memmove(tab->input + from, tab->input + to, (size_t)(tab->input_length - to + 1));
    tab->input_length -= to - from;
    tab->cursor = from;
}


static void set_input(Tab *tab, const char *text)
{
    snprintf(tab->input, sizeof(tab->input), "%s", text);
    tab->input_length = (int)strlen(tab->input);
    tab->cursor = tab->input_length;
}


/* Up (direction 1) and Down (direction -1) in the history. */
static void browse_history(Tab *tab, int direction)
{
    int target = tab->history_steps + direction;
    char entry[HISTORY_ENTRY_SIZE];

    if (target < 0)
        return;

    if (target == 0)
    {
        set_input(tab, tab->saved_input);
        tab->history_steps = 0;
        return;
    }

    if (!history_get_recent(tab->history, target, entry, sizeof(entry)))
        return;

    /* remember what was typed before we started to browse */
    if (tab->history_steps == 0)
        snprintf(tab->saved_input, sizeof(tab->saved_input), "%s", tab->input);

    set_input(tab, entry);
    tab->history_steps = target;
}


/* Show the prompt and the typed text as a finished line (like a real terminal does on Enter). */
static void echo_input_line(Tab *tab)
{
    const char *prompt = editor_prompt(tab);
    char *line = malloc(strlen(prompt) + (size_t)tab->input_length + 1);

    sprintf(line, "%s%s", prompt, tab->input);
    tab_print_line(tab, line);
    free(line);
}


static void clear_input(Tab *tab)
{
    tab->input[0] = '\0';
    tab->input_length = 0;
    tab->cursor = 0;
    tab->history_steps = 0;
}


/* ---------- Ctrl+R ---------- */
static void run_search(Tab *tab)
{
    char line[300];

    snprintf(line, sizeof(line), "%s%s", SEARCH_PROMPT, tab->search_term);
    tab_print_line(tab, line);

    char *result = history_search(tab->history, tab->search_term);

    if (result == NULL)
        tab_print_line(tab, "No match for search term in history");
    else
    {
        tab_print_line(tab, result);
        free(result);
    }

    tab->input_mode = INPUT_NORMAL;
}


static EditorResult handle_search_key(Tab *tab, int action, KeySym keysym, unsigned int state, const char *text, int text_length)
{
    if (keysym == XK_Return || keysym == XK_KP_Enter)
        run_search(tab);
    else if (keysym == XK_Escape || action == ACTION_INTERRUPT)
        tab->input_mode = INPUT_NORMAL;
    else if (keysym == XK_BackSpace)
    {
        if (tab->search_length > 0)
            tab->search_term[--tab->search_length] = '\0';
    }
    else if (text_length > 0 && !(state & (ControlMask | Mod1Mask)))
        editor_insert_text(tab, text, text_length);
    else
        return EDITOR_NOTHING;

    return EDITOR_REDRAW;
}


/* ---------- Tab completion ---------- */

static int is_word_break(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '|' || c == ';' || c == '&' ||
           c == '<' || c == '>' || c == '(' || c == ')';
}


static int compare_names(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}


/* Put a backslash before characters the shell would treat in a special way. */
static void append_escaped(char *destination, const char *name)
{
    char *out = destination + strlen(destination);

    for (const char *c = name; *c != '\0'; c++)
    {
        if (strchr(" \t\\'\"$&;|<>()*?[]`{}!", *c) != NULL)
            *out++ = '\\';

        *out++ = *c;
    }

    *out = '\0';
}


/* Replace the word that starts at start (up to the cursor) with text. */
static void replace_word(Tab *tab, int start, const char *text)
{
    char rest[MAX_INPUT_SIZE];

    snprintf(rest, sizeof(rest), "%s", tab->input + tab->cursor);
    tab->input[start] = '\0';

    if ((int)strlen(tab->input) + (int)strlen(text) + (int)strlen(rest) >= MAX_INPUT_SIZE)
        return;

    strcat(tab->input, text);
    tab->cursor = (int)strlen(tab->input);
    strcat(tab->input, rest);
    tab->input_length = (int)strlen(tab->input);
}


static void free_choices(Tab *tab)
{
    for (int i = 0; i < tab->choice_count; i++)
        free(tab->choices[i]);

    free(tab->choices);
    tab->choices = NULL;
    tab->choice_count = 0;
    tab->input_mode = INPUT_NORMAL;
}


static void complete_word(Tab *tab)
{
    int start = tab->cursor;
    int quoted = 0;

    /* the word before the cursor (a backslash keeps a space inside the word) */
    while (start > 0)
    {
        int backslashes = 0;

        for (int k = start - 2; k >= 0 && tab->input[k] == '\\'; k--)
            backslashes++;

        if (is_word_break(tab->input[start - 1]) && backslashes % 2 == 0)
            break;

        start--;
    }

    char *typed = strndup(tab->input + start, (size_t)(tab->cursor - start));
    char *prefix = malloc(strlen(typed) + 1);
    int length = 0;
    int replace_from = start;

    if (typed[0] == '"' || typed[0] == '\'')
    {
        quoted = typed[0];
        replace_from = start + 1;
    }

    /* remove the backslashes of the typed text */
    for (const char *c = typed + (quoted ? 1 : 0); *c != '\0'; c++)
    {
        if (*c == '\\' && c[1] != '\0' && !quoted)
            c++;

        prefix[length++] = *c;
    }

    prefix[length] = '\0';

    /* split into the directory part and the name that is completed */
    char *slash = strrchr(prefix, '/');
    char directory_part[PATH_MAX] = "";
    const char *name_part = prefix;
    char directory_path[PATH_MAX * 2 + 2];
    const char *home = getenv("HOME");

    if (slash != NULL)
    {
        snprintf(directory_part, sizeof(directory_part), "%.*s", (int)(slash - prefix) + 1, prefix);
        name_part = slash + 1;
    }

    if (directory_part[0] == '\0')
        snprintf(directory_path, sizeof(directory_path), "%s", tab->cwd);
    else if (directory_part[0] == '~' && home != NULL)
        snprintf(directory_path, sizeof(directory_path), "%s%s", home, directory_part + 1);
    else if (directory_part[0] == '/')
        snprintf(directory_path, sizeof(directory_path), "%s", directory_part);
    else
        snprintf(directory_path, sizeof(directory_path), "%s/%s", tab->cwd, directory_part);

    /* all the names that start with name_part */
    char **matches = NULL;
    int match_count = 0;
    DIR *directory = opendir(directory_path);
    struct dirent *entry;

    while (directory != NULL && (entry = readdir(directory)) != NULL)
    {
        char full_path[PATH_MAX * 3];
        struct stat info;

        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;

        if (entry->d_name[0] == '.' && name_part[0] != '.')
            continue;

        if (strncmp(entry->d_name, name_part, strlen(name_part)) != 0)
            continue;

        snprintf(full_path, sizeof(full_path), "%s/%s", directory_path, entry->d_name);

        /* a directory gets a / at the end */
        char *name = malloc(strlen(entry->d_name) + 2);

        strcpy(name, entry->d_name);

        if (stat(full_path, &info) == 0 && S_ISDIR(info.st_mode))
            strcat(name, "/");

        matches = realloc(matches, (size_t)(match_count + 1) * sizeof(char *));
        matches[match_count++] = name;
    }

    if (directory != NULL)
        closedir(directory);

    qsort(matches, (size_t)match_count, sizeof(char *), compare_names);

    if (match_count == 1)
    {
        /* one match: complete it */
        char *replacement = calloc(1, strlen(directory_part) * 2 + strlen(matches[0]) * 2 + 4);

        if (quoted)
            sprintf(replacement, "%s%s", directory_part, matches[0]);
        else
        {
            append_escaped(replacement, directory_part);
            append_escaped(replacement, matches[0]);
        }

        if (matches[0][strlen(matches[0]) - 1] != '/')
        {
            if (quoted)
                strncat(replacement, (char *)&quoted, 1);

            strcat(replacement, " ");
        }

        replace_word(tab, replace_from, replacement);
        free(replacement);
    }
    else if (match_count > 1)
    {
        /* several matches: extend to the longest common prefix ... */
        size_t common = strlen(matches[0]);

        for (int i = 1; i < match_count; i++)
        {
            size_t k = 0;

            while (k < common && matches[i][k] == matches[0][k])
                k++;

            common = k;
        }

        if (common > strlen(name_part))
        {
            char *common_name = strndup(matches[0], common);
            char *replacement = calloc(1, strlen(directory_part) * 2 + common * 2 + 2);

            if (quoted)
                sprintf(replacement, "%s%s", directory_part, common_name);
            else
            {
                append_escaped(replacement, directory_part);
                append_escaped(replacement, common_name);
            }

            replace_word(tab, replace_from, replacement);
            free(replacement);
            free(common_name);
        }

        /* ... and show a numbered list to choose from */
        size_t list_size = 1;

        for (int i = 0; i < match_count; i++)
            list_size += strlen(matches[i]) + 16;

        char *list = calloc(1, list_size);

        echo_input_line(tab);

        for (int i = 0; i < match_count; i++)
            sprintf(list + strlen(list), "%s%d. %s", i > 0 ? " " : "", i + 1, matches[i]);

        tab_print_line(tab, list);
        free(list);

        free_choices(tab);
        tab->choices = calloc((size_t)match_count, sizeof(char *));

        for (int i = 0; i < match_count; i++)
        {
            char *replacement = calloc(1, strlen(directory_part) * 2 + strlen(matches[i]) * 2 + 4);

            if (quoted)
                sprintf(replacement, "%s%s", directory_part, matches[i]);
            else
            {
                append_escaped(replacement, directory_part);
                append_escaped(replacement, matches[i]);
            }

            if (matches[i][strlen(matches[i]) - 1] != '/')
                strcat(replacement, " ");

            tab->choices[i] = replacement;
        }

        tab->choice_count = match_count;
        tab->choice_start = replace_from;
        tab->choice_number = 0;
        tab->input_mode = INPUT_CHOOSE;
    }

    for (int i = 0; i < match_count; i++)
        free(matches[i]);

    free(matches);
    free(typed);
    free(prefix);
}


/* The user pressed a digit or Enter while the numbered list is shown. */
static EditorResult handle_choose_key(Tab *tab, KeySym keysym, const char *text, int text_length)
{
    if (text_length == 1 && isdigit((unsigned char)text[0]))
    {
        int number = tab->choice_number * 10 + (text[0] - '0');

        if (number < 1 || number > tab->choice_count)
            number = text[0] - '0';         /* start again with this digit */

        if (number < 1 || number > tab->choice_count)
            return EDITOR_NOTHING;

        tab->choice_number = number;

        /* no longer number can follow: take it now */
        if (number * 10 > tab->choice_count)
        {
            replace_word(tab, tab->choice_start, tab->choices[number - 1]);
            free_choices(tab);
        }

        return EDITOR_REDRAW;
    }

    if ((keysym == XK_Return || keysym == XK_KP_Enter) && tab->choice_number > 0)
    {
        replace_word(tab, tab->choice_start, tab->choices[tab->choice_number - 1]);
        free_choices(tab);
        return EDITOR_REDRAW;
    }

    /* any other key cancels the list and is used normally */
    free_choices(tab);

    return keysym == XK_Escape ? EDITOR_REDRAW : EDITOR_CONTINUE;
}


/* ---------- Enter ---------- */

static void submit_line(Tab *tab)
{
    if (tab->busy)
    {
        /* the running program reads this line from its keyboard input */
        char *line = malloc((size_t)tab->input_length + 2);

        sprintf(line, "%s\n", tab->input);
        tab_append_text(tab, tab->input, tab->input_length);
        tab_append_text(tab, "\n", 1);
        tabs_send(tab, MSG_INPUT, line, (int)strlen(line));
        free(line);
        clear_input(tab);
        return;
    }

    size_t pending_length = tab->pending != NULL ? strlen(tab->pending) : 0;
    char *full = malloc(pending_length + (size_t)tab->input_length + 1);

    sprintf(full, "%s%s", tab->pending != NULL ? tab->pending : "", tab->input);
    echo_input_line(tab);
    clear_input(tab);

    /* only white space: just show a new prompt */
    const char *c = full;

    while (*c == ' ' || *c == '\t' || *c == '\n')
        c++;

    if (*c == '\0' && tab->pending == NULL)
    {
        free(full);
        return;
    }

    /* the built-in command that changes key bindings is handled here, in the GUI */
    if (tab->pending == NULL && strncmp(c, "bind", 4) == 0 && (c[4] == '\0' || isspace((unsigned char)c[4])))
    {
        char answer[4096];

        history_add(tab->history, full);
        keybindings_command(c + 4, answer, sizeof(answer));
        tab_append_text(tab, answer, (int)strlen(answer));
        free(full);
        return;
    }

    /* unfinished quote, trailing \, $( without ), trailing |, if without fi: ask for more */
    if (line_is_incomplete(full))
    {
        free(tab->pending);
        tab->pending = malloc(strlen(full) + 2);
        sprintf(tab->pending, "%s\n", full);
        free(full);
        return;
    }

    free(tab->pending);
    tab->pending = NULL;
    tab->busy = 1;
    tabs_send(tab, MSG_RUN_LINE, full, (int)strlen(full));
    free(full);
}


/* ---------- the key handler ---------- */

EditorResult editor_handle_key(Tab *tab, int action, KeySym keysym, unsigned int state,
                               const char *text, int text_length)
{
    if (tab->input_mode == INPUT_SEARCH)
        return handle_search_key(tab, action, keysym, state, text, text_length);

    if (tab->input_mode == INPUT_CHOOSE)
    {
        EditorResult result = handle_choose_key(tab, keysym, text, text_length);

        if (result != EDITOR_CONTINUE)
            return result;
    }

    tab->scroll_offset = 0;

    switch (action)
    {
        case ACTION_MOVE_LEFT:
            if (tab->cursor > 0)
                tab->cursor--;
            return EDITOR_REDRAW;

        case ACTION_MOVE_RIGHT:
            if (tab->cursor < tab->input_length)
                tab->cursor++;
            return EDITOR_REDRAW;

        case ACTION_LINE_START:
            tab->cursor = 0;
            return EDITOR_REDRAW;

        case ACTION_LINE_END:
            tab->cursor = tab->input_length;
            return EDITOR_REDRAW;

        case ACTION_HISTORY_PREVIOUS:
            browse_history(tab, 1);
            return EDITOR_REDRAW;

        case ACTION_HISTORY_NEXT:
            browse_history(tab, -1);
            return EDITOR_REDRAW;

        case ACTION_DELETE_TO_START:
            delete_range(tab, 0, tab->cursor);
            return EDITOR_REDRAW;

        case ACTION_DELETE_TO_END:
            tab->input[tab->cursor] = '\0';
            tab->input_length = tab->cursor;
            return EDITOR_REDRAW;

        case ACTION_DELETE_WORD:
        {
            int from = tab->cursor;

            while (from > 0 && isspace((unsigned char)tab->input[from - 1]))
                from--;

            while (from > 0 && !isspace((unsigned char)tab->input[from - 1]))
                from--;

            delete_range(tab, from, tab->cursor);
            return EDITOR_REDRAW;
        }

        case ACTION_CLEAR_SCREEN:
            tab_clear_output(tab);
            return EDITOR_REDRAW;

        case ACTION_EXIT_TAB:
            if (tab->busy)
                tabs_send(tab, MSG_EOF, NULL, 0);          /* end of input for the program */
            else if (tab->input_length == 0 && tab->pending == NULL)
                return EDITOR_CLOSE_TAB;
            else if (tab->cursor < tab->input_length)
                delete_range(tab, tab->cursor, tab->cursor + 1);

            return EDITOR_REDRAW;

        case ACTION_INTERRUPT:
            if (tab->busy)
            {
                tabs_send(tab, MSG_INTERRUPT, NULL, 0);
                tab_append_text(tab, "^C\n", 3);
            }
            else
            {
                echo_input_line(tab);
                tab_append_text(tab, "^C\n", 3);
                free(tab->pending);
                tab->pending = NULL;
                clear_input(tab);
            }

            return EDITOR_REDRAW;

        case ACTION_SUSPEND:
            if (tab->busy)
            {
                tabs_send(tab, MSG_SUSPEND, NULL, 0);
                tab_append_text(tab, "^Z\n", 3);
            }

            return EDITOR_REDRAW;

        case ACTION_HISTORY_SEARCH:
            tab->input_mode = INPUT_SEARCH;
            tab->search_length = 0;
            tab->search_term[0] = '\0';
            return EDITOR_REDRAW;
    }

    if (keysym == XK_Return || keysym == XK_KP_Enter)
    {
        submit_line(tab);
        return EDITOR_REDRAW;
    }

    if (keysym == XK_BackSpace)
    {
        if (tab->cursor > 0)
            delete_range(tab, tab->cursor - 1, tab->cursor);

        return EDITOR_REDRAW;
    }

    if (keysym == XK_Delete)
    {
        if (tab->cursor < tab->input_length)
            delete_range(tab, tab->cursor, tab->cursor + 1);

        return EDITOR_REDRAW;
    }

    if (keysym == XK_Home)
        tab->cursor = 0;
    else if (keysym == XK_End)
        tab->cursor = tab->input_length;
    else if (keysym == XK_Tab)
    {
        if (!tab->busy)
            complete_word(tab);
    }
    else if (text_length > 0 && !(state & (ControlMask | Mod1Mask)))
        editor_insert_text(tab, text, text_length);
    else
        return EDITOR_NOTHING;

    return EDITOR_REDRAW;
}
