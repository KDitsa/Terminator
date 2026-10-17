#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/Xutil.h>

#include "gui.h"
#include "tabs.h"
#include "executor.h"
#include "parser.h"
#include "expander.h"

static Display *display = NULL;
static Window window;
static GC gc;

static int window_width = 900;
static int window_height = 600;

static const int TAB_HEIGHT = 36;
static const int CHAR_HEIGHT = 20;

#define COLOR_BG         0x1E1E2E   /* Dark Slate main background */
#define COLOR_BAR_BG     0x14151C   /* tab strip background */
#define COLOR_TAB_BG     0x1C1E28   /* inactive */
#define COLOR_TAB_ACTIVE 0x2B2D3A   /* active: match your page/content bg */
#define COLOR_TAB_ACCENT 0x7AA2F7   /* accent line */
#define COLOR_TEXT_WHITE 0xE6E8F0
#define COLOR_TEXT_DIM   0x8A8FA3
#define COLOR_DIVIDER    0x2F3244
#define COLOR_PROMPT     0x50FA7B   /* Green prompt prefix color */

#define TAB_MAX_W   200
#define TAB_MIN_W   70
#define TAB_PAD     6      /* gap between tab bar edge and first tab */
#define TAB_GAP     2
#define TAB_RADIUS  8
#define NEWTAB_SIZE 28


static int is_input_incomplete(const char *input) {
    size_t len = strlen(input);
    if (len == 0) return 0;

    /* Check trailing backslash */
    if (input[len - 1] == '\\') 
    {
        return 1;
    }

    /* Check unclosed quotes */
    int in_single_quote = 0;
    int in_double_quote = 0;

    for (size_t i = 0; i < len; i++) 
    {
        if (input[i] == '\'' && !in_double_quote) 
        {
            if (i == 0 || input[i - 1] != '\\')
                in_single_quote = !in_single_quote;
        } 
        else if (input[i] == '"' && !in_single_quote) 
        {
            if (i == 0 || input[i - 1] != '\\')
                in_double_quote = !in_double_quote;
        }
    }

    return in_single_quote || in_double_quote;
}


static void build_prompt(Tab *tab, char *prompt, size_t size)
{
    snprintf(
        prompt,
        size,
        "user@terminator:%s> ",
        tab->cwd
    );
}


static void fill_round_top(Drawable d, int x, int y, int w, int h, int r)
{
    XFillArc(display, d, gc, x, y, 2*r, 2*r, 0, 360*64);
    XFillArc(display, d, gc, x + w-2*r, y, 2*r, 2*r, 0, 360*64);
    XFillRectangle(display, d, gc, x + r, y, w - 2*r, r);
    XFillRectangle(display, d, gc, x, y + r, w, h - r);
}


static void draw_close_x(int cx, int cy, unsigned long color)
{
    XSetForeground(display, gc, color);
    XSetLineAttributes(display, gc, 1, LineSolid, CapRound, JoinRound);
    XDrawLine(display, window, gc, cx - 3, cy - 3, cx + 3, cy + 3);
    XDrawLine(display, window, gc, cx - 3, cy + 3, cx + 3, cy - 3);
}


static void draw_tabs(void)
{
    int count = tabs_count();

    /* Whole strip background */
    XSetForeground(display, gc, COLOR_BAR_BG);
    XFillRectangle(display, window, gc, 0, 0, window_width, TAB_HEIGHT);

    /* Separator under the strip (drawn BEFORE tabs so the active tab covers it) */
    XSetForeground(display, gc, COLOR_DIVIDER);
    XDrawLine(display, window, gc, 0, TAB_HEIGHT - 1, window_width, TAB_HEIGHT - 1);

    /* Adaptive tab width */
    int avail = window_width - TAB_PAD * 2 - NEWTAB_SIZE - 8;
    int tab_width = count ? avail / count - TAB_GAP : TAB_MAX_W;
    if (tab_width > TAB_MAX_W) tab_width = TAB_MAX_W;
    if (tab_width < TAB_MIN_W) tab_width = TAB_MIN_W;

    int tab_y = 6;
    int tab_h = TAB_HEIGHT - tab_y;       /* runs to the bottom edge */

    for (int i = 0; i < count; i++)
    {
        int x = TAB_PAD + i * (tab_width + TAB_GAP);
        int is_active = (tabs_current() == tabs_get(i));

        unsigned long bg = is_active ? COLOR_TAB_ACTIVE : COLOR_TAB_BG;

        /* Tab body with rounded top */
        XSetForeground(display, gc, bg);
        fill_round_top(window, x, tab_y, tab_width, tab_h, TAB_RADIUS);

        /* Accent line (inset so it follows the rounded corners) */
        if (is_active) {
            XSetForeground(display, gc, COLOR_TAB_ACCENT);
            XFillRectangle(display, window, gc, x + TAB_RADIUS, tab_y, tab_width - 2*TAB_RADIUS, 2);
        }

        /* Divider between two inactive neighbours */
        if (!is_active && i + 1 < count && tabs_current() != tabs_get(i + 1)) {
            XSetForeground(display, gc, COLOR_DIVIDER);
            XDrawLine(display, window, gc, x + tab_width + TAB_GAP/2, tab_y + 8, x + tab_width + TAB_GAP/2, TAB_HEIGHT - 8);
        }

        char name[32], shown[32];
        snprintf(name, sizeof(name), "Tab %d", i + 1);
        int max_chars = (tab_width - 44) / 7;          /* ~7px per char */
        if (max_chars < 1) max_chars = 1;
        if ((int)strlen(name) > max_chars) {
            snprintf(shown, sizeof(shown), "%.*s…", max_chars > 1 ? max_chars - 1 : 1, name);
        } else {
            snprintf(shown, sizeof(shown), "%s", name);
        }

        XSetForeground(display, gc, is_active ? COLOR_TEXT_WHITE : COLOR_TEXT_DIM);
        XDrawString(display, window, gc, x + 14, tab_y + tab_h/2 + 4, shown, strlen(shown));

        /* Close button*/
        draw_close_x(x + tab_width - 16, tab_y + tab_h/2, COLOR_TEXT_DIM);
    }

    /* "+" button: small rounded square right after the last tab */
    int plus_x = TAB_PAD + count * (tab_width + TAB_GAP) + 4;
    int plus_y = (TAB_HEIGHT - NEWTAB_SIZE) / 2;

    XSetForeground(display, gc, COLOR_TAB_BG);
    XFillArc(display, window, gc, plus_x, plus_y, NEWTAB_SIZE, NEWTAB_SIZE, 0, 360*64);

    XSetForeground(display, gc, COLOR_TEXT_WHITE);
    XSetLineAttributes(display, gc, 2, LineSolid, CapRound, JoinRound);
    int pcx = plus_x + NEWTAB_SIZE/2, pcy = plus_y + NEWTAB_SIZE/2;
    XDrawLine(display, window, gc, pcx - 5, pcy, pcx + 5, pcy);
    XDrawLine(display, window, gc, pcx, pcy - 5, pcx, pcy + 5);
    XSetLineAttributes(display, gc, 1, LineSolid, CapButt, JoinMiter);
}


static void draw_terminal(void)
{
    Tab *tab = tabs_current();

    if (tab == NULL)
        return;

    int margin_left = 15;

    /* Number of text lines that can fit below the tab bar. Leave one line for the current prompt.*/
    int available_height = window_height - TAB_HEIGHT - 10;
    int max_visible_lines = available_height / CHAR_HEIGHT;

    if (max_visible_lines < 1)
        max_visible_lines = 1;

    /* We reserve the last visible line for the current command prompt.*/
    int max_history_lines = max_visible_lines - 1;

    if (max_history_lines < 0)
        max_history_lines = 0;

    /* If there are more lines than fit on screen, skip the old lines and show the newest ones.*/
    int start_line = 0;
    if (tab->line_count > max_history_lines)
    {
        start_line = tab->line_count - max_history_lines;
    }

    /* Start drawing history below the tab bar.*/
    int y = TAB_HEIGHT + CHAR_HEIGHT + 10;

    XSetForeground(display, gc, COLOR_TEXT_WHITE);

    /* Draw only the newest history lines that fit.*/
    for (int i = start_line; i < tab->line_count; i++)
    {
        XDrawString(
            display,
            window,
            gc,
            margin_left,
            y,
            tab->lines[i],
            strlen(tab->lines[i])
        );

        y += CHAR_HEIGHT;
    }

    char prompt[PATH_MAX + 32];

    if (tab->is_multiline) 
    {
        strcpy(prompt, "> ");
    } 
    else 
    {
        build_prompt(tab, prompt, sizeof(prompt));
    }

    XSetForeground(display, gc, COLOR_PROMPT);
    XDrawString(
        display,
        window,
        gc,
        margin_left,
        y,
        prompt,
        strlen(prompt)
    );

    int prompt_pixel_offset = margin_left + (strlen(prompt) * 6);

    XSetForeground(display, gc, COLOR_TEXT_WHITE);
    XDrawString(
        display,
        window,
        gc,
        prompt_pixel_offset,
        y,
        tab->input,
        strlen(tab->input)
    );

    int cursor_x = prompt_pixel_offset + (tab->cursor * 6);
    XFillRectangle(
        display,
        window,
        gc,
        cursor_x,
        y - 12,
        7,
        14
    );

    XSetForeground(display, gc, COLOR_TEXT_WHITE);
    XDrawString(
        display,
        window,
        gc,
        prompt_pixel_offset,
        y,
        tab->input,
        strlen(tab->input)
    );
}


static void gui_draw(void)
{
    XSetForeground(display, gc, COLOR_BG);

    XFillRectangle(
        display,
        window,
        gc,
        0,
        0,
        window_width,
        window_height
    );

    draw_tabs();
    draw_terminal();

    XFlush(display);
}


static void handle_keypress(XKeyEvent *event)
{
    Tab *tab = tabs_current();

    if (tab == NULL)
        return;

    char buffer[32];
    KeySym keysym;

    int length = XLookupString(
        event,
        buffer,
        sizeof(buffer),
        &keysym,
        NULL
    );

    /* Allow cancelling multiline input with Escape */
    if (keysym == XK_Escape)
    {
        tab->is_multiline = 0;
        tab->multiline_buffer[0] = '\0';
        tab->input[0] = '\0';
        tab->cursor = 0;
        gui_draw();
        return;
    }

    if (keysym == XK_Return)
    {
        char full_line_history[TERMINATOR_MAX_INPUT + PATH_MAX + 32];
        char prompt[PATH_MAX + 32];

        if (tab->is_multiline) 
        {
            strcpy(prompt, "> ");
        } 
        else 
        {
            build_prompt(tab, prompt, sizeof(prompt));
        }

        snprintf(full_line_history, sizeof(full_line_history), "%s%s", prompt, tab->input);
        tabs_add_line(tab, full_line_history);

        /* Build the full combined command first so we can check if quotes/backslashes are incomplete across ALL lines entered so far.*/
        char combined_command[8192];
        if (tab->is_multiline) 
        {
            snprintf(combined_command, sizeof(combined_command), "%s%s", tab->multiline_buffer, tab->input);
        } 
        else 
        {
            snprintf(combined_command, sizeof(combined_command), "%s", tab->input);
        }

        /* Check if the total combined input is still incomplete */
        if (is_input_incomplete(combined_command)) 
        {
            size_t len = strlen(tab->input);
            if (len > 0 && tab->input[len - 1] == '\\') 
            {
                tab->input[len - 1] = '\0'; /* Remove trailing backslash */
            } 
            else 
            {
                /* Append a newline since quote spans multiple lines */
                strcat(tab->input, "\n");
            }

            /* Append to multiline buffer safely */
            if (!tab->is_multiline) 
            {
                snprintf(tab->multiline_buffer, sizeof(tab->multiline_buffer), "%s", tab->input);
                tab->is_multiline = 1;
            } 
            else 
            {
                size_t current_len = strlen(tab->multiline_buffer);
                if (current_len + strlen(tab->input) < sizeof(tab->multiline_buffer)) 
                {
                    strcat(tab->multiline_buffer, tab->input);
                }
            }

            tab->input[0] = '\0';
            tab->cursor = 0;
            gui_draw();
            return;
        }

        /* Combine multiline buffer if active for final execution */
        char final_command[8192];
        if (tab->is_multiline) 
        {
            snprintf(final_command, sizeof(final_command), "%s%s", tab->multiline_buffer, tab->input);
            tab->is_multiline = 0;
            tab->multiline_buffer[0] = '\0';
        } 
        else 
        {
            strcpy(final_command, tab->input);
        }

        /* Command expansion */
        char expanded_command[8192];
        expand_and_substitute(tab, final_command, expanded_command, sizeof(expanded_command));

        char *argv[MAX_ARGS];
        int argc = parser_parse(expanded_command, argv);

        if (argc > 0)
        {
            executor_execute(tab, argv);
        }

        tab->input[0] = '\0';
        tab->cursor = 0;
        gui_draw();
        return;
    }

    if (keysym == XK_BackSpace)
    {
        if (tab->cursor > 0)
        {
            tab->cursor--;
            tab->input[tab->cursor] = '\0';
            gui_draw();
        }

        return;
    }

    if (length <= 0)
        return;

    if (tab->cursor >= TERMINATOR_MAX_INPUT - 1)
        return;

    tab->input[tab->cursor] = buffer[0];
    tab->cursor++;
    tab->input[tab->cursor] = '\0';

    gui_draw();
}


static void handle_button_press(XButtonEvent *event)
{
    /* Only handle clicks inside the tab bar region */
    if (event->y < 0 || event->y >= TAB_HEIGHT)
        return;

    int count = tabs_count();

    /* Adaptive tab width (must match draw_tabs exactly) */
    int avail = window_width - TAB_PAD * 2 - NEWTAB_SIZE - 8;
    int tab_width = count ? avail / count - TAB_GAP : TAB_MAX_W;
    if (tab_width > TAB_MAX_W) tab_width = TAB_MAX_W;
    if (tab_width < TAB_MIN_W) tab_width = TAB_MIN_W;

    int tab_y = 6;
    int tab_h = TAB_HEIGHT - tab_y;

    /* 1. Check clicks on individual tabs or their close buttons */
    for (int i = 0; i < count; i++)
    {
        int x = TAB_PAD + i * (tab_width + TAB_GAP);
        int is_active = (tabs_current() == tabs_get(i));

        /* Check if click is inside this tab's horizontal bounds */
        if (event->x >= x && event->x < x + tab_width)
        {
            /* If it's the active tab, check if they clicked the close button ("X") */
            if (is_active)
            {
                int close_cx = x + tab_width - 16;
                int close_cy = tab_y + tab_h / 2;

                /* Hitbox for the close button (~12x12 pixel area around center) */
                if (event->x >= close_cx - 6 && event->x <= close_cx + 6 &&
                    event->y >= close_cy - 6 && event->y <= close_cy + 6)
                {
                    tabs_close(i);   /* <-- THIS CALLS YOUR TABS CLOSE FUNCTION */
                    gui_draw();
                    return;
                }
            }

            /* Otherwise, switch to this tab */
            tabs_switch(i);
            gui_draw();
            return;
        }
    }

    /* 2. Check clicks on the "+" button */
    int plus_x = TAB_PAD + count * (tab_width + TAB_GAP) + 4;
    int plus_y = (TAB_HEIGHT - NEWTAB_SIZE) / 2;

    if (event->x >= plus_x && event->x < plus_x + NEWTAB_SIZE &&
        event->y >= plus_y && event->y < plus_y + NEWTAB_SIZE)
    {
        if (tabs_create() != NULL)
            gui_draw();
        return;
    }
}


int gui_init(void)
{
    display = XOpenDisplay(NULL);
    if (display == NULL)
    {
        fprintf(stderr, "Cannot open X display\n");
        return 1;
    }

    int screen = DefaultScreen(display);

    window = XCreateSimpleWindow(
        display,
        RootWindow(display, screen),
        100, 100,
        window_width, window_height,
        0.2,
        WhitePixel(display, screen),
        BlackPixel(display, screen)
    );

    XSelectInput(
        display,
        window,
        ExposureMask |
        KeyPressMask |
        ButtonPressMask |
        StructureNotifyMask
    );

    gc = XCreateGC(display, window, 0, NULL);
    XMapWindow(display, window);
    
    tabs_init();
    if (tabs_create() == NULL)
    {
        fprintf(stderr, "terminator: cannot create initial tab\n");
        return -1;
    }

    return 0;
}


void gui_run(void)
{
    XEvent event;

    while (1)
    {
        XNextEvent(display, &event);

        switch (event.type)
        {
            case Expose:
                if (event.xexpose.count == 0)
                    gui_draw();
                break;

            case KeyPress:
                handle_keypress(&event.xkey);
                break;

            case ButtonPress:
                handle_button_press(&event.xbutton);
                break;

            case ConfigureNotify:
                window_width = event.xconfigure.width;
                window_height = event.xconfigure.height;
                gui_draw();
                break;

            case DestroyNotify:
                return;
        }
    }
}


void gui_cleanup(void)
{
    if (gc != NULL)
        XFreeGC(display, gc);

    if (window != 0)
        XDestroyWindow(display, window);

    if (display != NULL)
        XCloseDisplay(display);
}