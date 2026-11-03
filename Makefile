CC      = gcc
CFLAGS  = -Wall -Wextra -g -Iinclude -pthread
LDLIBS  = -lX11 -pthread

SOURCES = main.c $(wildcard src/*.c)

terminator:  $(SOURCES)
	$(CC) $(CFLAGS) -o $@ $(SOURCES) $(LDLIBS)

clean:
	rm -f terminator

.PHONY: clean
