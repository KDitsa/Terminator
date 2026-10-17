CC = gcc
CFLAGS = -Wall -Wextra -Iinclude
LDLIBS = -lX11

SRC = main.c \
      src/gui/gui.c \
      src/gui/tabs.c \
	  src/shell/builtins.c \
	  src/shell/parser.c \
	  src/shell/expander.c \
      src/execution/executor.c

TARGET = terminator

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) $(SRC) -o $(TARGET) $(LDLIBS)

clean:
	rm -f $(TARGET)