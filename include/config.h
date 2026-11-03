#ifndef CONFIG_H
#define CONFIG_H

/* Window */
#define WINDOW_WIDTH            900
#define WINDOW_HEIGHT           600
#define TAB_BAR_HEIGHT          30
#define MAX_TABS                16

/* Text buffers */
#define MAX_INPUT_SIZE          8192
#define MAX_OUTPUT_LINES        10000

/* Shell */
#define MAX_JOBS                64
#define MAX_IF_DEPTH            64
#define MULTIWATCH_INTERVAL     2       /* seconds between two runs of a command */

/* History */
#define HISTORY_SIZE            10000   /* commands kept in the history file */
#define HISTORY_SHOWN           1000    /* commands printed by the history command */
#define HISTORY_ENTRY_SIZE      2048

/* Prompts */
#define PROMPT                  "user@terminator> "
#define CONTINUATION_PROMPT     "> "

#endif
