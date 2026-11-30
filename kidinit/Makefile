# kidinit — Makefile
#
# Цели:
#   make            — собрать kidinit и kidinit-run (cc -Wall -Wextra -O2)
#   make clean      — удалить объектники и бинарники
#   make install    — установить бинарники (DESTDIR поддерживается)
#   make install-examples — установить пример /etc (init.d, runlevels, conf.d)
#
# Переменные:
#   STATIC=1        — статическая линковка (удобно для минимального образа)
#   CC, CFLAGS, DESTDIR, SBINDIR, ETCDIR — стандартные/переопределяемые

CC      ?= cc
CFLAGS  ?= -std=c99 -O2 -Wall -Wextra
CPPFLAGS += -D_POSIX_C_SOURCE=200809L
LDFLAGS ?=

# статическая сборка: make STATIC=1
ifeq ($(STATIC),1)
LDFLAGS += -static
endif

SBINDIR ?= /sbin
ETCDIR  ?= /etc

# объекты ядра init
INIT_OBJS = kidinit.o service.o depgraph.o runner.o
# все заголовки (пересборка при любом изменении)
HDRS = log.h shprog.h service.h depgraph.h runner.h

all: kidinit kidinit-run

kidinit: $(INIT_OBJS)
	$(CC) $(CFLAGS) -o $@ $(INIT_OBJS) $(LDFLAGS)

kidinit-run: kidinit-run.o
	$(CC) $(CFLAGS) -o $@ kidinit-run.o $(LDFLAGS)

%.o: %.c $(HDRS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

install: all
	install -d $(DESTDIR)$(SBINDIR)
	install -m 755 kidinit kidinit-run $(DESTDIR)$(SBINDIR)/

# примеры целевой системы: /etc/init.d, /etc/runlevels, /etc/conf.d
install-examples: all
	install -d $(DESTDIR)$(ETCDIR)
	cp -a examples/etc/. $(DESTDIR)$(ETCDIR)/
	@for f in $(DESTDIR)$(ETCDIR)/init.d/*; do \
		chmod +x "$$f" 2>/dev/null || true; \
	done

clean:
	rm -f $(INIT_OBJS) kidinit-run.o kidinit kidinit-run

.PHONY: all install install-examples clean
