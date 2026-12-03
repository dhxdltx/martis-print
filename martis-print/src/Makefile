CC ?= gcc
CFLAGS ?= -Os -Wall -Wextra
LDFLAGS ?=
WITH_SNMP ?= 0

DEFS =
LIBS = -lusb-1.0
# The page-parallel pipeline (pjpipe.c) uses pthreads: the splitter runs in
# its own thread while the caller assembles the job in page order.
LIBS += -pthread

ifeq ($(WITH_SNMP),1)
DEFS += -DHAVE_SNMP
endif

# The object for martis_print.c is spelled with an underscore even though the
# binary is martis-print: a file called martis-print.c would be legal, but a
# hyphen in a translation unit name trips up enough tooling (ctags, gdb, some
# editors' file-type detection) that the underscore is not worth arguing about.
# The link target keeps the hyphen because that is the name users type.
OBJS = consumables.o backend_m1005.o backend_snmp.o printjob.o pjpipe.o ipp.o pwg.o urf.o devid.o martis_print.o

all: martis-print

martis-print: $(OBJS)
	$(CC) $(CFLAGS) $(DEFS) -o $@ $(OBJS) $(LDFLAGS) $(LIBS)

%.o: %.c consumables.h printjob.h pjpipe.h ipp.h pwg.h urf.h devid.h
	$(CC) $(CFLAGS) $(DEFS) -c $< -o $@

clean:
	rm -f $(OBJS) martis-print
