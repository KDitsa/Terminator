#ifndef EDITOR_H
#define EDITOR_H

#include <X11/Xlib.h>

#include "tabs.h"

typedef enum
{
    EDITOR_NOTHING,
    EDITOR_REDRAW,
    EDITOR_CLOSE_TAB,
    EDITOR_CONTINUE     /* internal: the key was not used by the numbered list */

} EditorResult;

/* One key press for the active tab. action is what keybindings_lookup() found (-1 for none). */
EditorResult editor_handle_key(Tab *tab, int action, KeySym keysym, unsigned int state, const char *text, int text_length);

/* Insert text (typed or pasted) at the cursor. */
void editor_insert_text(Tab *tab, const char *text, int length);

/* The prompt and the editable text that are drawn in the last line. */
const char *editor_prompt(Tab *tab);
const char *editor_text(Tab *tab, int *cursor);

#endif
