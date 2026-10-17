#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "expander.h"
#include "tabs.h"

static char *run_subcommand(Tab *tab, const char *cmd_str) 
{
    size_t cmd_len = strlen(cmd_str);
    size_t cwd_len = strlen(tab->cwd);
    
    // Allocate buffer large enough for "cd <cwd> && <cmd_str>" plus formatting bytes
    size_t wrapped_size = cwd_len + cmd_len + 16;
    char *wrapped_cmd = malloc(wrapped_size);
    if (!wrapped_cmd) return strdup("");

    snprintf(wrapped_cmd, wrapped_size, "cd %s && %s", tab->cwd, cmd_str);
    
    FILE *fp = popen(wrapped_cmd, "r");
    free(wrapped_cmd);

    if (!fp) return strdup("");

    char *output = malloc(16384);
    size_t total = 0;
    char buf[1024];
    output[0] = '\0';

    while (fgets(buf, sizeof(buf), fp) != NULL) {
        size_t len = strlen(buf);
        if (total + len < 16383) {
            strcpy(output + total, buf);
            total += len;
        }
    }
    pclose(fp);

    // Strip trailing newlines so substitution output embeds cleanly
    while (total > 0 && (output[total - 1] == '\n' || output[total - 1] == '\r')) {
        output[--total] = '\0';
    }
    return output;
}

// Perform command substitution recursively (innermost first)
static void process_command_substitutions(Tab *tab, char *str, size_t max_len) 
{
    while (1) {
        char *start_sub = NULL;
        int is_backtick = 0;
        char *p = str;
        
        while (*p != '\0') 
        {
            if (*p == '$' && *(p + 1) == '(') {
                start_sub = p;
                is_backtick = 0;
                char *q = p + 2;
                while (*q != '\0') 
                {
                    if (*q == '$' && *(q + 1) == '(') {
                        start_sub = q;
                        p = q;
                    }
                    q++;
                }
                break;
            } 
            else if (*p == '`') 
            {
                start_sub = p;
                is_backtick = 1;
                break;
            }
            p++;
        }

        if (!start_sub) break;

        char *end_sub = NULL;
        if (!is_backtick) 
        {
            int paren_count = 1;
            char *q = start_sub + 2;

            while (*q != '\0' && paren_count > 0) 
            {
                if (*q == '(') paren_count++;
                else if (*q == ')') paren_count--;
                if (paren_count == 0) {
                    end_sub = q;
                    break;
                }
                q++;
            }

            if (!end_sub) break;

            size_t inner_len = end_sub - (start_sub + 2);
            char *inner_cmd = malloc(inner_len + 1);
            memcpy(inner_cmd, start_sub + 2, inner_len);
            inner_cmd[inner_len] = '\0';

            char *sub_output = run_subcommand(tab, inner_cmd);
            free(inner_cmd);

            size_t left_len = start_sub - str;
            char *temp = malloc(max_len);
            snprintf(temp, max_len, "%.*s%s%s", (int)left_len, str, sub_output, end_sub + 1);
            strncpy(str, temp, max_len);
            free(temp);
            free(sub_output);
        } 
        else 
        {
            char *q = start_sub + 1;
            while (*q != '\0' && *q != '`') 
            {
                q++;
            }
            if (*q != '`') break;
            end_sub = q;

            size_t inner_len = end_sub - (start_sub + 1);
            char *inner_cmd = malloc(inner_len + 1);
            memcpy(inner_cmd, start_sub + 1, inner_len);
            inner_cmd[inner_len] = '\0';

            char *sub_output = run_subcommand(tab, inner_cmd);
            free(inner_cmd);

            size_t left_len = start_sub - str;
            char *temp = malloc(max_len);
            snprintf(temp, max_len, "%.*s%s%s", (int)left_len, str, sub_output, end_sub + 1);
            strncpy(str, temp, max_len);
            free(temp);
            free(sub_output);
        }
    }
}

// Expand variables ($VAR,$?) respecting single quotes (literal) vs double quotes (expanded)
static void process_variable_expansion(Tab *tab, const char *src, char *dest, size_t dest_size) 
{
    int in_single_quote = 0;
    int in_double_quote = 0;
    size_t d_idx = 0;

    for (size_t i = 0; src[i] != '\0' && d_idx < dest_size - 1; i++) 
    {
        char c = src[i];

        if (c == '\'' && !in_double_quote) 
        {
            in_single_quote = !in_single_quote;
            dest[d_idx++] = c;
        } 
        else if (c == '"' && !in_single_quote) 
        {
            in_double_quote = !in_double_quote;
            dest[d_idx++] = c;
        } 
        else if (c == '$' && !in_single_quote) 
        {
            i++;
            if (src[i] == '?') 
            {
                char val[32];
                snprintf(val, sizeof(val), "%d", tab ? tab->last_status : 0);
                for (int v = 0; val[v] != '\0' && d_idx < dest_size - 1; v++) {
                    dest[d_idx++] = val[v];
                }
            } 
            else if (src[i] != '\0' && (src[i] == '_' || (src[i] >= 'A' && src[i] <= 'Z') || (src[i] >= 'a' && src[i] <= 'z'))) 
            {
                char var_name[128];
                int v_idx = 0;
                while (src[i] != '\0' && (src[i] == '_' || (src[i] >= 'A' && src[i] <= 'Z') || (src[i] >= 'a' && src[i] <= 'z') || (src[i] >= '0' && src[i] <= '9'))) {
                    if (v_idx < 127) var_name[v_idx++] = src[i];
                    i++;
                }
                var_name[v_idx] = '\0';
                i--;

                const char *env_val = getenv(var_name);
                if (env_val) {
                    for (int e = 0; env_val[e] != '\0' && d_idx < dest_size - 1; e++) {
                        dest[d_idx++] = env_val[e];
                    }
                }
            } 
            else 
            {
                dest[d_idx++] = '$';
                i--;
            }
        } 
        else 
        {
            dest[d_idx++] = c;
        }
    }
    dest[d_idx] = '\0';
}

void expand_and_substitute(Tab *tab, const char *input, char *output, size_t output_size) 
{
    char work_buf[8192];
    strncpy(work_buf, input, sizeof(work_buf));
    work_buf[sizeof(work_buf) - 1] = '\0';

    // 1. Command substitution first (innermost first)
    process_command_substitutions(tab, work_buf, sizeof(work_buf));

    // 2. Variable expansion ($VAR,$?) respecting single vs double quotes
    process_variable_expansion(tab, work_buf, output, output_size);
}