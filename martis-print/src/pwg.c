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
 * Scope: the colour spaces Windows actually emits for a monochrome device
 * (1bpp / 8bpp Black, 8bpp sRGB), no compression and PackBits. JPEG-coded
 * rows are rejected with a clear log line rather than printed as garbage.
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
#define PWG_BUF          16384

/* Colour space ids, PWG 5102.4 table 2. */
#define PWG_CS_BLACK     0
#define PWG_CS_SRGB      1
#define PWG_CS_ADOBERGB  3
#define PWG_CS_CMYK      6

/* Compression ids, same table. */
#define PWG_COMP_NONE     0
#define PWG_COMP_PACKBITS 1
#define PWG_COMP_JPEG     2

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

static int src_byte(struct src *s)
{
	if (s->pos >= s->n && src_fill(s) < 0) {
		return -1;
	}
	return s->b[s->pos++];
}

/* PackBits, one row at a time. PWG Raster rows carry no length prefix: the
 * decoder knows how many bytes a row must expand to and stops there, which
 * is also why this cannot be a one-shot buffer decompressor. */
static int src_packbits(struct src *s, unsigned char *dst, size_t need)
{
	size_t i = 0;
	while (i < need) {
		int c = src_byte(s);
		if (c < 0) {
			return -1;
		}
		if (c < 128) {                  /* copy the next c+1 bytes */
			int cnt = c + 1;
			while (cnt-- > 0 && i < need) {
				int v = src_byte(s);
				if (v < 0) {
					return -1;
				}
				dst[i++] = (unsigned char)v;
			}
		} else if (c > 128) {           /* repeat one byte 257-c times */
			int cnt = 257 - c;
			int v = src_byte(s);
			if (v < 0) {
				return -1;
			}
			while (cnt-- > 0 && i < need) {
				dst[i++] = (unsigned char)v;
			}
		}
		/* 128 is a no-op by definition */
	}
	return 0;
}

static uint32_t le32(const unsigned char *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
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
 * shading legible. */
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
 * `colors` is 1 (Black) or 3 (sRGB). */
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

int pwg_to_pbm(int in, int out)
{
	struct src s = { .fd = in, .pos = 0, .n = 0, .eof = 0 };
	unsigned char hdr[PWG_HEADER_SIZE];
	unsigned char *row = NULL;
	unsigned char *bits = NULL;
	size_t rowcap = 0;
	int pages = 0;

	for (;;) {
		int c = src_byte(&s);
		if (c < 0) {
			break;                          /* clean end of job */
		}
		unsigned char sync[4] = { (unsigned char)c, 0, 0, 0 };
		if (src_read(&s, sync + 1, 3) < 0 ||
		    memcmp(sync, "RaS2", 4) != 0) {
			syslog(LOG_WARNING, "pwg: bad sync word "
			       "%02x %02x %02x %02x", sync[0], sync[1], sync[2],
			       sync[3]);
			goto fail;
		}
		memcpy(hdr, sync, 4);
		if (src_read(&s, hdr + 4, PWG_HEADER_SIZE - 4) < 0) {
			syslog(LOG_WARNING, "pwg: truncated page header");
			goto fail;
		}

		uint32_t ver    = le32(hdr + 4);
		uint32_t hlen   = le32(hdr + 8);
		uint32_t height = le32(hdr + 12);
		uint32_t width  = le32(hdr + 16);
		uint32_t bpc    = le32(hdr + 20);
		uint32_t cs     = le32(hdr + 24);
		uint32_t comp   = le32(hdr + 36);

		if (ver != 2 || hlen < PWG_HEADER_SIZE || width == 0 ||
		    height == 0 || width > 40000 || height > 40000) {
			syslog(LOG_WARNING, "pwg: bad header ver=%u hlen=%u "
			       "%ux%u", ver, hlen, width, height);
			goto fail;
		}
		if (hlen > PWG_HEADER_SIZE) {
			unsigned char junk[256];
			size_t extra = hlen - PWG_HEADER_SIZE;
			while (extra) {
				size_t take = extra > sizeof(junk)
				              ? sizeof(junk) : extra;
				if (src_read(&s, junk, take) < 0) {
					goto fail;
				}
				extra -= take;
			}
		}

		unsigned colors = cs == PWG_CS_BLACK ? 1
		                : (cs == PWG_CS_SRGB || cs == PWG_CS_ADOBERGB) ? 3
		                : cs == PWG_CS_CMYK ? 4 : 0;
		if (!colors) {
			syslog(LOG_WARNING, "pwg: colour space %u not supported",
			       cs);
			goto fail;
		}
		if (bpc != 1 && bpc != 8) {
			syslog(LOG_WARNING, "pwg: %u bits per colour not "
			       "supported", bpc);
			goto fail;
		}
		if (comp != PWG_COMP_NONE && comp != PWG_COMP_PACKBITS) {
			syslog(LOG_WARNING, "pwg: compression %u not supported "
			       "(only none/PackBits)", comp);
			goto fail;
		}
		if (colors == 4) {
			syslog(LOG_WARNING, "pwg: CMYK raster not supported");
			goto fail;
		}

		size_t in_row = ((size_t)width * bpc * colors + 7) / 8;
		size_t out_row = ((size_t)width + 7) / 8;
		if (in_row > rowcap) {
			unsigned char *nr = realloc(row, in_row);
			if (!nr) {
				goto fail;
			}
			row = nr;
			rowcap = in_row;
		}
		unsigned char *nb = realloc(bits, out_row);
		if (!nb) {
			goto fail;
		}
		bits = nb;

		char hd[64];
		int hn = snprintf(hd, sizeof(hd), "P4\n%u %u\n", width, height);
		if (put_all(out, hd, (size_t)hn) < 0) {
			goto fail;
		}

		for (uint32_t y = 0; y < height; y++) {
			if (comp == PWG_COMP_PACKBITS) {
				if (src_packbits(&s, row, in_row) < 0) {
					syslog(LOG_WARNING, "pwg: truncated "
					       "row %u of page %d", y, pages + 1);
					goto fail;
				}
			} else if (src_read(&s, row, in_row) < 0) {
				syslog(LOG_WARNING, "pwg: truncated row %u of "
				       "page %d", y, pages + 1);
				goto fail;
			}

			if (bpc == 1 && colors == 1) {
				/* Same bit order as PBM: a straight copy. */
				memcpy(bits, row, out_row);
			} else if (bpc == 8) {
				row_to_bits(row, bits, width, colors, y);
			} else {
				syslog(LOG_WARNING, "pwg: %ubpp %u-colour raster "
				       "not supported", bpc, colors);
				goto fail;
			}
			if (put_all(out, bits, out_row) < 0) {
				goto fail;
			}
		}

		pages++;
		if (pages == 1) {
			syslog(LOG_INFO, "pwg: %ux%u, %ubpp, %u colour(s), "
			       "compression %u", width, height, bpc, colors, comp);
		}
		if (pages >= PWG_MAX_PAGES) {
			syslog(LOG_WARNING, "pwg: stopping after %d pages", pages);
			break;
		}
	}

	free(row);
	free(bits);
	if (pages == 0) {
		syslog(LOG_WARNING, "pwg: no pages in document");
		return -1;
	}
	return pages;

fail:
	free(row);
	free(bits);
	return -1;
}
