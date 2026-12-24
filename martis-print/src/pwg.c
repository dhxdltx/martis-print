/*
 * pwg.c - decode PWG Raster (PWG 5102.4) into a multi-page PBM.
 *
 * Microsoft's IPP class driver never sends PostScript and only sends PDF to
 * devices it already knows can print it; what it does send is PWG Raster,
 * the raster format Mopria and IPP Everywhere mandate. That is why Windows
 * "can add the printer but cannot print" while iOS and Android are fine:
 * they fall back to PDF.
 *
 * Decoding it here is small -- a 1796-byte page header, PackBits rows and one
 * bit per pixel -- and it lands on the pipeline that already exists, because
 * the host-based encoders (foo2xqx and friends) take exactly this: a plain
 * multi-page PBM. The alternatives were a full XPS renderer: MuPDF strips to
 * 38 MB, libgxps drags in glib + cairo + fontconfig. Neither belongs on a
 * 128 MB router.
 *
 * Format, from PWG 5102.4 (all multi-byte fields big-endian, section 4.1):
 *
 *   file    u32 0x52615332 "RaS2" -- ONCE, at the start of the file only
 *   page    a fixed 1796-byte header, then the compressed rows
 *   rows    per row group: u8 repeat (this row appears repeat+1 times),
 *           then runs counted in bytes-per-pixel units (1 for 1bpp/8bpp,
 *           3 for 24bpp) until BytesPerLine is covered:
 *             0..127    repeat the next unit c+1 times
 *             129..255  copy 257-c units literally
 *             128       fill the rest of the row with white and stop
 *                       (0x00 for Black, 0xff for gray/sRGB)
 *
 * Header fields used (PWG 5102.4 Table 1; offsets in bytes):
 *   0    MediaClass CString[64]   ("PwgRaster" for PWG Raster)
 *   276  HWResolution x 2 (dpi)
 *   372  Width          376 Height
 *   384  BitsPerColor   388 BitsPerPixel   392 BytesPerLine
 *   396  ColorOrder     400 ColorSpace     420 NumColors
 *
 * The wrong way to read this file is to assume version/header-length fields
 * at offset 4/8 and a sync word in front of every page. That is what the
 * first cut of this decoder did (and what its generator wrote, so the two
 * agreed with each other and with no real client): every real Windows/Chrome
 * page failed as "bad header" before the first row.
 *
 * Scope: the monochrome/colour spaces a Windows or Mopria client emits for
 * the types this server advertises -- black_1 (Black, 1bpp), sgray_8
 * (sGray, 8bpp) and srgb_8 (sRGB, 24bpp); chunky order only. CMYK, 16-bit
 * and planar rows are rejected with a clear log line.
 */

#include "pwg.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#define PWG_HEADER_SIZE  1796u
#define PWG_MAX_PAGES    500
#define PWG_MAX_DIM      40000u
#define PWG_MAX_BPL      65536u
#define PWG_BUF          16384

/* Offsets into the fixed 1796-byte page header (PWG 5102.4 Table 1). */
#define OFF_HWRES_X   276u
#define OFF_HWRES_Y   280u
#define OFF_WIDTH     372u
#define OFF_HEIGHT    376u
#define OFF_BPC       384u
#define OFF_BPP       388u
#define OFF_BPL       392u
#define OFF_ORDER     396u
#define OFF_CSPACE    400u
#define OFF_NUMCOLORS 420u

/* ColorSpaceEnum is the CUPS cups_cspace_t set (PWG 5102.4 Table 3). */
#define CS_W          0u
#define CS_RGB        1u
#define CS_K          3u
#define CS_CMYK       6u
#define CS_SW         18u
#define CS_SRGB       19u
#define CS_ADOBERGB   20u

#define ORDER_CHUNKED 0u

struct src {
	int fd;
	unsigned char b[PWG_BUF];
	size_t pos, n;
	int eof;
};

static int src_fill(struct src *s)
{
	if (s->eof) {
		return -1;
	}
	ssize_t k = read(s->fd, s->b, sizeof(s->b));
	if (k <= 0) {
		s->eof = 1;
		return -1;
	}
	s->pos = 0;
	s->n = (size_t)k;
	return 0;
}

/* Read exactly n bytes; -1 on EOF before n. */
static int src_read(struct src *s, void *dst, size_t n)
{
	unsigned char *d = dst;
	while (n) {
		if (s->pos >= s->n && src_fill(s) < 0) {
			return -1;
		}
		size_t avail = s->n - s->pos;
		size_t take = n < avail ? n : avail;
		memcpy(d, s->b + s->pos, take);
		s->pos += take;
		d += take;
		n -= take;
	}
	return 0;
}

/* Read up to n bytes; returns how many were available (0 = clean EOF). */
static size_t src_avail(struct src *s, void *dst, size_t n)
{
	unsigned char *d = dst;
	size_t got = 0;
	while (got < n) {
		if (s->pos >= s->n && src_fill(s) < 0) {
			break;
		}
		size_t avail = s->n - s->pos;
		size_t take = (n - got) < avail ? (n - got) : avail;
		memcpy(d + got, s->b + s->pos, take);
		s->pos += take;
		got += take;
	}
	return got;
}

static int src_byte(struct src *s)
{
	if (s->pos >= s->n && src_fill(s) < 0) {
		return -1;
	}
	return s->b[s->pos++];
}

static uint32_t be32(const unsigned char *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int put_all(int fd, const void *buf, size_t n)
{
	const unsigned char *p = buf;
	while (n) {
		ssize_t k = write(fd, p, n);
		if (k <= 0) {
			return -1;
		}
		p += k;
		n -= (size_t)k;
	}
	return 0;
}

/* 8x8 Bayer matrix. A flat threshold turns photos into blobs; the printer
 * engine is bilevel anyway, so the dither costs nothing and keeps grey
 * shading legible. Kept identical to urf.c so the same page sent as PWG or
 * URF comes out looking the same. */
static const unsigned char bayer8[8][8] = {
	{  0, 32,  8, 40,  2, 34, 10, 42 },
	{ 48, 16, 56, 24, 50, 18, 58, 26 },
	{ 12, 44,  4, 36, 14, 46,  6, 38 },
	{ 60, 28, 52, 20, 62, 30, 54, 22 },
	{  3, 35, 11, 43,  1, 33,  9, 41 },
	{ 51, 19, 59, 27, 49, 17, 57, 25 },
	{ 15, 47,  7, 39, 13, 45,  5, 37 },
	{ 63, 31, 55, 23, 61, 29, 53, 21 },
};

/* One 8-bit row -> one 1bpp row, thresholded through the Bayer matrix.
 * `colors` is 1 (gray) or 3 (RGB). */
static void row_to_bits(const unsigned char *row, unsigned char *bits,
                        uint32_t w, unsigned colors, uint32_t y)
{
	memset(bits, 0, ((size_t)w + 7) / 8);
	const unsigned char *bt = bayer8[y & 7];
	for (uint32_t x = 0; x < w; x++) {
		unsigned gray;
		if (colors == 1) {
			gray = row[x];
		} else {
			const unsigned char *p = row + (size_t)x * 3;
			gray = (299u * p[0] + 587u * p[1] + 114u * p[2]) / 1000u;
		}
		unsigned thr = (unsigned)bt[x & 7] * 4u + 2u;   /* 2..254 */
		if (gray < thr) {
			bits[x >> 3] |= (unsigned char)(0x80u >> (x & 7));
		}
	}
}

/* Decode one compressed row into `row` (bpl bytes). Runs are counted in
 * `unit`-byte pixels, exactly as CUPS' "modified PackBits" reader does.
 * `fill` is what run byte 128 fills the rest of the row with (0x00 for
 * Black, 0xff for gray/sRGB). A run that would overrun the row is clamped;
 * the writer is not supposed to emit one and the stream stays in step
 * because a repeat run carries only its one pixel and a literal run is
 * clamped to what is left. */
static int pwg_row(struct src *s, unsigned char *row, size_t bpl,
                   unsigned unit, unsigned char fill)
{
	size_t i = 0;
	unsigned char px[8];

	if (unit == 0 || unit > sizeof(px)) {
		return -1;
	}
	while (i < bpl) {
		int c = src_byte(s);
		if (c < 0) {
			return -1;
		}
		if (c == 128) {
			/* Fill the rest of the row, no pixel follows. */
			memset(row + i, fill, bpl - i);
			return 0;
		} else if (c & 128) {
			/* Copy 257-c literal units. */
			size_t want = (size_t)(257 - c) * unit;
			if (want > bpl - i) {
				want = bpl - i;
			}
			if (src_read(s, row + i, want) < 0) {
				return -1;
			}
			i += want;
		} else {
			/* Repeat the next unit c+1 times. */
			unsigned cnt = (unsigned)c + 1;
			if (src_read(s, px, unit) < 0) {
				return -1;
			}
			while (cnt-- > 0 && i + unit <= bpl) {
				memcpy(row + i, px, unit);
				i += unit;
			}
		}
	}
	return 0;
}

int pwg_to_pbm(int in, int out, int want_dpi)
{
	struct src s = { .fd = in, .pos = 0, .n = 0, .eof = 0 };
	unsigned char hdr[PWG_HEADER_SIZE];
	unsigned char sync[4];
	unsigned char *row = NULL;
	unsigned char *bits = NULL;
	unsigned char *srow = NULL;
	size_t rowcap = 0, bitscap = 0, srowcap = 0;
	int pages = 0;

	if (src_read(&s, sync, 4) < 0 || memcmp(sync, "RaS2", 4) != 0) {
		syslog(LOG_WARNING, "pwg: missing RaS2 sync word at start");
		return -1;
	}

	for (;;) {
		size_t got = src_avail(&s, hdr, PWG_HEADER_SIZE);
		if (got == 0) {
			break;                          /* clean end of job */
		}
		if (got < PWG_HEADER_SIZE) {
			syslog(LOG_WARNING, "pwg: truncated page header "
			       "(%zu of %u bytes)", got, PWG_HEADER_SIZE);
			goto fail;
		}

		uint32_t xres   = be32(hdr + OFF_HWRES_X);
		uint32_t yres   = be32(hdr + OFF_HWRES_Y);
		uint32_t width  = be32(hdr + OFF_WIDTH);
		uint32_t height = be32(hdr + OFF_HEIGHT);
		uint32_t bpc    = be32(hdr + OFF_BPC);
		uint32_t bpp    = be32(hdr + OFF_BPP);
		uint32_t bpl    = be32(hdr + OFF_BPL);
		uint32_t order  = be32(hdr + OFF_ORDER);
		uint32_t cs     = be32(hdr + OFF_CSPACE);
		uint32_t ncol   = be32(hdr + OFF_NUMCOLORS);

		if (width == 0 || height == 0 || width > PWG_MAX_DIM ||
		    height > PWG_MAX_DIM) {
			syslog(LOG_WARNING, "pwg: bad page size %ux%u at %ux%u dpi",
			       width, height, xres, yres);
			goto fail;
		}
		/* The encoder stage is fixed at one grid. A page rasterised at
		 * a smaller rate that divides it evenly (typically 300 dpi from
		 * a driver that ignores pwg-raster-document-resolution-supported)
		 * is scaled up by pixel replication so the sheet keeps its
		 * physical size. Any other mismatch is refused before a single
		 * pixel is written. */
		int sx = 1, sy = 1;
		if (want_dpi > 0 && (xres != (uint32_t)want_dpi ||
		                     yres != (uint32_t)want_dpi)) {
			if (xres == 0 || yres == 0 ||
			    xres > (uint32_t)want_dpi ||
			    yres > (uint32_t)want_dpi ||
			    want_dpi % (int)xres != 0 ||
			    want_dpi % (int)yres != 0) {
				syslog(LOG_WARNING, "pwg: page is %ux%u dpi but "
				       "this device encodes %d dpi -- refused",
				       xres, yres, want_dpi);
				goto fail;
			}
			sx = want_dpi / (int)xres;
			sy = want_dpi / (int)yres;
		}
		if (width > PWG_MAX_DIM / (uint32_t)sx ||
		    height > PWG_MAX_DIM / (uint32_t)sy) {
			syslog(LOG_WARNING, "pwg: scaled page %ux%u exceeds "
			       "the %u px limit", width * (uint32_t)sx,
			       height * (uint32_t)sy, PWG_MAX_DIM);
			goto fail;
		}
		uint32_t out_w = width * (uint32_t)sx;
		uint32_t out_h = height * (uint32_t)sy;
		if (order != ORDER_CHUNKED) {
			syslog(LOG_WARNING, "pwg: colour order %u not supported "
			       "(chunky only)", order);
			goto fail;
		}
		if (bpc == 0 || bpp == 0 || bpl == 0 || bpl > PWG_MAX_BPL ||
		    bpl != (((size_t)width * bpp + 7) / 8)) {
			syslog(LOG_WARNING, "pwg: inconsistent geometry "
			       "%ux%u, %u bpp, bytes/line %u (expected %zu)",
			       width, height, bpp, bpl,
			       ((size_t)width * bpp + 7) / 8);
			goto fail;
		}

		enum { K1, GRAY8, RGB24 } kind;
		if (cs == CS_K && bpc == 1 && bpp == 1 && ncol == 1) {
			kind = K1;
		} else if ((cs == CS_SW || cs == CS_W) && bpc == 8 &&
		           bpp == 8) {
			kind = GRAY8;
		} else if ((cs == CS_SRGB || cs == CS_ADOBERGB || cs == CS_RGB) &&
		           bpc == 8 && bpp == 24) {
			kind = RGB24;
		} else {
			syslog(LOG_WARNING, "pwg: colour space %u, %u bpc, "
			       "%u bpp, %u colour(s) not supported",
			       cs, bpc, bpp, ncol);
			goto fail;
		}

		unsigned unit = (bpp + 7) / 8;          /* bytes per unit */
		unsigned colors = (kind == GRAY8) ? 1 : 3;
		size_t out_row = ((size_t)out_w + 7) / 8;

		if (bpl > rowcap) {
			unsigned char *nr = realloc(row, bpl);
			if (!nr) {
				goto fail;
			}
			row = nr;
			rowcap = bpl;
		}
		if (out_row > bitscap) {
			unsigned char *nb = realloc(bits, out_row);
			if (!nb) {
				goto fail;
			}
			bits = nb;
			bitscap = out_row;
		}
		if (sx > 1) {
			size_t need = (kind == K1)
				? out_row
				: (size_t)out_w * colors;
			if (need > srowcap) {
				unsigned char *ns = realloc(srow, need);
				if (!ns) {
					goto fail;
				}
				srow = ns;
				srowcap = need;
			}
		}

		char hd[64];
		int hn = snprintf(hd, sizeof(hd), "P4\n%u %u\n", out_w, out_h);
		if (put_all(out, hd, (size_t)hn) < 0) {
			goto fail;
		}

		uint32_t y = 0;
		while (y < height) {
			int rep = src_byte(&s);
			if (rep < 0) {
				syslog(LOG_WARNING, "pwg: truncated at row %u "
				       "of page %d", y, pages + 1);
				goto fail;
			}
			if (pwg_row(&s, row, bpl, unit,
			            kind == K1 ? 0x00 : 0xff) < 0) {
				syslog(LOG_WARNING, "pwg: truncated run in row "
				       "%u of page %d", y, pages + 1);
				goto fail;
			}

			/* One sampled row stands for rep+1 identical rows.
			 * Clamp: a repeat byte must never push us past the
			 * page, or the PBM header and the data disagree. */
			unsigned n = (unsigned)rep + 1;
			if (n > height - y) {
				n = height - y;
			}
			if (kind == K1) {
				/* 1bpp Black: MSB-first, 1 = black -- the PBM
				 * bit order already. Straight copy, with
				 * horizontal bit replication when scaling. */
				const unsigned char *sb = row;
				if (sx > 1) {
					memset(srow, 0, out_row);
					for (uint32_t x = 0; x < out_w; x++) {
						uint32_t sx0 = x / (uint32_t)sx;
						if (row[sx0 >> 3] &
						    (0x80u >> (sx0 & 7))) {
							srow[x >> 3] |=
							  (unsigned char)(0x80u >> (x & 7));
						}
					}
					sb = srow;
				}
				for (unsigned k = 0; k < n; k++) {
					for (int v = 0; v < sy; v++) {
						if (put_all(out, sb, out_row) < 0) {
							goto fail;
						}
					}
				}
			} else {
				/* Dither each row at its own y: the Bayer
				 * phase follows the row index, so blindly
				 * repeating one dithered row would stripe a
				 * grey page wherever the producer collapsed
				 * identical source rows behind a repeat. */
				const unsigned char *sb = row;
				if (sx > 1) {
					for (uint32_t x = 0; x < width; x++) {
						const unsigned char *p =
							row + (size_t)x * colors;
						unsigned char *d = srow +
							(size_t)x * (size_t)sx * colors;
						for (int h = 0; h < sx; h++) {
							memcpy(d + (size_t)h * colors,
							       p, colors);
						}
					}
					sb = srow;
				}
				for (unsigned k = 0; k < n; k++) {
					for (int v = 0; v < sy; v++) {
						uint32_t yo =
							(y + k) * (uint32_t)sy +
							(uint32_t)v;
						row_to_bits(sb, bits, out_w,
						            colors, yo);
						if (put_all(out, bits, out_row) < 0) {
							goto fail;
						}
					}
				}
			}
			y += (unsigned)rep + 1;
			if (y > height) {
				y = height;
			}
		}

		pages++;
		if (pages == 1) {
			syslog(LOG_INFO, "pwg: %ux%u at %ux%u dpi (%.1fx%.1f mm), "
			       "%ubpc/%ubpp colour space %u, %s%s",
			       width, height, xres, yres,
			       width * 25.4 / xres, height * 25.4 / yres,
			       bpc, bpp, cs,
			       kind == K1 ? "black_1" :
			       kind == GRAY8 ? "gray_8" : "srgb_24",
			       (sx > 1 || sy > 1) ? " (scaled up)" : "");
			if (sx > 1 || sy > 1) {
				syslog(LOG_INFO, "pwg: scaling %ux%u dpi page "
				       "x%dx%d to %d dpi (%ux%u px)",
				       xres, yres, sx, sy, want_dpi,
				       out_w, out_h);
			}
		}
		if (pages >= PWG_MAX_PAGES) {
			syslog(LOG_WARNING, "pwg: stopping after %d pages", pages);
			break;
		}
	}

	free(row);
	free(bits);
	free(srow);
	if (pages == 0) {
		syslog(LOG_WARNING, "pwg: no pages in document");
		return -1;
	}
	return pages;

fail:
	free(row);
	free(bits);
	free(srow);
	return -1;
}
