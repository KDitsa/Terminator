#ifndef HISTORY_H
#define HISTORY_H

#include <stddef.h>

/* One History object is shared by every tab. It lives in shared memory
   (mmap) and is protected by a process-shared semaphore, so the same code
   works when tabs are threads and when tabs are processes. */

typedef struct History History;

History *history_create(void);
void history_add(History *history, const char *command);

/* steps_back = 1 is the newest command. Returns 0 when there is no such entry. */
int history_get_recent(History *history, int steps_back, char *buffer, size_t size);

/* Text for the history command (malloc'd). */
char *history_format_recent(History *history, int how_many);

/* Ctrl+R search (malloc'd result, NULL when nothing matches). */
char *history_search(History *history, const char *term);

/* Rewrite the history file with the last HISTORY_SIZE commands. */
void history_save(History *history);

#endif
