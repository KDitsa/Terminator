#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <errno.h>
#include <semaphore.h>
#include <sys/mman.h>

#include "config.h"
#include "history.h"

/* The entries form a ring: first is the oldest one. */
struct History
{
    sem_t lock;
    int first;
    int count;
    long total_added;       /* gives every command a number */
    int lines_in_file;
    char file_path[PATH_MAX];
    char entries[HISTORY_SIZE][HISTORY_ENTRY_SIZE];
};


static void lock_history(History *history)
{
    while (sem_wait(&history->lock) == -1 && errno == EINTR)
        ;
}


static void unlock_history(History *history)
{
    sem_post(&history->lock);
}


/* Put a command in the ring (the oldest one is dropped when it is full). */
static char *store_entry(History *history, const char *command)
{
    int slot;

    if (history->count < HISTORY_SIZE)
    {
        slot = (history->first + history->count) % HISTORY_SIZE;
        history->count++;
    }
    else
    {
        slot = history->first;
        history->first = (history->first + 1) % HISTORY_SIZE;
    }

    snprintf(history->entries[slot], HISTORY_ENTRY_SIZE, "%s", command);
    history->total_added++;

    return history->entries[slot];
}


/* One command per line in the file: a newline inside a command is written as \n. */
static void write_entry(FILE *file, const char *entry)
{
    for (const char *c = entry; *c != '\0'; c++)
    {
        if (*c == '\\')
            fputs("\\\\", file);
        else if (*c == '\n')
            fputs("\\n", file);
        else
            fputc(*c, file);
    }

    fputc('\n', file);
}


static void rewrite_file(History *history)
{
    FILE *file = fopen(history->file_path, "w");

    if (file == NULL)
        return;

    for (int i = 0; i < history->count; i++)
        write_entry(file, history->entries[(history->first + i) % HISTORY_SIZE]);

    fclose(file);
    history->lines_in_file = history->count;
}


static void load_file(History *history)
{
    FILE *file = fopen(history->file_path, "r");
    char *line = NULL;
    size_t capacity = 0;
    ssize_t length;

    if (file == NULL)
        return;

    while ((length = getline(&line, &capacity, file)) != -1)
    {
        char *out = line;

        if (length > 0 && line[length - 1] == '\n')
            line[length - 1] = '\0';

        /* Undo the escaping done by write_entry(). */
        for (char *in = line; *in != '\0'; in++)
        {
            if (*in == '\\' && in[1] == 'n')
            {
                *out++ = '\n';
                in++;
            }
            else if (*in == '\\' && in[1] == '\\')
            {
                *out++ = '\\';
                in++;
            }
            else
                *out++ = *in;
        }

        *out = '\0';

        if (line[0] == '\0')
            continue;

        store_entry(history, line);
        history->lines_in_file++;
    }

    free(line);
    fclose(file);

    if (history->lines_in_file > HISTORY_SIZE)
        rewrite_file(history);
}


History *history_create(void)
{
    History *history = mmap(NULL, sizeof(History), PROT_READ | PROT_WRITE,
                            MAP_SHARED | MAP_ANONYMOUS, -1, 0);

    if (history == MAP_FAILED)
        return NULL;

    const char *home = getenv("HOME");

    /* The 1 means the semaphore is shared between processes. */
    sem_init(&history->lock, 1, 1);
    snprintf(history->file_path, sizeof(history->file_path),
             "%s/.terminator_history", home != NULL ? home : ".");

    load_file(history);

    return history;
}


void history_add(History *history, const char *command)
{
    if (history == NULL)
        return;

    /* Do not store empty commands. */
    const char *c = command;

    while (*c == ' ' || *c == '\t' || *c == '\n')
        c++;

    if (*c == '\0')
        return;

    lock_history(history);

    char *stored = store_entry(history, command);
    FILE *file = fopen(history->file_path, "a");

    if (file != NULL)
    {
        write_entry(file, stored);
        fclose(file);
        history->lines_in_file++;
    }

    /* Keep the file from growing forever. */
    if (history->lines_in_file > HISTORY_SIZE + 1000)
        rewrite_file(history);

    unlock_history(history);
}


int history_get_recent(History *history, int steps_back, char *buffer, size_t size)
{
    int found = 0;

    lock_history(history);

    if (steps_back >= 1 && steps_back <= history->count)
    {
        int slot = (history->first + history->count - steps_back) % HISTORY_SIZE;

        snprintf(buffer, size, "%s", history->entries[slot]);
        found = 1;
    }

    unlock_history(history);

    return found;
}


char *history_format_recent(History *history, int how_many)
{
    lock_history(history);

    int shown = how_many < history->count ? how_many : history->count;
    size_t needed = 1;

    for (int i = 0; i < shown; i++)
    {
        int slot = (history->first + history->count - shown + i) % HISTORY_SIZE;
        needed += strlen(history->entries[slot]) + 16;
    }

    char *text = malloc(needed);
    size_t length = 0;

    if (text != NULL)
    {
        text[0] = '\0';

        for (int i = 0; i < shown; i++)
        {
            int slot = (history->first + history->count - shown + i) % HISTORY_SIZE;
            long number = history->total_added - shown + i + 1;

            length += (size_t)snprintf(text + length, needed - length, "%5ld  %s\n",
                                       number, history->entries[slot]);
        }
    }

    unlock_history(history);

    return text;
}


/* Length of the longest piece of text that both strings contain. */
static int longest_common_substring(const char *entry, const char *term, int *previous, int *current)
{
    int entry_length = (int)strlen(entry);
    int term_length = (int)strlen(term);
    int best = 0;

    memset(previous, 0, (size_t)(term_length + 1) * sizeof(int));

    for (int i = 1; i <= entry_length; i++)
    {
        current[0] = 0;

        for (int j = 1; j <= term_length; j++)
        {
            if (entry[i - 1] == term[j - 1])
                current[j] = previous[j - 1] + 1;
            else
                current[j] = 0;

            if (current[j] > best)
                best = current[j];
        }

        int *swap = previous;
        previous = current;
        current = swap;
    }

    return best;
}


char *history_search(History *history, const char *term)
{
    char *result = NULL;
    int term_length = (int)strlen(term);

    if (term_length == 0)
        return NULL;

    lock_history(history);

    /* a) the most recent command that is exactly the search term */
    for (int i = history->count - 1; i >= 0; i--)
    {
        const char *entry = history->entries[(history->first + i) % HISTORY_SIZE];

        if (strcmp(entry, term) == 0)
        {
            result = strdup(entry);
            unlock_history(history);
            return result;
        }
    }

    /* b) the commands that share the longest common substring with the term */
    int *previous = malloc((size_t)(term_length + 1) * sizeof(int));
    int *current = malloc((size_t)(term_length + 1) * sizeof(int));
    int *lengths = malloc((size_t)history->count * sizeof(int));
    int best = 0;

    if (previous != NULL && current != NULL && lengths != NULL)
    {
        for (int i = 0; i < history->count; i++)
        {
            const char *entry = history->entries[(history->first + i) % HISTORY_SIZE];

            lengths[i] = longest_common_substring(entry, term, previous, current);

            if (lengths[i] > best)
                best = lengths[i];
        }
    }

    if (best > 2)
    {
        const char **found = malloc((size_t)history->count * sizeof(char *));
        int found_count = 0;
        size_t total = 1;

        for (int i = history->count - 1; found != NULL && i >= 0; i--)
        {
            const char *entry = history->entries[(history->first + i) % HISTORY_SIZE];
            int duplicate = 0;

            if (lengths[i] != best)
                continue;

            for (int k = 0; k < found_count && !duplicate; k++)
                duplicate = (strcmp(found[k], entry) == 0);

            if (!duplicate)
            {
                found[found_count++] = entry;
                total += strlen(entry) + 1;
            }
        }

        /* newest first, one command per line */
        result = malloc(total);

        if (result != NULL)
        {
            result[0] = '\0';

            for (int k = 0; k < found_count; k++)
            {
                if (k > 0)
                    strcat(result, "\n");

                strcat(result, found[k]);
            }
        }

        free(found);
    }

    free(previous);
    free(current);
    free(lengths);

    unlock_history(history);

    return result;
}


void history_save(History *history)
{
    if (history == NULL)
        return;

    lock_history(history);
    rewrite_file(history);
    unlock_history(history);
}
