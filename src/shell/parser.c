#include <ctype.h>
#include <string.h>
#include "parser.h"

int parser_parse(char *input, char **argv) 
{
    int argc = 0;
    char *p = input;

    while (*p != '\0') 
    {
        /* Skip whitespace */
        while (*p != '\0' && isspace((unsigned char)*p)) {
            p++;
        }

        if (*p == '\0')
            break;

        if (argc >= MAX_ARGS - 1)
            break;

        /* Handle special operators */
        if (*p == '|') {
            argv[argc++] = "|";
            p++;
            continue;
        }
        if (*p == '<') {
            argv[argc++] = "<";
            p++;
            continue;
        }
        if (*p == '>') {
            argv[argc++] = ">";
            p++;
            continue;
        }

        /* Parse argument (handling quotes) */
        argv[argc++] = p;
        char *dst = p;

        while (*p != '\0' && !isspace((unsigned char)*p) && *p != '|' && *p != '<' && *p != '>') 
        {
            if (*p == '\'' || *p == '"') 
            {
                char quote = *p;
                p++; /* Skip opening quote */
                while (*p != '\0' && *p != quote) 
                {
                    *dst++ = *p++;
                }
                if (*p == quote) 
                {
                    p++; /* Skip closing quote */
                }
            } 
            else 
            {
                *dst++ = *p++;
            }
        }

        if (*p != '\0') 
        {
            char *delim = p;
            p++;
            *delim = '\0'; /* Terminate current argument */
        }

        *dst = '\0';
    }

    argv[argc] = NULL;
    return argc;
}