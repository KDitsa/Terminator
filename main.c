#include "gui.h"

int main(void)
{
    if (gui_init() < 0)
        return 1;

    gui_run();

    gui_cleanup();

    return 0;
}