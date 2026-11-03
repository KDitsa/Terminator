#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <unistd.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>

#include "window.h"
#include "tabs.h"
#include "editor.h"
#include "keybindings.h"

#define PADDING 6
#define SCROLL_STEP 3

/* One row of text on the screen (a long line is wrapped into several rows). */
typedef struct
{
    const char *text;
    int length;

} Row;

static Display *display;
static Window window;
static Pixmap buffer;               /* everything is drawn here first, so there is no flicker */
static GC gc;
static XFontStruct *font;
static int window_width = WINDOW_WIDTH;
static int window_height = WINDOW_HEIGHT;
static int char_width;
static int line_height;

static unsigned long color_background, color_text, color_bar, color_active, color_accent, color_selection;
static Atom atom_clipboard, atom_utf8, atom_targets, atom_paste, atom_delete_window;

static TabManager manager;
static char startup_report[4096];   /* problems found in ~/.terminatorrc, shown in the first tab */
static int needs_redraw = 1;
static int running = 1;

/* copy and paste */
static char *clipboard_text;
static char *primary_text;
static int asked_for_utf8;

/* mouse selection, in screen cells */
static int selecting;
static int has_selection;
static int selection_start_row, selection_start_column;
static int selection_end_row, selection_end_column;


static unsigned long make_color(const char *name)
{
    XColor color;

    XAllocNamedColor(display, DefaultColormap(display, DefaultScreen(display)), name, &color, &color);

    return color.pixel;
}


static void get_text_area(int *columns, int *visible_rows)
{
    *columns = (window_width - 2 * PADDING) / char_width;
    *visible_rows = (window_height - TAB_BAR_HEIGHT - PADDING) / line_height;

    if (*columns < 1)
        *columns = 1;

    if (*visible_rows < 1)
        *visible_rows = 1;
}


/* ---------- what is on the screen ---------- */

static int rows_of(int length, int columns)
{
    int rows = (length + columns - 1) / columns;

    return rows < 1 ? 1 : rows;
}


/*
   Fills rows[] with the text that is visible, counted from the bottom. The last line of the tab
   is shown together with the prompt and the text that is being typed (last_line, malloc'd).
*/
static void build_rows(Tab *tab, Row *rows, int columns, int visible_rows, char **last_line, int *cursor_row, int *cursor_column)
{
    OutputLine *open_line = &tab->lines[tab->line_count - 1];
    const char *prompt = editor_prompt(tab);
    int cursor_in_text;
    const char *text = editor_text(tab, &cursor_in_text);
    int prompt_length = (int)strlen(prompt);
    int text_length = (int)strlen(text);

    char *last = malloc((size_t)open_line->length + (size_t)prompt_length + (size_t)text_length + 1);

    memcpy(last, open_line->text, (size_t)open_line->length);
    memcpy(last + open_line->length, prompt, (size_t)prompt_length);

    for (int i = 0; i < text_length; i++)           /* a newline in the typed text is drawn as a paragraph sign */
        last[open_line->length + prompt_length + i] = text[i] == '\n' ? (char)0xB6 : text[i];

    int last_length = open_line->length + prompt_length + text_length;

    last[last_length] = '\0';
    *last_line = last;

    int cursor_index = open_line->length + prompt_length + cursor_in_text;
    int last_rows = rows_of(last_length + 1, columns);     /* +1: room for the cursor */

    /* how far can we scroll up? */
    int total_rows = last_rows;

    for (int i = 0; i < tab->line_count - 1; i++)
        total_rows += rows_of(tab->lines[i].length, columns);

    if (tab->scroll_offset > total_rows - visible_rows)
        tab->scroll_offset = total_rows > visible_rows ? total_rows - visible_rows : 0;

    memset(rows, 0, (size_t)visible_rows * sizeof(Row));

    /* fill from top */
    //int skip = tab->scroll_offset;
    int row_index = 0;

    *cursor_row = -1;
    *cursor_column = 0;

    int max_start = total_rows > visible_rows ? total_rows - visible_rows : 0;
    int start_row = max_start - tab->scroll_offset;

    if (start_row < 0)
        start_row = 0;

    int current_visual_row = 0;

    for (int line = 0; line < tab->line_count && row_index < visible_rows; line++)
    {
        const char *line_text = line == tab->line_count - 1 ? last : tab->lines[line].text;
        int length = line == tab->line_count - 1 ? last_length : tab->lines[line].length;
        int line_rows = line == tab->line_count - 1 ? last_rows : rows_of(length, columns);

        for (int r = 0; r < line_rows; r++)
        {
            if (current_visual_row < start_row)
            {
                current_visual_row++;
                continue;
            }

            /* Stop once the screen is full. */
            if (row_index >= visible_rows)
                break;

            int offset = r * columns;
            int remaining = length - offset;

            rows[row_index].text = line_text + offset;
            rows[row_index].length =
                remaining > columns ? columns :
                remaining > 0 ? remaining : 0;

            /* Calculate the cursor's visible position. */
            if (line == tab->line_count - 1 &&
                r == cursor_index / columns)
            {
                *cursor_row = row_index;
                *cursor_column = cursor_index % columns;
            }

            row_index++;
            current_visual_row++;
        }
    }
}


/* Short name of the tab's directory: /home/user/src becomes ~/src. */
static void make_tab_label(Tab *tab, int number, int max_characters, char *label, size_t size)
{
    const char *home = getenv("HOME");
    char path[PATH_MAX];

    if (home != NULL && strncmp(tab->cwd, home, strlen(home)) == 0 &&
        (tab->cwd[strlen(home)] == '/' || tab->cwd[strlen(home)] == '\0'))
        snprintf(path, sizeof(path), "~%s", tab->cwd + strlen(home));
    else
        snprintf(path, sizeof(path), "%s", tab->cwd);

    snprintf(label, size, "%d: %s", number, path);

    if ((int)strlen(label) > max_characters && max_characters > 4)
    {
        char shortened[PATH_MAX + 16];

        snprintf(shortened, sizeof(shortened), "%d: ...%s", number,
                 path + strlen(path) - (max_characters - 7 > 0 ? max_characters - 7 : 0));
        snprintf(label, size, "%s", shortened);
    }
}


static int get_tab_width(void)
{
    int width = (window_width - 40) / (manager.count > 0 ? manager.count : 1);

    return width > 200 ? 200 : width;
}


static void draw_tab_bar(void)
{
    int tab_width = get_tab_width();
    int baseline = (TAB_BAR_HEIGHT + font->ascent - font->descent) / 2;

    XSetForeground(display, gc, color_bar);
    XFillRectangle(display, buffer, gc, 0, 0, (unsigned)window_width, TAB_BAR_HEIGHT);

    for (int i = 0; i < manager.count; i++)
    {
        char label[PATH_MAX + 32];
        int x = i * tab_width;

        make_tab_label(manager.tabs[i], i + 1, (tab_width - 26) / char_width, label, sizeof(label));

        if (i == manager.active_index)
        {
            XSetForeground(display, gc, color_active);
            XFillRectangle(display, buffer, gc, x + 2, 3, (unsigned)tab_width - 4, TAB_BAR_HEIGHT - 3);
            XSetForeground(display, gc, color_accent);
            XFillRectangle(display, buffer, gc, x + 2, 3, (unsigned)tab_width - 4, 2);
        }

        XSetForeground(display, gc, i == manager.active_index ? color_text : color_selection);
        XDrawString(display, buffer, gc, x + 8, baseline + 3, label, (int)strlen(label));
        XDrawString(display, buffer, gc, x + tab_width - 18, baseline + 3, "x", 1);
    }

    /* the + button */
    XSetForeground(display, gc, color_accent);
    XDrawString(display, buffer, gc, manager.count * tab_width + 12, baseline + 3, "+", 1);
}


static void draw_window(void)
{
    int columns, visible_rows;
    Tab *tab = tabs_get_active(&manager);

    XSetForeground(display, gc, color_background);
    XFillRectangle(display, buffer, gc, 0, 0, (unsigned)window_width, (unsigned)window_height);

    draw_tab_bar();

    if (tab != NULL)
    {
        Row *rows;
        char *last_line;
        int cursor_row, cursor_column;

        get_text_area(&columns, &visible_rows);
        rows = calloc((size_t)visible_rows, sizeof(Row));
        build_rows(tab, rows, columns, visible_rows, &last_line, &cursor_row, &cursor_column);

        for (int r = 0; r < visible_rows; r++)
        {
            int top = TAB_BAR_HEIGHT + PADDING + r * line_height;

            if (has_selection)
            {
                int first_row = selection_start_row, first_column = selection_start_column;
                int last_row = selection_end_row, last_column = selection_end_column;

                if (first_row > last_row || (first_row == last_row && first_column > last_column))
                {
                    int swap = first_row; first_row = last_row; last_row = swap;
                    swap = first_column; first_column = last_column; last_column = swap;
                }

                if (r >= first_row && r <= last_row)
                {
                    int from = r == first_row ? first_column : 0;
                    int to = r == last_row ? last_column : columns - 1;

                    XSetForeground(display, gc, color_selection);
                    XFillRectangle(display, buffer, gc, PADDING + from * char_width, top,
                                   (unsigned)((to - from + 1) * char_width), (unsigned)line_height);
                }
            }

            if (rows[r].length > 0)
            {
                XSetForeground(display, gc, color_text);
                XDrawString(display, buffer, gc, PADDING, top + font->ascent + 1,
                            rows[r].text, rows[r].length);
            }
        }

        /* the cursor is a block with the character in it */
        if (cursor_row >= 0)
        {
            int x = PADDING + cursor_column * char_width;
            int top = TAB_BAR_HEIGHT + PADDING + cursor_row * line_height;
            char under = cursor_column < rows[cursor_row].length ? rows[cursor_row].text[cursor_column] : ' ';

            XSetForeground(display, gc, color_text);
            XFillRectangle(display, buffer, gc, x, top, (unsigned)char_width, (unsigned)line_height);
            XSetForeground(display, gc, color_background);
            XDrawString(display, buffer, gc, x, top + font->ascent + 1, &under, 1);
        }

        free(rows);
        free(last_line);
    }

    XCopyArea(display, buffer, window, gc, 0, 0, (unsigned)window_width, (unsigned)window_height, 0, 0);
}


/* ---------- copy and paste ---------- */

/* The text that is selected with the mouse (malloc'd, NULL if nothing is selected). */
static char *get_selected_text(void)
{
    Tab *tab = tabs_get_active(&manager);
    int columns, visible_rows;
    int cursor_row, cursor_column;
    char *last_line;

    if (tab == NULL || !has_selection)
        return NULL;

    get_text_area(&columns, &visible_rows);

    Row *rows = calloc((size_t)visible_rows, sizeof(Row));

    build_rows(tab, rows, columns, visible_rows, &last_line, &cursor_row, &cursor_column);

    int first_row = selection_start_row, first_column = selection_start_column;
    int last_row = selection_end_row, last_column = selection_end_column;

    if (first_row > last_row || (first_row == last_row && first_column > last_column))
    {
        int swap = first_row; first_row = last_row; last_row = swap;
        swap = first_column; first_column = last_column; last_column = swap;
    }

    char *result = calloc(1, (size_t)(last_row - first_row + 1) * (size_t)(columns + 1) + 1);

    for (int r = first_row; r <= last_row && r < visible_rows; r++)
    {
        int from = r == first_row ? first_column : 0;
        int to = r == last_row ? last_column + 1 : columns;

        if (to > rows[r].length)
            to = rows[r].length;

        if (to > from)
            strncat(result, rows[r].text + from, (size_t)(to - from));

        if (r < last_row)
            strcat(result, "\n");
    }

    free(rows);
    free(last_line);

    return result;
}


static void own_selection(Atom selection, const char *text)
{
    char **slot = selection == XA_PRIMARY ? &primary_text : &clipboard_text;

    free(*slot);
    *slot = strdup(text);
    XSetSelectionOwner(display, selection, window, CurrentTime);
}


/* Ctrl+Shift+C: copies the selected text (or the line that is being typed). */
static void copy_to_clipboard(Tab *tab)
{
    char *text = get_selected_text();

    if (text == NULL || text[0] == '\0')
    {
        free(text);
        text = strdup(tab->input);
    }

    own_selection(atom_clipboard, text);
    free(text);
}


static void request_paste(Atom selection)
{
    asked_for_utf8 = 1;
    XConvertSelection(display, selection, atom_utf8, atom_paste, window, CurrentTime);
}


/* Another program asks for the text we copied. */
static void answer_selection_request(XSelectionRequestEvent *request)
{
    XSelectionEvent answer;
    const char *text = request->selection == XA_PRIMARY ? primary_text : clipboard_text;

    memset(&answer, 0, sizeof(answer));
    answer.type = SelectionNotify;
    answer.requestor = request->requestor;
    answer.selection = request->selection;
    answer.target = request->target;
    answer.time = request->time;
    answer.property = None;

    if (request->target == atom_targets)
    {
        Atom targets[3] = { atom_targets, atom_utf8, XA_STRING };

        XChangeProperty(display, request->requestor, request->property, XA_ATOM, 32,
                        PropModeReplace, (unsigned char *)targets, 3);
        answer.property = request->property;
    }
    else if (text != NULL && (request->target == atom_utf8 || request->target == XA_STRING))
    {
        XChangeProperty(display, request->requestor, request->property, request->target, 8,
                        PropModeReplace, (const unsigned char *)text, (int)strlen(text));
        answer.property = request->property;
    }

    XSendEvent(display, request->requestor, False, 0, (XEvent *)&answer);
}


/* The text we asked for with request_paste() has arrived. */
static void receive_paste(XSelectionEvent *event)
{
    Tab *tab = tabs_get_active(&manager);
    Atom type;
    int format;
    unsigned long count, remaining;
    unsigned char *data = NULL;

    if (event->property == None)
    {
        /* the owner has no UTF-8 text: ask for plain text once */
        if (asked_for_utf8)
        {
            asked_for_utf8 = 0;
            XConvertSelection(display, event->selection, XA_STRING, atom_paste, window, CurrentTime);
        }

        return;
    }

    if (XGetWindowProperty(display, window, atom_paste, 0, 65536, True, AnyPropertyType,
                           &type, &format, &count, &remaining, &data) == Success && data != NULL)
    {
        if (tab != NULL && format == 8)
        {
            tab->scroll_offset = 0;
            editor_insert_text(tab, (char *)data, (int)count);
        }

        XFree(data);
    }

    needs_redraw = 1;
}


/* ---------- tabs ---------- */

static void open_new_tab(void)
{
    int first = manager.count == 0;

    if (tabs_create(&manager) == -1)
        return;

    /* show problems found in ~/.terminatorrc in the first tab */
    if (first && startup_report[0] != '\0')
        tab_append_text(tabs_get_active(&manager), startup_report, (int)strlen(startup_report));

    needs_redraw = 1;
}


static void close_tab_at(int index)
{
    tabs_close(&manager, index);

    if (manager.count == 0)
        running = 0;

    has_selection = 0;
    needs_redraw = 1;
}


/* ---------- events ---------- */

static void handle_key(XKeyEvent *event)
{
    char text[32];
    KeySym keysym;
    Tab *tab = tabs_get_active(&manager);
    int length = XLookupString(event, text, sizeof(text), &keysym, NULL);
    KeySym base = XLookupKeysym(event, 0);      /* the key itself, without Shift or Ctrl */
    int columns, visible_rows;

    if (tab == NULL)
        return;

    needs_redraw = 1;
    get_text_area(&columns, &visible_rows);

    int action = keybindings_lookup(base, event->state);

    if (action == ACTION_NEW_TAB)
        open_new_tab();
    else if (action == ACTION_CLOSE_TAB)
        close_tab_at(manager.active_index);
    else if (action == ACTION_NEXT_TAB)
        manager.active_index = (manager.active_index + 1) % manager.count;
    else if (action == ACTION_PREVIOUS_TAB)
        manager.active_index = (manager.active_index + manager.count - 1) % manager.count;
    else if (action == ACTION_COPY)
        copy_to_clipboard(tab);
    else if (action == ACTION_PASTE)
        request_paste(atom_clipboard);
    else if (action == -1 && (event->state & ShiftMask) && (keysym == XK_Prior || keysym == XK_Next))
    {
        /* Shift+PageUp and Shift+PageDown scroll the output */
        int step = visible_rows > 1 ? visible_rows - 1 : 1;

        tab->scroll_offset += keysym == XK_Prior ? step : -step;

        if (tab->scroll_offset < 0)
            tab->scroll_offset = 0;
    }
    else if (action == -1 && (event->state & Mod1Mask) && base >= XK_1 && base <= XK_9)
    {
        /* Alt+1 ... Alt+9 switch to that tab */
        if ((int)(base - XK_1) < manager.count)
            manager.active_index = (int)(base - XK_1);
    }
    else if (editor_handle_key(tab, action, keysym, event->state, text, length) == EDITOR_CLOSE_TAB)
        close_tab_at(manager.active_index);
}


static void handle_mouse(XEvent *event)
{
    Tab *tab = tabs_get_active(&manager);
    int columns, visible_rows;

    get_text_area(&columns, &visible_rows);

    if (event->type == ButtonPress)
    {
        int x = event->xbutton.x;
        int y = event->xbutton.y;
        int button = event->xbutton.button;

        if (y < TAB_BAR_HEIGHT)
        {
            int tab_width = get_tab_width();
            int index = x / tab_width;

            if (index == manager.count && x < manager.count * tab_width + 30)
                open_new_tab();
            else if (index < manager.count)
            {
                /* the x at the right end of a tab, or the middle button, closes it */
                if (button == Button2 || x > index * tab_width + tab_width - 26)
                    close_tab_at(index);
                else
                    manager.active_index = index;
            }

            has_selection = 0;
            needs_redraw = 1;
        }
        else if (button == Button1)
        {
            selecting = 1;
            has_selection = 0;
            selection_start_row = selection_end_row = (y - TAB_BAR_HEIGHT - PADDING) / line_height;
            selection_start_column = selection_end_column = (x - PADDING) / char_width;
        }
        else if (button == Button2)
            request_paste(XA_PRIMARY);
        else if (button == Button4 && tab != NULL)
        {
            tab->scroll_offset += SCROLL_STEP;
            needs_redraw = 1;
        }
        else if (button == Button5 && tab != NULL)
        {
            tab->scroll_offset -= SCROLL_STEP;

            if (tab->scroll_offset < 0)
                tab->scroll_offset = 0;

            needs_redraw = 1;
        }
    }
    else if (event->type == MotionNotify && selecting)
    {
        int row = (event->xmotion.y - TAB_BAR_HEIGHT - PADDING) / line_height;
        int column = (event->xmotion.x - PADDING) / char_width;

        selection_end_row = row < 0 ? 0 : (row >= visible_rows ? visible_rows - 1 : row);
        selection_end_column = column < 0 ? 0 : (column >= columns ? columns - 1 : column);
        has_selection = 1;
        needs_redraw = 1;
    }
    else if (event->type == ButtonRelease && event->xbutton.button == Button1 && selecting)
    {
        selecting = 0;

        if (has_selection)
        {
            char *text = get_selected_text();

            if (text != NULL && text[0] != '\0')
                own_selection(XA_PRIMARY, text);

            free(text);
        }
    }
}


static void handle_event(XEvent *event)
{
    switch (event->type)
    {
        case Expose:
            needs_redraw = 1;
            break;

        case ConfigureNotify:
            if (event->xconfigure.width != window_width || event->xconfigure.height != window_height)
            {
                window_width = event->xconfigure.width;
                window_height = event->xconfigure.height;
                XFreePixmap(display, buffer);
                buffer = XCreatePixmap(display, window, (unsigned)window_width, (unsigned)window_height,
                                       (unsigned)DefaultDepth(display, DefaultScreen(display)));
                has_selection = 0;
            }

            needs_redraw = 1;
            break;

        case KeyPress:
            handle_key(&event->xkey);
            break;

        case ButtonPress:
        case ButtonRelease:
        case MotionNotify:
            handle_mouse(event);
            break;

        case SelectionRequest:
            answer_selection_request(&event->xselectionrequest);
            break;

        case SelectionNotify:
            receive_paste(&event->xselection);
            break;

        case ClientMessage:
            if ((Atom)event->xclient.data.l[0] == atom_delete_window)
                running = 0;
            break;
    }
}


int window_run(ExecutionMode mode, History *history)
{
    display = XOpenDisplay(NULL);

    if (display == NULL)
    {
        fprintf(stderr, "terminator: cannot open the X11 display (is DISPLAY set?)\n");
        return 1;
    }

    int screen = DefaultScreen(display);

    font = XLoadQueryFont(display, "9x15");

    if (font == NULL)
        font = XLoadQueryFont(display, "fixed");

    if (font == NULL)
    {
        fprintf(stderr, "terminator: no usable X11 font found\n");
        XCloseDisplay(display);
        return 1;
    }

    char_width = font->max_bounds.width;
    line_height = font->ascent + font->descent + 2;

    color_background = make_color("#1e1e2e");
    color_text = make_color("#e6e8f0");
    color_bar = make_color("#14151c");
    color_active = make_color("#2b2d3a");
    color_accent = make_color("#7aa2f7");
    color_selection = make_color("#3b4261");

    window = XCreateSimpleWindow(display, RootWindow(display, screen), 0, 0, WINDOW_WIDTH, WINDOW_HEIGHT, 0, 0, color_background);
    XStoreName(display, window, "Terminator");
    XSelectInput(display, window, 
        KeyPressMask | ExposureMask | StructureNotifyMask |
        ButtonPressMask | ButtonReleaseMask | ButtonMotionMask);

    XSizeHints hints;

    memset(&hints, 0, sizeof(hints));
    hints.flags = PMinSize;
    hints.min_width = 20 * char_width;
    hints.min_height = TAB_BAR_HEIGHT + 4 * line_height;
    XSetWMNormalHints(display, window, &hints);

    atom_delete_window = XInternAtom(display, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(display, window, &atom_delete_window, 1);
    atom_clipboard = XInternAtom(display, "CLIPBOARD", False);
    atom_utf8 = XInternAtom(display, "UTF8_STRING", False);
    atom_targets = XInternAtom(display, "TARGETS", False);
    atom_paste = XInternAtom(display, "TERMINATOR_PASTE", False);

    gc = XCreateGC(display, window, 0, NULL);
    XSetFont(display, gc, font->fid);
    buffer = XCreatePixmap(display, window, WINDOW_WIDTH, WINDOW_HEIGHT, (unsigned)DefaultDepth(display, screen));

    XMapWindow(display, window);

    keybindings_load(startup_report, sizeof(startup_report));
    tabs_init(&manager, mode, history);
    open_new_tab();

    if (manager.count == 0)
    {
        fprintf(stderr, "terminator: cannot start the first tab\n");
        running = 0;
    }

    /* The event loop sleeps in poll() until the X server sends an event or a tab sends output. */
    while (running)
    {
        XEvent event;

        while (running && XPending(display) > 0)
        {
            XNextEvent(display, &event);
            handle_event(&event);
        }

        if (!running)
            break;

        if (needs_redraw)
        {
            draw_window();
            needs_redraw = 0;
        }

        XFlush(display);

        struct pollfd fds[1 + MAX_TABS];
        Tab *owners[1 + MAX_TABS];
        int count = 0;

        fds[count].fd = ConnectionNumber(display);
        fds[count].events = POLLIN;
        owners[count++] = NULL;

        for (int i = 0; i < manager.count; i++)
        {
            fds[count].fd = manager.tabs[i]->from_shell_fd;
            fds[count].events = POLLIN;
            owners[count++] = manager.tabs[i];
        }

        // Wait indefinitely until an event occurs -> -1
        if (poll(fds, (nfds_t)count, -1) == -1)
            continue;

        /* the shells of tabs that exited or died are collected first, closed afterwards */
        Tab *finished[MAX_TABS];
        int finished_count = 0;

        for (int i = 1; i < count; i++)
        {
            // If there is no readable data, no hangup, and no error, skip this tab and check the next one.
            if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR)))
                continue;

            if (tabs_receive(owners[i]) != 0)
                finished[finished_count++] = owners[i];

            needs_redraw = 1;
        }

        for (int k = 0; k < finished_count; k++)
        {
            for (int i = 0; i < manager.count; i++)
            {
                if (manager.tabs[i] == finished[k])
                {
                    close_tab_at(i);
                    break;
                }
            }
        }
    }

    tabs_cleanup(&manager);
    history_save(history);

    free(clipboard_text);
    free(primary_text);
    XFreePixmap(display, buffer);
    XFreeGC(display, gc);
    XFreeFont(display, font);
    XCloseDisplay(display);

    return 0;
}
