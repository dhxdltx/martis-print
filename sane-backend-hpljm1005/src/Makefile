# Build libsane-hpljm1005.so as a self-contained SANE backend module.
#
# Only the hpljm1005 backend, sane_strstatus and the four sanei modules it
# needs are compiled in; everything else (libusb, libc) is linked normally.
# This keeps the module at ~60 KB, which matters on MT7621 class routers.
#
# The sources are vendored from sane-backends 1.4.0 because that release
# rewrote the line buffer handling (struct buffer_s, data_width) and is the
# first one that reliably reports the frame geometry of an M1005 page.

CC      ?= gcc
CFLAGS  ?= -Os -fPIC -Wall
LDFLAGS ?=

SOVER := 1
VER   := 1.0.0

SRCS := backend/hpljm1005.c \
        backend/sane_strstatus.c \
        sanei/sanei_usb.c \
        sanei/sanei_config.c \
        sanei/sanei_constrain_value.c \
        sanei/sanei_init_debug.c

OBJS := $(SRCS:.c=.o)

all: libsane-hpljm1005.so.$(VER)

$(OBJS): %.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

libsane-hpljm1005.so.$(VER): $(OBJS)
	$(CC) $(CFLAGS) -shared -Wl,-soname,libsane-hpljm1005.so.$(SOVER) \
		-o $@ $(OBJS) $(LDFLAGS) -lusb-1.0 -lm

clean:
	rm -f $(OBJS) libsane-hpljm1005.so.*

.PHONY: all clean
