#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>

#include "protocol.h"

#define MAX_MESSAGE_LENGTH (1 << 20)

/* Write every byte, even if write() only takes part of them. */
static int write_exactly(int fd, const char *data, size_t length)
{
    size_t done = 0;

    while (done < length)
    {
        ssize_t written = write(fd, data + done, length - done);

        if (written < 0)
        {
            if (errno == EINTR)
                continue;

            return -1;
        }

        done += (size_t)written;
    }

    return 0;
}


/* Read exactly length bytes. End of file counts as a failure. */
static int read_exactly(int fd, char *buffer, size_t length)
{
    size_t done = 0;

    while (done < length)
    {
        ssize_t bytes = read(fd, buffer + done, length - done);

        if (bytes < 0)
        {
            if (errno == EINTR)
                continue;

            return -1;
        }

        if (bytes == 0)
            return -1;

        done += (size_t)bytes;
    }

    return 0;
}


int protocol_send(int fd, char type, const char *data, int length)
{
    char header[1 + sizeof(int)];

    header[0] = type;
    memcpy(header + 1, &length, sizeof(int));

    if (write_exactly(fd, header, sizeof(header)) == -1)
        return -1;

    if (length > 0 && write_exactly(fd, data, (size_t)length) == -1)
        return -1;

    return 0;
}


int protocol_receive(int fd, Message *message)
{
    char header[1 + sizeof(int)];

    if (read_exactly(fd, header, sizeof(header)) == -1)
        return -1;

    message->type = header[0];
    memcpy(&message->length, header + 1, sizeof(int));

    if (message->length < 0 || message->length > MAX_MESSAGE_LENGTH)
        return -1;

    message->data = malloc((size_t)message->length + 1);

    if (message->data == NULL)
        return -1;

    if (read_exactly(fd, message->data, (size_t)message->length) == -1)
    {
        free(message->data);
        message->data = NULL;
        return -1;
    }

    message->data[message->length] = '\0';

    return 0;
}
