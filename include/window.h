#ifndef WINDOW_H
#define WINDOW_H

#include "tabs.h"

/* Open the window and run the event loop until the last tab is closed. */
int window_run(ExecutionMode mode, History *history);

#endif
