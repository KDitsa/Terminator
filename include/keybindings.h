#ifndef KEYBINDINGS_H
#define KEYBINDINGS_H

#include <stddef.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

typedef enum
{
    ACTION_MOVE_LEFT,
    ACTION_MOVE_RIGHT,
    ACTION_LINE_START,
    ACTION_LINE_END,
    ACTION_HISTORY_PREVIOUS,
    ACTION_HISTORY_NEXT,
    ACTION_DELETE_TO_START,
    ACTION_DELETE_TO_END,
    ACTION_DELETE_WORD,
    ACTION_CLEAR_SCREEN,
    ACTION_EXIT_TAB,
    ACTION_COPY,
    ACTION_PASTE,
    ACTION_INTERRUPT,
    ACTION_SUSPEND,
    ACTION_HISTORY_SEARCH,
    ACTION_NEW_TAB,
    ACTION_CLOSE_TAB,
    ACTION_NEXT_TAB,
    ACTION_PREVIOUS_TAB,
    ACTION_COUNT

} Action;

/* Load the default keys and then ~/.terminatorrc. Problems found in the file are
   written to report (one per line) and the default key is used for that action. */
void keybindings_load(char *report, size_t size);

/* The action bound to a key (-1 if there is none). keysym is the key without modifiers. */
int keybindings_lookup(KeySym keysym, unsigned int state);

/* The built-in command "bind": list, change or reset key bindings. The answer goes to output. */
void keybindings_command(const char *arguments, char *output, size_t size);

#endif
