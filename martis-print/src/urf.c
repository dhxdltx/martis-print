/*
 * urf.c - decode Apple Raster (URF, "image/urf") into a multi-page PBM.
 *
 * macOS and iOS send this to an AirPrint printer that advertises image/urf.
 * It is the only page format a client produces that needs no page-description
 * interpreter on our side: the client has already rasterised the page, so all
 * that is left is unpacking. That is what makes it worth having -- on a target
 * where Ghostscript does not fit (16 MB flash), a device with PWG Raster only
 * can print from Windows/Mopria but never from a Mac.
 *
 * The container was confirmed against macOS 15 by having it print to a capture
 * build. It picked image/urf over PDF (Validate-Job + Create-Job +
 * Send-Document, both 24bpp sRGB and 8bpp grayscale) and the numbers below are
 * read out of those captures, all big-endian:
 *
 *   file header   12 bytes   "UNIRAST\0" | u32 page count
 *   page header   32 bytes   bpp u8 | colorspace u8 | duplex u8 | quality u8
 *                            u32 reserved x2
 *                            u32 width | u32 height | u32 dpi
 *                            u32 reserved x2
 *   page data     per line:  u8 repeat  (this row appears repeat+1 times)
 *                            then runs, counted in PIXELS, until `width` is
 *                            covered:
 *                              c <  128  repeat the next pixel c+1 times
 *                              c == 128  end of row: the rest of the line is
 *                                        white; no pixel follows
 *                              c >  128  copy the next 257-c pixels literally
 *
 * Two details cost real time to find, and both look like a corrupt file when
 * you get them wrong:
 *
 *   - The run encoding is PackBits *inverted* relative to CUPS' writer: small
 *     control bytes repeat, large ones copy. Decoding with the PWG rule yields
 *     one plausible row and then drifts, because every run is off by a factor.
 *   - Runs count pixels, not bytes, and every row carries its own repeat byte.
 *     A blank stretch is therefore one control byte plus one run, which is how
 *     a 33 MB page compresses to a few hundred KB.
 *
 * 0x80 (end of row) is the one code CUPS' reader tells apart only by what the
 * producer does: it fills the rest of the line with white and does NOT consume
 * a pixel byte. Reading a pixel after it (as the first cut here did) shifts
 * the stream by two bytes at the first blank tail and every row after that is
 * garbage. Trailers that encode white tails as a repeated white pixel hide
 * the bug; Apple's own rasteriser emits 0x80.
 *
 * Output is 1bpp monochrome PBM -- the same shape pwg_to_pbm() produces, so it
 * goes through the encoder stage that already exists (foo2xqx and friends)
 * with no further changes. Colour is dithered to black and white; a colour
 * engine would need 8bpc CMYK here, which is a separate decision (4x the bytes,
 * ~139 MB for A4 at 600 dpi, and the raster path does not offer colour at all).
 *
 * Memory is bounded by one row: 3 bytes per pixel at 24bpp, so 15 KB for a
 * 5100-pixel Letter page. The whole page is never held.
 */

#include "urf.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#define URF_FILE_HDR   12
#define URF_PAGE_HDR   32
#define URF_MAX_PAGES  500
#define URF_BUF        16384

struct src {
	int fd;
	unsigned char b[URF_BUF];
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

static int src_byte(struct src *s)
{
	if (s->pos >= s->n && src_fill(s) < 0) {
		return -1;
	}
	return s->b[s->pos++];
}

static int src_read(struct src *s, void *dst, size_t len)
{
	unsigned char *d = dst;
	while (len) {
		if (s->pos >= s->n && src_fill(s) < 0) {
			return -1;
		}
		size_t avail = s->n - s->pos;
		size_t take = len < avail ? len : avail;
		memcpy(d, s->b + s->pos, take);
		s->pos += take;
		d += take;
		len -= take;
	}
	return 0;
}

/* Consume len bytes without keeping them. Needed when a run overruns the row:
 * the pixels are useless but the stream must stay in step for the next row. */
static int src_skip(struct src *s, size_t len)
{
	while (len) {
		if (s->pos >= s->n && src_fill(s) < 0) {
			return -1;
		}
		size_t avail = s->n - s->pos;
		size_t take = len < avail ? len : avail;
		s->pos += take;
		len -= take;
	}
	return 0;
}

static int put_all(int fd, const void *buf, size_t len)
{
	const unsigned char *p = buf;
	while (len) {
		ssize_t k = write(fd, p, len);
		if (k <= 0) {
			return -1;
		}
		p += k;
		len -= (size_t)k;
	}
	return 0;
}

static uint32_t be32(const unsigned char *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* 8x8 Bayer thresholds. Same table and same arithmetic as pwg.c: the printer
 * engine is bilevel, so shading has to be dithered or a photo becomes a blob.
 * Kept identical on purpose -- a PWG page and the same page sent as URF must
 * come out looking the same. */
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

/* One decoded row (px bytes per pixel) -> one 1bpp row, MSB first.
 * `px` is 1 for 8bpp gray, 3 for 24bpp sRGB. */
static void row_to_bits(const unsigned char *row, unsigned char *bits,
                        uint32_t w, unsigned px, uint32_t y)
{
	memset(bits, 0, ((size_t)w + 7) / 8);
	const unsigned char *bt = bayer8[y & 7];
	for (uint32_t x = 0; x < w; x++) {
		const unsigned char *p = row + (size_t)x * px;
		unsigned gray = px == 1
			? p[0]
			: (299u * p[0] + 587u * p[1] + 114u * p[2]) / 1000u;
		unsigned thr = (unsigned)bt[x & 7] * 4u + 2u;   /* 2..254 */
		if (gray < thr) {
			bits[x >> 3] |= (unsigned char)(0x80u >> (x & 7));
		}
	}
}

/* Decode one row into `row` (width * px bytes). The caller handles the repeat
 * byte; this is purely the run stream. Runs are counted in pixels, which is
 * the one place URF differs from every other PackBits variant in this tree. */
static int urf_line(struct src *s, unsigned char *row, uint32_t w, unsigned px)
{
	const size_t len = (size_t)w * px;
	unsigned char pixel[8];
	size_t i = 0;

	if (px > sizeof(pixel)) {
		return -1;
	}
	while (i < len) {
		int c = src_byte(s);
		if (c < 0) {
			return -1;
		}
		if (c < 128) {
			/* repeat the next pixel c+1 times */
			unsigned cnt = (unsigned)c + 1;
			if (src_read(s, pixel, px) < 0) {
				return -1;
			}
			while (cnt--) {
				if (i + px > len) {
					return 0;       /* row full, done */
				}
				memcpy(row + i, pixel, px);
				i += px;
			}
		} else if (c == 128) {
			/* End of row: the rest of the line stays white.
			 * No pixel follows -- 0x80 is a marker, not a run. */
			memset(row + i, 0xff, len - i);
			return 0;
		} else {
			/* copy 257-c pixels literally */
			size_t want = (size_t)(257 - c) * px;
			size_t take = (i + want <= len) ? want : (len - i);
			if (src_read(s, row + i, take) < 0) {
				return -1;
			}
			i += take;
			if (want > take && src_skip(s, want - take) < 0) {
				return -1;
			}
		}
	}
	return 0;
}

int urf_to_pbm(int in, int out, int want_dpi)
{
	struct src s = { .fd = in, .pos = 0, .n = 0, .eof = 0 };
	unsigned char fh[URF_FILE_HDR];
	unsigned char ph[URF_PAGE_HDR];
	unsigned char *row = NULL;
	unsigned char *bits = NULL;
	unsigned char *srow = NULL;
	size_t rowcap = 0, srowcap = 0;
	int pages = 0;

	if (src_read(&s, fh, sizeof(fh)) < 0 || memcmp(fh, "UNIRAST", 7) != 0) {
		syslog(LOG_WARNING, "urf: missing UNIRAST sync word");
		return -1;
	}
	uint32_t declared = be32(fh + 8);

	for (;;) {
		int b0 = src_byte(&s);
		if (b0 < 0) {
			break;                          /* clean end of job */
		}
		ph[0] = (unsigned char)b0;
		if (src_read(&s, ph + 1, sizeof(ph) - 1) < 0) {
			syslog(LOG_WARNING, "urf: truncated page header");
			goto fail;
		}

		unsigned bpp  = ph[0];
		unsigned cs   = ph[1];
		uint32_t width  = be32(ph + 12);
		uint32_t height = be32(ph + 16);
		uint32_t dpi    = be32(ph + 20);

		/* ph[1] is CUPS' rawcspace index: 0 sGray, 1 sRGB, 2 CIELab,
		 * 3 AdobeRGB, 4 W, 5 RGB, 6 CMYK. Only the depth/space pairs
		 * this server advertises (urf-supported SRGB24 / W8) are
		 * decoded; 32bpp is CMYK/RGBW, not an RGBA variant, and
		 * dithering its first three bytes would print garbage. */
		if (bpp == 8 && (cs == 0 || cs == 4)) {
			/* grayscale */
		} else if (bpp == 24 && (cs == 1 || cs == 3 || cs == 5)) {
			/* colour */
		} else if (bpp == 32) {
			syslog(LOG_WARNING, "urf: 32 bits per pixel (colour "
			       "space %u) is CMYK/RGBW, not supported", cs);
			goto fail;
		} else {
			syslog(LOG_WARNING, "urf: %u bits per pixel in colour "
			       "space %u not supported (W8 / SRGB24 only)",
			       bpp, cs);
			goto fail;
		}
		if (width == 0 || height == 0 || width > 40000 || height > 40000) {
			syslog(LOG_WARNING, "urf: bad page size %ux%u at %u dpi",
			       width, height, dpi);
			goto fail;
		}
		unsigned px = bpp / 8;

		/* Android print services (and some Mac drivers) rasterise at
		 * 300 dpi even though urf-supported offers RS300-600. The
		 * encoder grid is fixed at want_dpi, so an integer multiple is
		 * scaled up by pixel replication: the page keeps its physical
		 * size (a 300 dpi A4 is 2480x3508 -> 4960x7016 at 600 dpi)
		 * instead of being printed at half size. Anything that does
		 * not divide the encoder rate is still refused before a
		 * single pixel is written. */
		int scale = 1;
		if (want_dpi > 0 && (int)dpi != want_dpi) {
			if (dpi == 0 || dpi > (uint32_t)want_dpi ||
			    want_dpi % (int)dpi != 0) {
				syslog(LOG_WARNING, "urf: page is %u dpi but this "
				       "device encodes %d dpi -- refused", dpi,
				       want_dpi);
				goto fail;
			}
			scale = want_dpi / (int)dpi;
		}
		uint32_t out_w = width * (uint32_t)scale;
		uint32_t out_h = height * (uint32_t)scale;
		if (out_w > 40000 || out_h > 40000) {
			syslog(LOG_WARNING, "urf: scaled page %ux%u exceeds "
			       "the 40000 px limit", out_w, out_h);
			goto fail;
		}

		size_t in_row = (size_t)width * px;
		size_t out_row = ((size_t)out_w + 7) / 8;
		if (in_row > rowcap) {
			unsigned char *nr = realloc(row, in_row);
			if (!nr) {
				syslog(LOG_WARNING, "urf: out of memory for a "
				       "%u x %u row", width, height);
				goto fail;
			}
			row = nr;
			rowcap = in_row;
		}
		if (scale > 1) {
			size_t need = (size_t)out_w * px;
			if (need > srowcap) {
				unsigned char *ns = realloc(srow, need);
				if (!ns) {
					syslog(LOG_WARNING, "urf: out of memory "
					       "for a %u x %u scaled row",
					       out_w, out_h);
					goto fail;
				}
				srow = ns;
				srowcap = need;
			}
		}
		unsigned char *nb = realloc(bits, out_row);
		if (!nb) {
			syslog(LOG_WARNING, "urf: out of memory for %zu bits",
			       out_row * 8);
			goto fail;
		}
		bits = nb;

		char hd[64];
		int hn = snprintf(hd, sizeof(hd), "P4\n%u %u\n", out_w, out_h);
		if (put_all(out, hd, (size_t)hn) < 0) {
			goto fail;
		}

		uint32_t y = 0;
		while (y < height) {
			int rep = src_byte(&s);
			if (rep < 0) {
				syslog(LOG_WARNING, "urf: truncated at row %u "
				       "of page %d", y, pages + 1);
				goto fail;
			}
			if (urf_line(&s, row, width, px) < 0) {
				syslog(LOG_WARNING, "urf: truncated run in row "
				       "%u of page %d", y, pages + 1);
				goto fail;
			}
			/* One sampled row stands for rep+1 identical rows.
			 * Clamp: a repeat byte must never push us past the
			 * page, or the PBM header and the data disagree. */
			unsigned n = (unsigned)rep + 1;
			if (y + n > height) {
				n = height - y;
			}
			/* Horizontal nearest-neighbour expansion for a scaled
			 * page: one source pixel becomes `scale` copies. */
			const unsigned char *draw = row;
			if (scale > 1) {
				for (uint32_t x = 0; x < width; x++) {
					const unsigned char *p =
						row + (size_t)x * px;
					unsigned char *d = srow +
						(size_t)x * (size_t)scale * px;
					for (int h = 0; h < scale; h++) {
						memcpy(d + (size_t)h * px, p, px);
					}
				}
				draw = srow;
			}
			/* Dither at each row's own y (Bayer phase follows the
			 * row index), same as pwg.c. A scaled source row
			 * produces `scale` output rows. */
			for (unsigned k = 0; k < n; k++) {
				for (int v = 0; v < scale; v++) {
					uint32_t yo = (y + k) * (uint32_t)scale +
					              (uint32_t)v;
					row_to_bits(draw, bits, out_w, px, yo);
					if (put_all(out, bits, out_row) < 0) {
						goto fail;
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
			syslog(LOG_INFO, "urf: %ux%u (%.1fx%.1f mm), %ubpp, "
			       "colour space %u, %u dpi%s", width, height,
			       width * 25.4 / dpi, height * 25.4 / dpi,
			       bpp, cs, dpi,
			       scale > 1 ? " (scaled up)" : "");
			if (scale > 1) {
				syslog(LOG_INFO, "urf: scaling %u dpi page x%d "
				       "to %d dpi (%ux%u px)", dpi, scale,
				       want_dpi, out_w, out_h);
			}
		}
		if (pages >= URF_MAX_PAGES) {
			syslog(LOG_WARNING, "urf: stopping after %d pages", pages);
			break;
		}
	}

	free(row);
	free(bits);
	free(srow);
	if (pages == 0) {
		syslog(LOG_WARNING, "urf: no pages in document");
		return -1;
	}
	if (declared && (uint32_t)pages != declared) {
		syslog(LOG_NOTICE, "urf: header declared %u page(s), decoded %d",
		       declared, pages);
	}
	return pages;

fail:
	free(row);
	free(bits);
	free(srow);
	return -1;
}
