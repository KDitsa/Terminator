#ifndef PARSER_H
#define PARSER_H

#include <stddef.h>

typedef enum
{
    TOKEN_WORD,         /* a word, quotes and $ are still in its text */
    TOKEN_PIPE,         /* |  */
    TOKEN_AND,          /* && */
    TOKEN_OR,           /* || */
    TOKEN_SEMICOLON,    /* ;  */
    TOKEN_BACKGROUND,   /* &  */
    TOKEN_NEWLINE,
    TOKEN_REDIRECT      /* <  >  >>  2>  2>&1  &>  */

} TokenType;

typedef enum
{
    REDIRECT_INPUT,
    REDIRECT_OUTPUT,
    REDIRECT_APPEND,
    REDIRECT_DUPLICATE  /* 2>&1 */

} RedirectKind;

typedef struct
{
    TokenType type;
    char *text;                 /* TOKEN_WORD only */
    int start;                  /* where the token is in the source text */
    int end;

    RedirectKind redirect_kind; /* TOKEN_REDIRECT only */
    int redirect_fd;            /* the descriptor that is redirected */
    int redirect_source_fd;     /* REDIRECT_DUPLICATE: the descriptor to copy (-1 closes) */
    int redirect_both;          /* &> file: stdout and stderr go to the file */

} Token;

typedef struct
{
    Token *items;
    int count;
    int capacity;

} TokenList;

typedef enum
{
    TOKENIZE_OK,
    TOKENIZE_INCOMPLETE,    /* open quote, trailing backslash, unfinished $( ... ) */
    TOKENIZE_ERROR

} TokenizeResult;

TokenizeResult tokenize(const char *text, TokenList *tokens, char *error, size_t error_size);
void tokens_free(TokenList *tokens);

/* text[start] is the '$' of "$(". Returns the index after the matching ')' or -1. */
int skip_command_substitution(const char *text, int start);

/* text[start] is a backtick. Returns the index after the closing one or -1. */
int skip_backticks(const char *text, int start);

/* 1 when the line needs more input (the > prompt): open quote, trailing \,
   unfinished $( ), trailing | or && or ||, or an if without its fi. */
int line_is_incomplete(const char *text);

int is_keyword(const char *word);

#endif
