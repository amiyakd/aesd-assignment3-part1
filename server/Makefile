CC = $(CROSS_COMPILE)gcc

CFLAGS = -Wall -Werror -Wextra -std=gnu11

TARGET = aesdsocket
SRCS = aesdsocket.c

all: $(TARGET)

default: all

$(TARGET): $(SRCS)
	$(CC) $(CFLAGS) -o $(TARGET) $(SRCS)

clean:
	rm -f $(TARGET)

.PHONY: all default clean
