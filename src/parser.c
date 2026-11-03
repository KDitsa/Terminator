#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "parser.h"

static int skip_double_quotes(const char *text, int start);


/* Characters that end an unquoted word. */
static int is_word_end(char c)
{
    return c == '\0' || c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
           c == '|' || c == '&' || c == ';' || c == '<' || c == '>' ||
           c == '(' || c == ')';
}


/* text[start] is the opening quote. Returns the index after the closing one or -1. */
static int skip_single_quotes(const char *text, int start)
{
    int i = start + 1;

    while (text[i] != '\0' && text[i] != '\'')
        i++;

    return text[i] == '\'' ? i + 1 : -1;
}


int skip_backticks(const char *text, int start)
{
    int i = start + 1;

    while (text[i] != '\0')
    {
        if (text[i] == '\\' && text[i + 1] != '\0')
            i += 2;
        else if (text[i] == '`')
            return i + 1;
        else
            i++;
    }

    return -1;
}


int skip_command_substitution(const char *text, int start)
{
    int depth = 1;
    int i = start + 2;

    while (text[i] != '\0')
    {
        char c = text[i];

        if (c == '\\' && text[i + 1] != '\0')
            i += 2;
        else if (c == '\'')
            i = skip_single_quotes(text, i);
        else if (c == '"')
            i = skip_double_quotes(text, i);
        else if (c == '`')
            i = skip_backticks(text, i);
        else if (c == '(')
        {
            depth++;
            i++;
        }
        else if (c == ')')
        {
            depth--;
            i++;

            if (depth == 0)
                return i;
        }
        else
            i++;

        if (i == -1)
            return -1;
    }

    return -1;
}


static int skip_double_quotes(const char *text, int start)
{
    int i = start + 1;

    while (text[i] != '\0')
    {
        if (text[i] == '\\' && text[i + 1] != '\0')
            i += 2;
        else if (text[i] == '$' && text[i + 1] == '(')
            i = skip_command_substitution(text, i);
        else if (text[i] == '`')
            i = skip_backticks(text, i);
        else if (text[i] == '"')
            return i + 1;
        else
            i++;

        if (i == -1)
            return -1;
    }

    return -1;
}


/* Returns the index after the word that starts at start, or -1 if it is unfinished. */
static int scan_word(const char *text, int start)
{
    int i = start;

    while (!is_word_end(text[i]))
    {
        char c = text[i];

        if (c == '\\')
        {
            if (text[i + 1] == '\0')
                return -1;

            i += 2;
        }
        else if (c == '\'')
            i = skip_single_quotes(text, i);
        else if (c == '"')
            i = skip_double_quotes(text, i);
        else if (c == '`')
            i = skip_backticks(text, i);
        else if (c == '$' && text[i + 1] == '(')
            i = skip_command_substitution(text, i);
        else if (c == '$' && text[i + 1] == '{')
        {
            const char *close = strchr(text + i, '}');

            i = close != NULL ? (int)(close - text) + 1 : -1;
        }
        else
            i++;

        if (i == -1)
            return -1;
    }

    return i;
}


static void add_token(TokenList *tokens, Token token)
{
    if (tokens->count == tokens->capacity)
    {
        tokens->capacity = tokens->capacity == 0 ? 16 : tokens->capacity * 2;
        tokens->items = realloc(tokens->items, (size_t)tokens->capacity * sizeof(Token));
    }

    tokens->items[tokens->count++] = token;
}


void tokens_free(TokenList *tokens)
{
    for (int i = 0; i < tokens->count; i++)
        free(tokens->items[i].text);

    free(tokens->items);
    memset(tokens, 0, sizeof(*tokens));
}


/* Reads < > >> >&2 &> starting at text[i]. fd is -1 when no number was typed before it.
   Returns the index after the operator, or -1 for an unsupported operator. */
static int scan_redirect(const char *text, int i, int fd, Token *token)
{
    token->type = TOKEN_REDIRECT;
    token->redirect_source_fd = -1;

    if (text[i] == '&')                 /* &>file and &>>file */
    {
        token->redirect_kind = text[i + 2] == '>' ? REDIRECT_APPEND : REDIRECT_OUTPUT;
        token->redirect_fd = 1;
        token->redirect_both = 1;

        return text[i + 2] == '>' ? i + 3 : i + 2;
    }

    if (text[i] == '<')
    {
        if (text[i + 1] == '<' || text[i + 1] == '&')
            return -1;

        token->redirect_kind = REDIRECT_INPUT;
        token->redirect_fd = fd == -1 ? 0 : fd;

        return i + 1;
    }

    token->redirect_fd = fd == -1 ? 1 : fd;

    if (text[i + 1] == '>')
    {
        token->redirect_kind = REDIRECT_APPEND;
        return i + 2;
    }

    if (text[i + 1] == '&')
    {
        if (isdigit((unsigned char)text[i + 2]))
        {
            token->redirect_kind = REDIRECT_DUPLICATE;
            token->redirect_source_fd = text[i + 2] - '0';
            return i + 3;
        }

        if (text[i + 2] == '-')
        {
            token->redirect_kind = REDIRECT_DUPLICATE;
            return i + 3;
        }

        token->redirect_kind = REDIRECT_OUTPUT;     /* >&file means &>file */
        token->redirect_both = 1;
        return i + 2;
    }

    token->redirect_kind = REDIRECT_OUTPUT;

    return i + 1;
}


TokenizeResult tokenize(const char *text, TokenList *tokens, char *error, size_t error_size)
{
    int i = 0;

    memset(tokens, 0, sizeof(*tokens));

    while (text[i] != '\0')
    {
        char c = text[i];
        Token token;

        memset(&token, 0, sizeof(token));
        token.start = i;

        if (c == ' ' || c == '\t' || c == '\r')
        {
            i++;
            continue;
        }

        /* A backslash before a newline joins the two lines. */
        if (c == '\\' && text[i + 1] == '\n')
        {
            i += 2;
            continue;
        }

        if (c == '#')       /* comment until the end of the line */
        {
            while (text[i] != '\0' && text[i] != '\n')
                i++;

            continue;
        }

        if (c == '\n')
        {
            i++;

            /* a newline after | && || only continues the command on the next line */
            if (tokens->count > 0 && (tokens->items[tokens->count - 1].type == TOKEN_PIPE ||
                                      tokens->items[tokens->count - 1].type == TOKEN_AND ||
                                      tokens->items[tokens->count - 1].type == TOKEN_OR))
                continue;

            token.type = TOKEN_NEWLINE;
        }
        else if (c == '(' || c == ')')
        {
            snprintf(error, error_size, "syntax error near unexpected token `%c'", c);
            tokens_free(tokens);
            return TOKENIZE_ERROR;
        }
        else if (c == '|')
        {
            token.type = text[i + 1] == '|' ? TOKEN_OR : TOKEN_PIPE;
            i += text[i + 1] == '|' ? 2 : 1;
        }
        else if (c == ';')
        {
            if (text[i + 1] == ';')
            {
                snprintf(error, error_size, "syntax error near unexpected token `;;'");
                tokens_free(tokens);
                return TOKENIZE_ERROR;
            }

            token.type = TOKEN_SEMICOLON;
            i++;
        }
        else if (c == '&' && text[i + 1] == '&')
        {
            token.type = TOKEN_AND;
            i += 2;
        }
        else if (c == '&' && text[i + 1] != '>')
        {
            token.type = TOKEN_BACKGROUND;
            i++;
        }
        else if (c == '&' || c == '<' || c == '>')
        {
            i = scan_redirect(text, i, -1, &token);

            if (i == -1)
            {
                snprintf(error, error_size, "this kind of redirection is not supported");
                tokens_free(tokens);
                return TOKENIZE_ERROR;
            }
        }
        else
        {
            int end = scan_word(text, i);

            if (end == -1)
            {
                tokens_free(tokens);
                return TOKENIZE_INCOMPLETE;
            }

            /* digits right before > or < are a descriptor, as in 2>file */
            int only_digits = 1;

            for (int k = i; k < end; k++)
                if (!isdigit((unsigned char)text[k]))
                    only_digits = 0;

            if (only_digits && (text[end] == '<' || text[end] == '>'))
            {
                i = scan_redirect(text, end, atoi(text + i), &token);

                if (i == -1)
                {
                    snprintf(error, error_size, "this kind of redirection is not supported");
                    tokens_free(tokens);
                    return TOKENIZE_ERROR;
                }
            }
            else
            {
                token.type = TOKEN_WORD;
                token.text = strndup(text + i, (size_t)(end - i));
                i = end;
            }
        }

        token.end = i;
        add_token(tokens, token);
    }

    return TOKENIZE_OK;
}


int is_keyword(const char *word)
{
    return strcmp(word, "if") == 0 || strcmp(word, "then") == 0 ||
           strcmp(word, "elif") == 0 || strcmp(word, "else") == 0 ||
           strcmp(word, "fi") == 0;
}


/* A keyword only counts at the start of a command. */
static int starts_command(const TokenList *tokens, int index)
{
    if (index == 0)
        return 1;

    const Token *previous = &tokens->items[index - 1];

    if (previous->type == TOKEN_WORD)
        return strcmp(previous->text, "if") == 0 || strcmp(previous->text, "then") == 0 ||
               strcmp(previous->text, "elif") == 0 || strcmp(previous->text, "else") == 0;

    return previous->type != TOKEN_REDIRECT;
}


int line_is_incomplete(const char *text)
{
    TokenList tokens;
    char error[128];
    int incomplete = 0;
    int depth = 0;
    TokenizeResult result = tokenize(text, &tokens, error, sizeof(error));

    if (result == TOKENIZE_INCOMPLETE)
        return 1;

    if (result == TOKENIZE_ERROR)
        return 0;

    /* a trailing | && || waits for the next command */
    int last = tokens.count - 1;

    while (last >= 0 && tokens.items[last].type == TOKEN_NEWLINE)
        last--;

    if (last >= 0 && (tokens.items[last].type == TOKEN_PIPE ||
                      tokens.items[last].type == TOKEN_AND ||
                      tokens.items[last].type == TOKEN_OR))
        incomplete = 1;

    /* an if without its fi */
    for (int i = 0; i < tokens.count; i++)
    {
        if (tokens.items[i].type != TOKEN_WORD || !starts_command(&tokens, i))
            continue;

        if (strcmp(tokens.items[i].text, "if") == 0)
            depth++;
        else if (strcmp(tokens.items[i].text, "fi") == 0 && depth > 0)
            depth--;
    }

    if (depth > 0)
        incomplete = 1;

    tokens_free(&tokens);

    return incomplete;
}
