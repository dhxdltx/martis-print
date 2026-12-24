# Build libsane-hpm1136.so as a self-contained SANE backend module.
CC      ?= gcc
CFLAGS  ?= -Os -fPIC -Wall
LDFLAGS ?=

SOVER := 1
VER   := 1.0.0

SRCS := backend/hpm1136.c \
        backend/sane_strstatus.c \
        sanei/sanei_init_debug.c \
        sanei/sanei_constrain_value.c \
        sanei/sanei_config.c

OBJS := $(SRCS:.c=.o)

all: libsane-hpm1136.so.$(VER)

$(OBJS): %.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

libsane-hpm1136.so.$(VER): $(OBJS)
	$(CC) $(CFLAGS) -shared -Wl,-soname,libsane-hpm1136.so.$(SOVER) \
		-o $@ $(OBJS) $(LDFLAGS) -lusb-1.0 -lm

clean:
	rm -f $(OBJS) libsane-hpm1136.so.*

.PHONY: all clean
