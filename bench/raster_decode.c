/*
 * raster_decode.c - host test driver for the PWG Raster / URF decoders.
 *
 * The two decoders are plain file-to-file transforms (no daemon state), so
 * the fastest way to check them without a printer is to compile pwg.c / urf.c
 * on the build host and run this:
 *
 *   cc -O2 -Imartis-print/src -o raster_decode bench/raster_decode.c \
 *      martis-print/src/pwg.c martis-print/src/urf.c
 *   ./raster_decode pwg in.pwg out.pbm [want_dpi]
 *   ./raster_decode urf in.urf out.pbm [want_dpi]
 *
 * Exit status: 0 = pages decoded, 1 = decoder refused (logged on stdout as
 * "pages=-1"), 2 = usage/IO error.
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "pwg.h"
#include "urf.h"

int main(int argc, char **argv)
{
	if (argc < 4) {
		fprintf(stderr, "usage: %s pwg|urf in out [want_dpi]\n",
		        argv[0]);
		return 2;
	}
	int in = open(argv[2], O_RDONLY);
	int out = open(argv[3], O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (in < 0 || out < 0) {
		perror("open");
		return 2;
	}
	int want = argc > 4 ? atoi(argv[4]) : 0;
	int pages;
	if (strcmp(argv[1], "pwg") == 0) {
		pages = pwg_to_pbm(in, out, want);
	} else if (strcmp(argv[1], "urf") == 0) {
		pages = urf_to_pbm(in, out, want);
	} else {
		fprintf(stderr, "unknown format %s\n", argv[1]);
		return 2;
	}
	close(in);
	close(out);
	printf("pages=%d\n", pages);
	return pages > 0 ? 0 : 1;
}
