#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <glob.h>
#include <unistd.h>

#include "shell.h"

/*
   The assignment's example shows that a backslash before a newline INSIDE double quotes keeps
   the newline (real bash removes both). Set this to 0 to get the real bash behaviour.
*/
#define KEEP_NEWLINE_AFTER_BACKSLASH_IN_QUOTES 1

/* The text of a word while it is being expanded. quoted[i] is 1 when text[i] came from
   quotes (or a backslash), so it must not be split into words or used as a * ? pattern. */
typedef struct
{
    char *text;
    char *quoted;
    int length;
    int capacity;
    int has_quotes;

} Builder;


static void builder_add(Builder *builder, char c, int quoted)
{
    if (builder->length + 1 >= builder->capacity)
    {
        builder->capacity = builder->capacity == 0 ? 64 : builder->capacity * 2;
        builder->text = realloc(builder->text, (size_t)builder->capacity);
        builder->quoted = realloc(builder->quoted, (size_t)builder->capacity);
    }

    builder->text[builder->length] = c;
    builder->quoted[builder->length] = (char)quoted;
    builder->length++;
    builder->text[builder->length] = '\0';
}


static void builder_add_string(Builder *builder, const char *text, int quoted)
{
    for (const char *c = text; *c != '\0'; c++)
        builder_add(builder, *c, quoted);
}


/* The value of $NAME, $1, $?, $# ... as a new string ("" when unset). */
static char *lookup_value(Shell *shell, const char *name)
{
    char number[32];

    if (isdigit((unsigned char)name[0]))
    {
        int index = atoi(name);

        return strdup(index < shell->argument_count ? shell->arguments[index] : "");
    }

    if (strcmp(name, "?") == 0)
    {
        snprintf(number, sizeof(number), "%d", shell->last_status);
        return strdup(number);
    }

    if (strcmp(name, "#") == 0)
    {
        snprintf(number, sizeof(number), "%d", shell->argument_count - 1);
        return strdup(number);
    }

    if (strcmp(name, "$") == 0)
    {
        snprintf(number, sizeof(number), "%d", (int)getpid());
        return strdup(number);
    }

    if (strcmp(name, "@") == 0 || strcmp(name, "*") == 0)
    {
        char *all = strdup("");

        for (int i = 1; i < shell->argument_count; i++)
        {
            all = realloc(all, strlen(all) + strlen(shell->arguments[i]) + 2);

            if (i > 1)
                strcat(all, " ");

            strcat(all, shell->arguments[i]);
        }

        return all;
    }

    const char *value = shell_get_variable(shell, name);

    return strdup(value != NULL ? value : "");
}


/* Run a command substitution and add its output (without trailing newlines). */
static void add_substitution(Shell *shell, const char *body, Builder *builder, int quoted)
{
    char *output = run_substitution(shell, body);
    int length = (int)strlen(output);

    while (length > 0 && output[length - 1] == '\n')
        length--;

    output[length] = '\0';
    builder_add_string(builder, output, quoted);
    free(output);
}


/* ---------- arithmetic: $(( 1 + x * 2 )) ---------- */

static long parse_sum(Shell *shell, const char **text);


static void skip_spaces(const char **text)
{
    while (**text == ' ' || **text == '\t' || **text == '\n')
        (*text)++;
}


/* A number, a variable name, a ( group ) or a minus sign. */
static long parse_primary(Shell *shell, const char **text)
{
    skip_spaces(text);

    if (**text == '(')
    {
        (*text)++;

        long value = parse_sum(shell, text);

        skip_spaces(text);

        if (**text == ')')
            (*text)++;

        return value;
    }

    if (**text == '-')
    {
        (*text)++;
        return -parse_primary(shell, text);
    }

    if (**text == '+')
    {
        (*text)++;
        return parse_primary(shell, text);
    }

    if (**text == '$')
        (*text)++;

    if (isalpha((unsigned char)**text) || **text == '_')
    {
        char name[128];
        int length = 0;

        while ((isalnum((unsigned char)**text) || **text == '_') && length < 127)
            name[length++] = *(*text)++;

        name[length] = '\0';

        char *value = lookup_value(shell, name);
        long number = strtol(value, NULL, 10);

        free(value);
        return number;
    }

    char *end;
    long number = strtol(*text, &end, 10);

    *text = end;

    return number;
}


static long parse_product(Shell *shell, const char **text)
{
    long value = parse_primary(shell, text);

    while (1)
    {
        skip_spaces(text);

        char operator = **text;

        if (operator != '*' && operator != '/' && operator != '%')
            return value;

        (*text)++;

        long right = parse_primary(shell, text);

        if (operator == '*')
            value *= right;
        else if (right == 0)
        {
            shell_say(shell, 2, "terminator: division by 0\n");
            value = 0;
        }
        else if (operator == '/')
            value /= right;
        else
            value %= right;
    }
}


static long parse_sum(Shell *shell, const char **text)
{
    long value = parse_product(shell, text);

    while (1)
    {
        skip_spaces(text);

        if (**text == '+')
        {
            (*text)++;
            value += parse_product(shell, text);
        }
        else if (**text == '-')
        {
            (*text)++;
            value -= parse_product(shell, text);
        }
        else
            return value;
    }
}


/* raw[*position] is a '$'. Expands what follows it and moves *position past it. */
static void expand_dollar(Shell *shell, const char *raw, int *position, Builder *builder, int quoted)
{
    int i = *position;
    char next = raw[i + 1];
    char *value = NULL;

    if (next == '(' && raw[i + 2] == '(')
    {
        int end = skip_command_substitution(raw, i);

        if (end != -1 && end - i >= 5 && raw[end - 2] == ')')
        {
            char *expression = strndup(raw + i + 3, (size_t)(end - i - 5));
            const char *cursor = expression;
            char number[32];

            snprintf(number, sizeof(number), "%ld", parse_sum(shell, &cursor));
            builder_add_string(builder, number, quoted);
            free(expression);
            *position = end;
            return;
        }
    }

    if (next == '(')
    {
        int end = skip_command_substitution(raw, i);

        if (end != -1)
        {
            char *body = strndup(raw + i + 2, (size_t)(end - i - 3));

            add_substitution(shell, body, builder, quoted);
            free(body);
            *position = end;
            return;
        }
    }
    else if (next == '{' && strchr(raw + i, '}') != NULL)
    {
        const char *close = strchr(raw + i, '}');
        char *inner = strndup(raw + i + 2, (size_t)(close - raw - i - 2));
        char *default_part = strstr(inner, ":-");

        if (inner[0] == '#')                        /* ${#NAME}: length */
        {
            char *text = lookup_value(shell, inner + 1);
            char number[32];

            snprintf(number, sizeof(number), "%d", (int)strlen(text));
            builder_add_string(builder, number, quoted);
            free(text);
        }
        else
        {
            if (default_part != NULL)               /* ${NAME:-default} */
                *default_part = '\0';

            value = lookup_value(shell, inner);

            if (default_part != NULL && value[0] == '\0')
            {
                int count;
                char **fields = expand_word(shell, default_part + 2, 0, &count);

                free(value);
                value = strdup(fields[0]);
                expand_free(fields, count);
            }

            builder_add_string(builder, value, quoted);
            free(value);
        }

        free(inner);
        *position = (int)(close - raw) + 1;
        return;
    }
    else if (isalpha((unsigned char)next) || next == '_')
    {
        int end = i + 1;

        while (isalnum((unsigned char)raw[end]) || raw[end] == '_')
            end++;

        char *name = strndup(raw + i + 1, (size_t)(end - i - 1));

        value = lookup_value(shell, name);
        builder_add_string(builder, value, quoted);
        free(value);
        free(name);
        *position = end;
        return;
    }
    else if (isdigit((unsigned char)next) || (next != '\0' && strchr("?#$@*", next) != NULL))
    {
        char name[2] = { next, '\0' };

        value = lookup_value(shell, name);
        builder_add_string(builder, value, quoted);
        free(value);
        *position = i + 2;
        return;
    }

    /* a lone $ is just a dollar sign */
    builder_add(builder, '$', quoted);
    *position = i + 1;
}


/* raw[*position] is a backtick. */
static void expand_backticks(Shell *shell, const char *raw, int *position, Builder *builder, int quoted)
{
    int end = skip_backticks(raw, *position);

    if (end == -1)
    {
        builder_add(builder, '`', quoted);
        (*position)++;
        return;
    }

    /* inside backticks \$ \` and \\ stand for $ ` and \ */
    char *body = malloc((size_t)(end - *position));
    int length = 0;

    for (int i = *position + 1; i < end - 1; i++)
    {
        if (raw[i] == '\\' && (raw[i + 1] == '$' || raw[i + 1] == '`' || raw[i + 1] == '\\'))
            i++;

        body[length++] = raw[i];
    }

    body[length] = '\0';
    add_substitution(shell, body, builder, quoted);
    free(body);
    *position = end;
}


/* Add the glob special characters in text with a backslash in front. */
static void append_escaped(char *destination, const char *text)
{
    char *out = destination + strlen(destination);

    for (const char *c = text; *c != '\0'; c++)
    {
        if (strchr("*?[]\\", *c) != NULL)
            *out++ = '\\';

        *out++ = *c;
    }

    *out = '\0';
}


static void add_to_list(char ***list, int *count, char *text)
{
    *list = realloc(*list, (size_t)(*count + 1) * sizeof(char *));
    (*list)[(*count)++] = text;
}


/* Add one finished word. A word with an unquoted * ? [ is replaced by the matching file names
   of the tab's directory (if no file matches it stays as typed). */
static void add_field(Shell *shell, char ***list, int *count, const char *text, const char *quoted, int length)
{
    int has_pattern = 0;

    for (int i = 0; i < length; i++)
        if (!quoted[i] && (text[i] == '*' || text[i] == '?' || text[i] == '['))
            has_pattern = 1;

    if (length == 1 && text[0] == '[')      /* the test command */
        has_pattern = 0;

    if (has_pattern)
    {
        char *pattern = calloc(1, strlen(shell->cwd) * 2 + (size_t)length * 2 + 4);
        int relative = text[0] != '/';
        glob_t matches;

        if (relative)
        {
            append_escaped(pattern, shell->cwd);
            strcat(pattern, strcmp(shell->cwd, "/") == 0 ? "" : "/");
        }

        char *out = pattern + strlen(pattern);

        for (int i = 0; i < length; i++)
        {
            if (quoted[i] && strchr("*?[]\\", text[i]) != NULL)
                *out++ = '\\';

            *out++ = text[i];
        }

        *out = '\0';

        if (glob(pattern, 0, NULL, &matches) == 0 && matches.gl_pathc > 0)
        {
            size_t prefix = 0;

            if (relative)
                prefix = strlen(shell->cwd) + (strcmp(shell->cwd, "/") == 0 ? 0 : 1);

            for (size_t i = 0; i < matches.gl_pathc; i++)
                add_to_list(list, count, strdup(matches.gl_pathv[i] + prefix));

            globfree(&matches);
            free(pattern);
            return;
        }

        globfree(&matches);
        free(pattern);
    }

    add_to_list(list, count, strndup(text, (size_t)length));
}


char **expand_word(Shell *shell, const char *raw, int split, int *count)
{
    Builder builder = { NULL, NULL, 0, 0, 0 };
    char **fields = NULL;
    int i = 0;

    *count = 0;
    builder_add(&builder, 'x', 0);      /* makes sure the buffers exist */
    builder.length = 0;
    builder.text[0] = '\0';

    /* ~ and ~/dir */
    if (raw[0] == '~' && (raw[1] == '\0' || raw[1] == '/'))
    {
        const char *home = shell_get_variable(shell, "HOME");

        if (home != NULL)
        {
            builder_add_string(&builder, home, 1);
            i = 1;
        }
    }

    while (raw[i] != '\0')
    {
        char c = raw[i];

        if (c == '\\')
        {
            if (raw[i + 1] == '\0')
            {
                builder_add(&builder, '\\', 1);
                i++;
            }
            else if (raw[i + 1] == '\n')    /* line joining */
                i += 2;
            else
            {
                builder_add(&builder, raw[i + 1], 1);
                i += 2;
            }
        }
        else if (c == '\'')
        {
            builder.has_quotes = 1;
            i++;

            while (raw[i] != '\0' && raw[i] != '\'')
                builder_add(&builder, raw[i++], 1);

            if (raw[i] == '\'')
                i++;
        }
        else if (c == '"')
        {
            builder.has_quotes = 1;
            i++;

            while (raw[i] != '\0' && raw[i] != '"')
            {
                if (raw[i] == '\\' && raw[i + 1] != '\0' && strchr("$`\"\\", raw[i + 1]) != NULL)
                {
                    builder_add(&builder, raw[i + 1], 1);
                    i += 2;
                }
                else if (raw[i] == '\\' && raw[i + 1] == '\n')
                {
                    if (KEEP_NEWLINE_AFTER_BACKSLASH_IN_QUOTES)
                        builder_add(&builder, '\n', 1);

                    i += 2;
                }
                else if (raw[i] == '$')
                    expand_dollar(shell, raw, &i, &builder, 1);
                else if (raw[i] == '`')
                    expand_backticks(shell, raw, &i, &builder, 1);
                else
                    builder_add(&builder, raw[i++], 1);
            }

            if (raw[i] == '"')
                i++;
        }
        else if (c == '$')
            expand_dollar(shell, raw, &i, &builder, 0);
        else if (c == '`')
            expand_backticks(shell, raw, &i, &builder, 0);
        else
        {
            builder_add(&builder, c, 0);
            i++;
        }
    }

    if (!split)
    {
        add_to_list(&fields, count, strndup(builder.text, (size_t)builder.length));
    }
    else
    {
        /* split at unquoted white space, then expand * ? [ in every piece */
        int in_field = 0;
        int field_start = 0;

        for (int k = 0; k <= builder.length; k++)
        {
            int is_space = k < builder.length && !builder.quoted[k] &&
                           (builder.text[k] == ' ' || builder.text[k] == '\t' || builder.text[k] == '\n');

            if (k == builder.length || is_space)
            {
                if (in_field)
                    add_field(shell, &fields, count, builder.text + field_start,
                              builder.quoted + field_start, k - field_start);

                in_field = 0;
            }
            else if (!in_field)
            {
                in_field = 1;
                field_start = k;
            }
        }

        /* "" and "$EMPTY" are real (empty) arguments */
        if (*count == 0 && builder.has_quotes)
            add_to_list(&fields, count, strdup(""));
    }

    free(builder.text);
    free(builder.quoted);

    return fields;
}


void expand_free(char **fields, int count)
{
    for (int i = 0; i < count; i++)
        free(fields[i]);

    free(fields);
}
