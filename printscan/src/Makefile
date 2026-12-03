CC ?= gcc
CFLAGS ?= -Os -Wall -Wextra
LDFLAGS ?=

LIBS = -lsane

OBJS = printscan.o

all: printscan

printscan: $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDFLAGS) $(LIBS)

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) printscan
