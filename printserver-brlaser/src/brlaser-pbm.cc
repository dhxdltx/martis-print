// SPDX-License-Identifier: GPL-2.0-or-later
//
// brlaser-pbm - feed packed PBM (P4) rows to the brlaser job encoder.
//
// This file is ours, not upstream: brlaser ships `rastertobrlaser`, a CUPS
// filter that reads CUPS raster from stdin. martis-print has no CUPS and no
// libcups, so the only thing that has to be replaced is the input side.
// Upstream's own job/line/block code is used verbatim (see ORIGIN.md):
// it takes one scanline at a time and does not care where the bytes came
// from, which is exactly the seam this file plugs into.
//
// Wire format on stdout: PJL header, then PCL raster in Brother's mode 1030
// (RLE over repeated bytes plus literal substitution against the previous
// line), in bands of 64 lines, then a form feed. See job.cc for the layout.
//
// Options (the daemon calls us as `rastertobrlaser -r<n>`):
//   -r N   resolution in dpi, or NxM. Square values only: the PJL header
//          carries a single RESOLUTION number, so a non-square grid would
//          make the printer's horizontal and vertical scaling disagree.
//   -h     print usage
//
// Environment (set by martis-print, keeps the generic encoder call path free
// of per-type arguments):
//   PJ_PAPER    PJL PAPER value, e.g. a4 / letter / legal   (default a4)
//   PJ_TRAY     PJL SOURCETRAY, e.g. AUTO / T1 / MP         (default AUTO)
//   PJ_MEDIA    PJL MEDIATYPE, e.g. PLAIN / THICK           (default PLAIN)
//   PJ_COPIES   copies per page                             (default 1)
//   PJ_ECONOMODE 1 = toner save on                          (default 0)

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#include "job.h"

namespace {

struct options {
	int resolution;
	std::string paper;
	std::string tray;
	std::string media;
	int copies;
	bool economode;
};

options opt = { 600, "A4", "AUTO", "PLAIN", 1, false };

/* ------------------------------------------------------------ PBM input */

/* One page's worth of state. The job encoder pulls rows through next_line()
 * until it gets false, so the reader has to know where the page ends. */
struct pbm_page {
	FILE *f;
	int width;
	int height;
	int row;
	size_t linesize;
};

pbm_page page = { NULL, 0, 0, 0, 0 };

/* PBM allows '#' comments anywhere whitespace is allowed. Ghostscript never
 * writes them, but a hand-made test file may, and a misparsed header would
 * silently shift every row. */
int pbm_getc(FILE *f)
{
	int c = getc(f);

	while (c == '#') {
		while (c != EOF && c != '\n')
			c = getc(f);
		c = getc(f);
	}
	return c;
}

int pbm_skip_ws(FILE *f)
{
	int c = pbm_getc(f);

	while (c != EOF && isspace(c))
		c = pbm_getc(f);
	return c;
}

/* Reads one decimal integer and consumes the byte that terminates it. That
 * terminator is the only separator before the binary payload, so consuming
 * it here is what leaves the file positioned on the first data byte. */
int pbm_read_int(FILE *f, int *out)
{
	int c = pbm_skip_ws(f);

	if (c == EOF || !isdigit(c))
		return -1;
	long v = 0;
	while (c != EOF && isdigit(c)) {
		v = v * 10 + (c - '0');
		if (v > 200000)
			return -1;
		c = getc(f);
	}
	if (c == '\r') {
		/* CRLF header: the LF is not part of the payload. */
		c = getc(f);
		if (c != '\n')
			ungetc(c, f);
	}
	*out = (int)v;
	return 0;
}

bool next_line(std::vector<uint8_t> &buf)
{
	if (page.row >= page.height)
		return false;

	size_t want = buf.size();
	size_t got = fread(buf.data(), 1, want, page.f);

	if (got < want) {
		/* A truncated final row is normal when the renderer was killed
		 * mid-page; pad it with paper-white so the page still prints
		 * instead of shifting the following rows. */
		if (got == 0 && page.row == 0)
			return false;
		memset(buf.data() + got, 0, want - got);
	}
	page.row++;
	return true;
}

/* --------------------------------------------------------------- helpers */

void set_from_env(const char *name, std::string *dst)
{
	const char *v = getenv(name);

	if (v && *v)
		*dst = v;
}

void init_from_env()
{
	set_from_env("PJ_PAPER", &opt.paper);
	set_from_env("PJ_TRAY", &opt.tray);
	set_from_env("PJ_MEDIA", &opt.media);

	const char *copies = getenv("PJ_COPIES");
	if (copies && *copies) {
		int n = atoi(copies);
		opt.copies = n > 0 ? n : 1;
	}
	const char *econo = getenv("PJ_ECONOMODE");
	opt.economode = econo && *econo && strcmp(econo, "0") != 0;

	/* PJL wants upper case for every enumerated value we emit. */
	for (size_t i = 0; i < opt.paper.size(); i++)
		opt.paper[i] = (char)toupper((unsigned char)opt.paper[i]);
	for (size_t i = 0; i < opt.tray.size(); i++)
		opt.tray[i] = (char)toupper((unsigned char)opt.tray[i]);
	for (size_t i = 0; i < opt.media.size(); i++)
		opt.media[i] = (char)toupper((unsigned char)opt.media[i]);
}

void usage()
{
	fprintf(stderr,
	        "usage: rastertobrlaser -r<dpi>[x<dpi>]\n"
	        "  reads PBM (P4) on stdin, writes Brother PJL+PCL raster on stdout\n"
	        "  env: PJ_PAPER PJ_TRAY PJ_MEDIA PJ_COPIES PJ_ECONOMODE\n");
}

int parse_args(int argc, char **argv)
{
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];

		if (a[0] != '-') {
			fprintf(stderr, "rastertobrlaser: unexpected argument '%s'\n", a);
			return -1;
		}
		switch (a[1]) {
		case 'r': {
			const char *v = a[2] ? a + 2 : (i + 1 < argc ? argv[++i] : NULL);
			if (!v) {
				fprintf(stderr, "rastertobrlaser: -r needs a value\n");
				return -1;
			}
			char *end = NULL;
			long dx = strtol(v, &end, 10);
			long dy = (end && (*end == 'x' || *end == 'X'))
			          ? strtol(end + 1, NULL, 10) : dx;
			if (dx <= 0) {
				fprintf(stderr, "rastertobrlaser: bad resolution '%s'\n", v);
				return -1;
			}
			if (dy != dx) {
				/* The PJL header has one RESOLUTION field; a 300x600
				 * grid would print at the wrong aspect ratio, so
				 * refuse rather than emit something that looks fine
				 * until it reaches paper. */
				fprintf(stderr,
				        "rastertobrlaser: non-square grid %ldx%ld is not "
				        "supported (PJL carries one resolution)\n", dx, dy);
				return -1;
			}
			opt.resolution = (int)dx;
			break;
		}
		case 'h':
			usage();
			exit(0);
		default:
			fprintf(stderr, "rastertobrlaser: unknown option '-%c'\n", a[1]);
			return -1;
		}
	}
	return 0;
}

}  // namespace

int main(int argc, char **argv)
{
	if (parse_args(argc, argv) != 0) {
		usage();
		return 1;
	}
	init_from_env();

	FILE *in = stdin;
	job encoder(stdout, "martis-print");
	int pages = 0;

	while (1) {
		int c = pbm_skip_ws(in);

		if (c == EOF)
			break;
		if (c != 'P' || getc(in) != '4') {
			fprintf(stderr, "rastertobrlaser: not a PBM P4 stream\n");
			return 1;
		}

		int w = 0, h = 0;
		if (pbm_read_int(in, &w) != 0 || pbm_read_int(in, &h) != 0) {
			fprintf(stderr, "rastertobrlaser: truncated PBM header\n");
			return 1;
		}
		if (w <= 0 || h <= 0 || w > 20000 || h > 40000) {
			fprintf(stderr, "rastertobrlaser: implausible page %dx%d\n", w, h);
			return 1;
		}

		size_t linesize = (size_t)(w + 7) / 8;
		if (linesize > 10000) {
			/* Upstream refuses the same limit for CUPS raster. */
			fprintf(stderr, "rastertobrlaser: page too wide (%zu bytes/line)\n",
			        linesize);
			return 1;
		}

		page.f = in;
		page.width = w;
		page.height = h;
		page.row = 0;
		page.linesize = linesize;

		page_params params = {};
		params.num_copies = opt.copies;
		params.resolution = opt.resolution;
		params.duplex = false;
		params.economode = opt.economode;
		params.sourcetray = opt.tray;
		params.mediatype = opt.media;
		params.papersize = opt.paper;

		encoder.encode_page(params, h, (int)linesize, next_line);
		/* A page whose first row could not be read at all means the stream
		 * is malformed (or the renderer died before writing anything), not
		 * that we have a blank page: encode_page has already emitted the
		 * PJL header by then, and finishing here would send the printer a
		 * job that never ejects a sheet. Short rows mid-page are still
		 * padded -- that is the "renderer killed while printing" case, and
		 * there a padded page is better than no page. */
		if (page.row == 0) {
			fprintf(stderr,
			        "rastertobrlaser: page %d header declares %dx%d but the "
			        "stream carries no raster data\n", pages + 1, w, h);
			return 1;
		}
		pages++;

		/* encode_page returns early only when next_line() reports EOF, so
		 * there is never a partial page left to skip: the next call reads
		 * whatever follows the last row we handed over. */
	}


	if (pages == 0) {
		fprintf(stderr, "rastertobrlaser: no pages in input\n");
		return 1;
	}
	if (fflush(stdout) != 0 || ferror(stdout)) {
		fprintf(stderr, "rastertobrlaser: write failed\n");
		return 1;
	}
	return 0;
}
