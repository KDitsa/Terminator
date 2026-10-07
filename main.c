#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <string.h>

#define INPUT_SIZE 4096

void draw_terminal(Display *display, Window window, GC gc, int screen, const char *prompt, char *input, int input_length)
{
    XClearWindow(display, window);
    XSetForeground(display, gc, BlackPixel(display, screen));
    XDrawString(
        display,
        window,
        gc,
        50,
        50,
        prompt,
        strlen(prompt)
    );

    XFontStruct *font = XQueryFont(
        display,
        XGContextFromGC(gc)
    );
    int prompt_width = XTextWidth(
        font,
        prompt,
        strlen(prompt)
    );

    XDrawString(
        display,
        window,
        gc,
        50 + prompt_width,
        50,
        input,
        input_length
    );

    XFreeFontInfo(NULL, font, 1);
    XFlush(display);
}


int main(void)
{
    Display *display;
    display = XOpenDisplay(NULL);
    if (display == NULL)
    {
        fprintf(stderr, "Cannot open X display\n");
        return 1;
    }

    Window window;
    
    int screen;
    screen = DefaultScreen(display);

    window = XCreateSimpleWindow(
        display,
        RootWindow(display, screen),
        100, 100,
        800, 500,
        1,
        BlackPixel(display, screen),
        WhitePixel(display, screen)
    );

    XSelectInput(display, window, ExposureMask | KeyPressMask);
    XMapWindow(display, window);

    GC gc;
    gc = DefaultGC(display, screen);

    const char prompt[] = "user@terminator> ";
    char input[INPUT_SIZE];
    int input_length = 0;

    while (1)
    {
        XEvent event;
        XNextEvent(display, &event);

        if (event.type == Expose)
        {
            draw_terminal(
                display,
                window,
                gc,
                screen,
                prompt,
                input,
                input_length
            );
        }

        if (event.type == KeyPress)
        {
            char text[32];
            KeySym keysym;
            int length = XLookupString(
                &event.xkey,
                text,
                sizeof(text),
                &keysym,
                NULL
            );
            if (keysym == XK_Return)
            {
                printf("ENTER pressed\n");
            }
            else if (keysym == XK_BackSpace)
            {
                if (input_length > 0)
                {
                    input_length--;
                    input[input_length] = '\0';
                }
            }
            else
            {
                //printf("l:%d\n",length);
                for (int i = 0; i < length; i++)
                {
                    if (input_length < INPUT_SIZE-1)
                    {
                        input[input_length] = text[i];
                        input_length++;
                    }
                }

                input[input_length] = '\0';
            }
            draw_terminal(
                display,
                window,
                gc,
                screen,
                prompt,
                input,
                input_length
            );
        }
    }

    XDestroyWindow(display, window);
    XCloseDisplay(display);

    return 0;
}
