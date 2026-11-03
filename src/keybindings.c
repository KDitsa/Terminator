#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <unistd.h>
#include <limits.h>

#include <X11/Xutil.h>
#include <X11/keysym.h>

#include "keybindings.h"

#define MODIFIER_MASK (ControlMask | ShiftMask | Mod1Mask)

typedef struct
{
    KeySym keysym;          /* always the lower case form of the key */
    unsigned int modifiers;

} Combination;

static const struct
{
    const char *name;
    const char *default_key;

} actions[ACTION_COUNT] =
{
    { "move_left",          "Left" },
    { "move_right",         "Right" },
    { "line_start",         "Ctrl+A" },
    { "line_end",           "Ctrl+E" },
    { "history_previous",   "Up" },
    { "history_next",       "Down" },
    { "delete_to_start",    "Ctrl+U" },
    { "delete_to_end",      "Ctrl+K" },
    { "delete_word",        "Ctrl+W" },
    { "clear_screen",       "Ctrl+L" },
    { "exit_tab",           "Ctrl+D" },
    { "copy",               "Ctrl+Shift+C" },
    { "paste",              "Ctrl+Shift+V" },
    { "interrupt",          "Ctrl+C" },
    { "suspend",            "Ctrl+Z" },
    { "history_search",     "Ctrl+R" },
    { "new_tab",            "Ctrl+Shift+T" },
    { "close_tab",          "Ctrl+Shift+W" },
    { "next_tab",           "Ctrl+PageDown" },
    { "previous_tab",       "Ctrl+PageUp" }
};

static Combination bindings[ACTION_COUNT];
static Combination defaults[ACTION_COUNT];
static int customized[ACTION_COUNT];


static void get_rc_path(char *path, size_t size)
{
    const char *home = getenv("HOME");

    snprintf(path, size, "%s/.terminatorrc", home != NULL ? home : ".");
}


/* Turns text like "Ctrl+Shift+C" or "PageUp" into a key and modifiers. */
static int parse_key(const char *text, Combination *result, char *error, size_t error_size)
{
    char copy[64];
    char *part = copy;
    char *plus;
    unsigned int modifiers = 0;

    snprintf(copy, sizeof(copy), "%s", text);

    while ((plus = strchr(part, '+')) != NULL && plus != part)
    {
        *plus = '\0';

        if (strcasecmp(part, "ctrl") == 0 || strcasecmp(part, "control") == 0)
            modifiers |= ControlMask;
        else if (strcasecmp(part, "shift") == 0)
            modifiers |= ShiftMask;
        else if (strcasecmp(part, "alt") == 0 || strcasecmp(part, "meta") == 0)
            modifiers |= Mod1Mask;
        else
        {
            snprintf(error, error_size, "unknown modifier '%s'", part);
            return -1;
        }

        part = plus + 1;
    }

    if (part[0] == '\0')
    {
        snprintf(error, error_size, "no key given");
        return -1;
    }

    /* friendly names */
    if (strcasecmp(part, "PageUp") == 0)        part = "Prior";
    else if (strcasecmp(part, "PageDown") == 0) part = "Next";
    else if (strcasecmp(part, "Enter") == 0)    part = "Return";
    else if (strcasecmp(part, "Esc") == 0)      part = "Escape";
    else if (strcasecmp(part, "Del") == 0)      part = "Delete";

    KeySym keysym = XStringToKeysym(part);

    if (keysym == NoSymbol && islower((unsigned char)part[0]))
    {
        char capital[64];

        snprintf(capital, sizeof(capital), "%s", part);
        capital[0] = (char)toupper((unsigned char)capital[0]);
        keysym = XStringToKeysym(capital);
    }

    if (keysym == NoSymbol)
    {
        snprintf(error, error_size, "unknown key '%s'", part);
        return -1;
    }

    KeySym lower, upper;

    XConvertCase(keysym, &lower, &upper);
    keysym = lower;

    /* keys that always have a fixed job */
    if (keysym == XK_Return || keysym == XK_KP_Enter || keysym == XK_BackSpace ||
        keysym == XK_Tab || keysym == XK_ISO_Left_Tab || keysym == XK_Escape ||
        keysym == XK_Delete)
    {
        snprintf(error, error_size, "'%s' is reserved", part);
        return -1;
    }

    if (keysym == XK_Shift_L || keysym == XK_Shift_R || keysym == XK_Control_L ||
        keysym == XK_Control_R || keysym == XK_Alt_L || keysym == XK_Alt_R)
    {
        snprintf(error, error_size, "a modifier alone cannot be a key");
        return -1;
    }

    /* a plain letter must stay typeable */
    if (keysym >= 0x20 && keysym <= 0x7e && !(modifiers & (ControlMask | Mod1Mask)))
    {
        snprintf(error, error_size, "'%s' needs Ctrl or Alt", part);
        return -1;
    }

    result->keysym = keysym;
    result->modifiers = modifiers;

    return 0;
}


static void format_key(Combination combination, char *text, size_t size)
{
    const char *name = XKeysymToString(combination.keysym);
    char key[64];

    snprintf(key, sizeof(key), "%s", name != NULL ? name : "?");

    if (strlen(key) == 1)
        key[0] = (char)toupper((unsigned char)key[0]);

    if (strcmp(key, "Prior") == 0)
        snprintf(key, sizeof(key), "PageUp");
    else if (strcmp(key, "Next") == 0)
        snprintf(key, sizeof(key), "PageDown");

    snprintf(text, size, "%s%s%s%s",
             (combination.modifiers & ControlMask) ? "Ctrl+" : "",
             (combination.modifiers & ShiftMask) ? "Shift+" : "",
             (combination.modifiers & Mod1Mask) ? "Alt+" : "",
             key);
}


static int same_combination(Combination a, Combination b)
{
    return a.keysym == b.keysym && a.modifiers == b.modifiers;
}


static int find_action(const char *name)
{
    for (int i = 0; i < ACTION_COUNT; i++)
        if (strcmp(actions[i].name, name) == 0)
            return i;

    return -1;
}


/* Remove spaces at both ends (in place). */
static char *trim(char *text)
{
    while (isspace((unsigned char)*text))
        text++;

    char *end = text + strlen(text);

    while (end > text && isspace((unsigned char)end[-1]))
        *--end = '\0';

    return text;
}


static void save_rc(void)
{
    char path[PATH_MAX];
    int any = 0;

    get_rc_path(path, sizeof(path));

    for (int i = 0; i < ACTION_COUNT; i++)
        if (customized[i])
            any = 1;

    if (!any)
    {
        unlink(path);
        return;
    }

    FILE *file = fopen(path, "w");

    if (file == NULL)
        return;

    fprintf(file, "# Terminator key bindings: action = key\n");

    for (int i = 0; i < ACTION_COUNT; i++)
    {
        char key[64];

        if (!customized[i])
            continue;

        format_key(bindings[i], key, sizeof(key));
        fprintf(file, "%s = %s\n", actions[i].name, key);
    }

    fclose(file);
}


void keybindings_load(char *report, size_t size)
{
    char path[PATH_MAX];
    char error[128];
    char line[256];
    int line_number = 0;

    report[0] = '\0';

    for (int i = 0; i < ACTION_COUNT; i++)
    {
        parse_key(actions[i].default_key, &defaults[i], error, sizeof(error));
        bindings[i] = defaults[i];
        customized[i] = 0;
    }

    get_rc_path(path, sizeof(path));

    FILE *file = fopen(path, "r");

    if (file == NULL)
        return;

    while (fgets(line, sizeof(line), file) != NULL)
    {
        line_number++;

        char *text = trim(line);
        char *equals = strchr(text, '=');

        if (text[0] == '\0' || text[0] == '#')
            continue;

        if (equals == NULL)
        {
            snprintf(report + strlen(report), size - strlen(report),
                     "~/.terminatorrc line %d: expected action = key\n", line_number);
            continue;
        }

        *equals = '\0';

        char *name = trim(text);
        char *key = trim(equals + 1);
        int action = find_action(name);
        Combination combination;

        if (action == -1)
        {
            snprintf(report + strlen(report), size - strlen(report),
                     "~/.terminatorrc line %d: unknown action '%s'\n", line_number, name);
            continue;
        }

        if (parse_key(key, &combination, error, sizeof(error)) == -1)
        {
            char fallback[64];

            format_key(defaults[action], fallback, sizeof(fallback));
            snprintf(report + strlen(report), size - strlen(report),
                     "~/.terminatorrc line %d: invalid key for %s (%s), using default %s\n",
                     line_number, name, error, fallback);
            continue;
        }

        bindings[action] = combination;
        customized[action] = !same_combination(combination, defaults[action]);
    }

    fclose(file);

    /* two actions on the same key: the customized ones go back to their default */
    for (int i = 0; i < ACTION_COUNT; i++)
    {
        for (int j = 0; j < ACTION_COUNT; j++)
        {
            if (i == j || !same_combination(bindings[i], bindings[j]) || !customized[i])
                continue;

            char key[64];

            format_key(bindings[i], key, sizeof(key));
            snprintf(report + strlen(report), size - strlen(report),
                     "key %s is used by both %s and %s, using the default key for %s\n",
                     key, actions[i].name, actions[j].name, actions[i].name);

            bindings[i] = defaults[i];
            customized[i] = 0;
            j = -1;         /* check this action again from the start */
        }
    }
}


int keybindings_lookup(KeySym keysym, unsigned int state)
{
    KeySym lower, upper;

    XConvertCase(keysym, &lower, &upper);

    for (int i = 0; i < ACTION_COUNT; i++)
        if (bindings[i].keysym == lower && bindings[i].modifiers == (state & MODIFIER_MASK))
            return i;

    return -1;
}


void keybindings_command(const char *arguments, char *output, size_t size)
{
    char copy[256];
    char error[128];
    char key[64];

    snprintf(copy, sizeof(copy), "%s", arguments);

    char *text = trim(copy);

    output[0] = '\0';

    if (text[0] == '\0')
    {
        snprintf(output, size, "usage: bind <action> <key>   |   bind reset [action]\n");

        for (int i = 0; i < ACTION_COUNT; i++)
        {
            format_key(bindings[i], key, sizeof(key));
            snprintf(output + strlen(output), size - strlen(output), "  %-18s %s%s\n",
                     actions[i].name, key, customized[i] ? "   (custom)" : "");
        }

        return;
    }

    if (strncmp(text, "reset", 5) == 0 && (text[5] == '\0' || isspace((unsigned char)text[5])))
    {
        char *name = trim(text + 5);

        for (int i = 0; i < ACTION_COUNT; i++)
        {
            if (name[0] == '\0' || strcmp(name, actions[i].name) == 0)
            {
                bindings[i] = defaults[i];
                customized[i] = 0;
            }
        }

        if (name[0] != '\0' && find_action(name) == -1)
            snprintf(output, size, "bind: unknown action '%s'\n", name);
        else
        {
            save_rc();
            snprintf(output, size, "bind: default keys restored\n");
        }

        return;
    }

    char *space = text;

    while (*space != '\0' && !isspace((unsigned char)*space))
        space++;

    if (*space != '\0')
        *space++ = '\0';

    char *name = text;
    char *key_text = trim(space);
    int action = find_action(name);
    Combination combination;

    if (action == -1)
    {
        snprintf(output, size, "bind: unknown action '%s' (type bind to list them)\n", name);
        return;
    }

    if (parse_key(key_text, &combination, error, sizeof(error)) == -1)
    {
        format_key(bindings[action], key, sizeof(key));
        snprintf(output, size, "bind: invalid key '%s': %s. %s stays on %s\n",
                 key_text, error, name, key);
        return;
    }

    for (int i = 0; i < ACTION_COUNT; i++)
    {
        if (i != action && same_combination(bindings[i], combination))
        {
            format_key(bindings[action], key, sizeof(key));
            snprintf(output, size, "bind: %s is already used by %s. %s stays on %s\n",
                     key_text, actions[i].name, name, key);
            return;
        }
    }

    bindings[action] = combination;
    customized[action] = !same_combination(combination, defaults[action]);
    save_rc();

    format_key(combination, key, sizeof(key));
    snprintf(output, size, "bind: %s is now %s\n", name, key);
}
