#ifndef COMMON_H
#define COMMON_H

#include <limits.h>

#define MAX_TABS 10
#define TERMINATOR_MAX_INPUT 4096

typedef struct Tab
{
    /*
    lines : output displayed so far
    line_count : number of output lines
    input : command currently being typed
    cursor : cursor position inside the input
    cwd : current directory of this tab
    out_fd : pipe used to receive command output
    pid : currently running command
    running : whether a command is currently running
    */

    char **lines;
    int line_count;

    char input[TERMINATOR_MAX_INPUT];
    int cursor;

    char cwd[PATH_MAX];

    int out_fd;
    int pid;
    int running;

    int last_status;
    
    int is_multiline;
    char multiline_buffer[4096];
} Tab;

#endif