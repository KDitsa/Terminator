#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include "shell.h"

/* The state of one if ... fi block while a script is read. */
typedef struct
{
    int parent_active;      /* the block around this if is being executed */
    int taken;              /* a branch already ran, so elif and else are skipped */
    int active;             /* the commands we are reading now should run */
    int in_condition;       /* between if/elif and then */
    int saw_else;
    int condition_status;

} IfFrame;


static void pipeline_free(Pipeline *pipeline)
{
    for (int i = 0; i < pipeline->command_count; i++)
    {
        free(pipeline->commands[i].words);
        free(pipeline->commands[i].redirections);
    }

    free(pipeline->commands);
    free(pipeline->text);
}


static int is_separator(TokenType type)
{
    return type == TOKEN_AND || type == TOKEN_OR || type == TOKEN_SEMICOLON ||
           type == TOKEN_BACKGROUND || type == TOKEN_NEWLINE;
}


static const char *token_name(const Token *token)
{
    switch (token->type)
    {
        case TOKEN_PIPE:        return "|";
        case TOKEN_AND:         return "&&";
        case TOKEN_OR:          return "||";
        case TOKEN_SEMICOLON:   return ";";
        case TOKEN_BACKGROUND:  return "&";
        case TOKEN_NEWLINE:     return "newline";
        default:                return token->text != NULL ? token->text : "redirection";
    }
}


/* Turn the tokens start..end-1 (one pipeline) into commands. Returns -1 on a syntax error. */
static int build_pipeline(const TokenList *tokens, int start, int end, const char *source,
                          Pipeline *pipeline, char *error, size_t error_size)
{
    int pipe_count = 0;
    int index = 0;

    for (int k = start; k < end; k++)
        if (tokens->items[k].type == TOKEN_PIPE)
            pipe_count++;

    memset(pipeline, 0, sizeof(*pipeline));
    pipeline->commands = calloc((size_t)pipe_count + 1, sizeof(Command));
    pipeline->command_count = pipe_count + 1;

    Command *command = &pipeline->commands[0];

    for (int k = start; k < end; k++)
    {
        const Token *token = &tokens->items[k];

        if (token->type == TOKEN_WORD)
        {
            if (k == start && strcmp(token->text, "!") == 0)
            {
                pipeline->negate = 1;
                continue;
            }

            command->words = realloc(command->words, (size_t)(command->word_count + 1) * sizeof(char *));
            command->words[command->word_count++] = token->text;
        }
        else if (token->type == TOKEN_REDIRECT)
        {
            Redirection redirection;

            memset(&redirection, 0, sizeof(redirection));
            redirection.kind = token->redirect_kind;
            redirection.fd = token->redirect_fd;
            redirection.source_fd = token->redirect_source_fd;
            redirection.both = token->redirect_both;

            if (token->redirect_kind != REDIRECT_DUPLICATE)
            {
                if (k + 1 >= end || tokens->items[k + 1].type != TOKEN_WORD)
                {
                    snprintf(error, error_size, "syntax error near unexpected token `%s'",
                             k + 1 < end ? token_name(&tokens->items[k + 1]) : "newline");
                    pipeline_free(pipeline);
                    return -1;
                }

                redirection.target = tokens->items[k + 1].text;
                k++;
            }

            command->redirections = realloc(command->redirections,
                                            (size_t)(command->redirection_count + 1) * sizeof(Redirection));
            command->redirections[command->redirection_count++] = redirection;
        }
        else if (token->type == TOKEN_PIPE)
        {
            if (command->word_count == 0 && command->redirection_count == 0)
            {
                snprintf(error, error_size, "syntax error near unexpected token `|'");
                pipeline_free(pipeline);
                return -1;
            }

            command = &pipeline->commands[++index];
        }
    }

    if (command->word_count == 0 && command->redirection_count == 0)
    {
        snprintf(error, error_size, "syntax error near unexpected token `%s'",
                 end < tokens->count ? token_name(&tokens->items[end]) : "newline");
        pipeline_free(pipeline);
        return -1;
    }

    pipeline->text = strndup(source + tokens->items[start].start,
                             (size_t)(tokens->items[end - 1].end - tokens->items[start].start));

    return 0;
}


/* Should the commands we are reading right now be executed? */
static int is_executing(IfFrame *frames, int depth)
{
    if (depth == 0)
        return 1;

    IfFrame *top = &frames[depth - 1];

    if (top->in_condition)
        return top->parent_active && !top->taken;

    return top->active;
}


/*
   Reads a command line or a whole script. With dry_run only the syntax is checked, nothing runs.
   Returns -1 (and fills error) for a syntax error, otherwise 0 and the exit status in *status.
*/
static int interpret(Shell *shell, const char *text, int dry_run, char *error, size_t error_size, int *status)
{
    TokenList tokens;
    IfFrame frames[MAX_IF_DEPTH];
    int depth = 0;
    int skip_next = 0;      /* set by && and || */
    int i = 0;

    *status = shell->last_status;

    TokenizeResult result = tokenize(text, &tokens, error, error_size);

    if (result == TOKENIZE_INCOMPLETE)
    {
        snprintf(error, error_size, "syntax error: unexpected end of file");
        return -1;
    }

    if (result == TOKENIZE_ERROR)
        return -1;

    while (i < tokens.count)
    {
        Token *token = &tokens.items[i];

        if (token->type == TOKEN_NEWLINE || token->type == TOKEN_SEMICOLON)
        {
            i++;
            continue;
        }

        if (token->type == TOKEN_WORD && is_keyword(token->text))
        {
            const char *word = token->text;
            IfFrame *top = depth > 0 ? &frames[depth - 1] : NULL;

            if (strcmp(word, "if") == 0)
            {
                if (depth == MAX_IF_DEPTH)
                {
                    snprintf(error, error_size, "if blocks are nested too deeply");
                    tokens_free(&tokens);
                    return -1;
                }

                memset(&frames[depth], 0, sizeof(IfFrame));
                frames[depth].parent_active = is_executing(frames, depth);
                frames[depth].in_condition = 1;
                frames[depth].condition_status = 1;
                depth++;
            }
            else if (top == NULL || (strcmp(word, "then") == 0 && !top->in_condition) ||
                     (strcmp(word, "then") != 0 && top->in_condition) ||
                     ((strcmp(word, "elif") == 0 || strcmp(word, "else") == 0) && top->saw_else))
            {
                snprintf(error, error_size, "syntax error near unexpected token `%s'", word);
                tokens_free(&tokens);
                return -1;
            }
            else if (strcmp(word, "then") == 0)
            {
                top->in_condition = 0;
                top->active = top->parent_active && !top->taken && top->condition_status == 0;

                if (top->active)
                    top->taken = 1;
            }
            else if (strcmp(word, "elif") == 0)
            {
                top->active = 0;
                top->in_condition = 1;
                top->condition_status = 1;
            }
            else if (strcmp(word, "else") == 0)
            {
                top->saw_else = 1;
                top->active = top->parent_active && !top->taken;

                if (top->active)
                    top->taken = 1;
            }
            else    /* fi */
                depth--;

            i++;
            continue;
        }

        /* one pipeline: everything up to && || ; & or a newline */
        int end = i;

        while (end < tokens.count && !is_separator(tokens.items[end].type))
            end++;

        if (end == i)
        {
            snprintf(error, error_size, "syntax error near unexpected token `%s'", token_name(token));
            tokens_free(&tokens);
            return -1;
        }

        Pipeline pipeline;

        if (build_pipeline(&tokens, i, end, text, &pipeline, error, error_size) == -1)
        {
            tokens_free(&tokens);
            return -1;
        }

        Token *separator = end < tokens.count ? &tokens.items[end] : NULL;

        if (separator != NULL && separator->type == TOKEN_BACKGROUND)
            pipeline.background = 1;

        if (!dry_run && is_executing(frames, depth) && !skip_next)
        {
            *status = run_pipeline(shell, &pipeline);

            if (pipeline.negate)
                *status = (*status == 0);

            shell->last_status = *status;

            if (depth > 0 && frames[depth - 1].in_condition)
                frames[depth - 1].condition_status = *status;
        }

        pipeline_free(&pipeline);

        if (separator != NULL && separator->type == TOKEN_AND)
            skip_next = (*status != 0);
        else if (separator != NULL && separator->type == TOKEN_OR)
            skip_next = (*status == 0);
        else
            skip_next = 0;

        if (!dry_run && (shell->interrupted || shell->quit || shell->exit_requested))
            break;

        i = end + 1;
    }

    tokens_free(&tokens);

    if (depth > 0 && !shell->interrupted && !shell->exit_requested)
    {
        snprintf(error, error_size, "syntax error: unexpected end of file (missing `fi')");
        return -1;
    }

    return 0;
}


/* Check the syntax of text and then run it. Returns the exit status. */
int run_text(Shell *shell, const char *text)
{
    char error[256] = "";
    int status = 0;

    if (interpret(shell, text, 1, error, sizeof(error), &status) == -1)
    {
        shell_say(shell, 2, "terminator: %s\n", error);
        shell->last_status = 2;
        return 2;
    }

    interpret(shell, text, 0, error, sizeof(error), &status);
    shell->last_status = status;

    return status;
}


/* Run a script file with its own $0 $1 $2 ... (arguments == NULL keeps the current ones). */
int run_script_file(Shell *shell, const char *path, char **arguments, int argument_count)
{
    char full_path[PATH_MAX];
    char **saved_arguments = shell->arguments;
    int saved_count = shell->argument_count;

    shell_make_absolute(shell, path, full_path, sizeof(full_path));

    FILE *file = fopen(full_path, "r");

    if (file == NULL)
    {
        shell_say(shell, 2, "terminator: %s: %s\n", path, strerror(errno));
        return 127;
    }

    size_t length = 0;
    size_t capacity = 4096;
    char *text = malloc(capacity);

    while (!feof(file))
    {
        if (length + 1024 + 1 > capacity)
        {
            capacity *= 2;
            text = realloc(text, capacity);
        }

        length += fread(text + length, 1, 1024, file);
    }

    text[length] = '\0';
    fclose(file);

    if (arguments != NULL)
    {
        shell->arguments = calloc((size_t)argument_count, sizeof(char *));
        shell->argument_count = argument_count;

        for (int i = 0; i < argument_count; i++)
            shell->arguments[i] = strdup(arguments[i]);
    }

    int status = run_text(shell, text);

    if (arguments != NULL)
    {
        for (int i = 0; i < argument_count; i++)
            free(shell->arguments[i]);

        free(shell->arguments);
        shell->arguments = saved_arguments;
        shell->argument_count = saved_count;
    }

    free(text);

    return status;
}
