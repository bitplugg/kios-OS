# Makefile для kpm (Kid Package Manager)
# Билд: make           (динамическая)
#       make STATIC=1  (статическая сборка — musl-совместимо, libc-only)
#       make install   (установить в системе)

CC = gcc
CFLAGS = -Wall -Wextra -O2 -std=c11
LDFLAGS_DYN = -s
LDFLAGS_STATIC = -static -s

# Исходники и цели
SRCS = kpm.c
OBJS = $(SRCS:.c=.o)
TARGET = kpm
STATIC_TARGET = kpm-static

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(LDFLAGS_DYN) -o $@ $(OBJS)

$(STATIC_TARGET): $(OBJS)
	$(CC) $(LDFLAGS_STATIC) -o $@ $(OBJS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

install: $(TARGET)
	install -m 755 $(TARGET) /usr/local/bin/kpm

install-static: $(STATIC_TARGET)
	install -m 755 $(STATIC_TARGET) /usr/local/bin/kpm

clean:
	rm -f $(OBJS) $(TARGET) $(STATIC_TARGET)

.PHONY: all clean install install-static