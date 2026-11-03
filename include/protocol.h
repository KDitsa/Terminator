#ifndef PROTOCOL_H
#define PROTOCOL_H

/*
   The GUI and every tab's shell talk through two pipes. Each message is
   one type character, an int length and then that many bytes of data.
   Thread mode and process mode use exactly the same messages.
*/

/* GUI -> shell */
#define MSG_RUN_LINE    'L'     /* a complete command line to execute */
#define MSG_INPUT       'I'     /* a line typed for the program that is running */
#define MSG_INTERRUPT   'C'     /* Ctrl+C */
#define MSG_SUSPEND     'Z'     /* Ctrl+Z */
#define MSG_EOF         'F'     /* Ctrl+D while a program is running */
#define MSG_QUIT        'Q'     /* the tab is being closed */

/* shell -> GUI */
#define MSG_OUTPUT      'O'     /* text to draw */
#define MSG_DIRECTORY   'W'     /* the tab's current directory changed */
#define MSG_READY       'R'     /* the command finished, show the prompt */
#define MSG_EXIT        'X'     /* the user ran exit */

typedef struct
{
    char type;
    int length;
    char *data;     /* always ends with '\0', free it after use */

} Message;

int protocol_send(int fd, char type, const char *data, int length);
int protocol_receive(int fd, Message *message);

#endif
