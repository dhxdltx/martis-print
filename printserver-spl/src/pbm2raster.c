/*
 * pbm2raster.c -- turn Ghostscript's PBM output into a CUPS raster stream.
 *
 * Why this exists: SpliX is a CUPS filter.  Its input is not a bitmap but
 * a CUPS raster job (the format gstoraster produces), and it refuses
 * anything else.  Our daemon has Ghostscript emit P4 (raw 1-bit PBM),
 * because that is what every other encoder in this tree consumes.  This
 * bridge converts one into the other so SpliX can stay completely
 * unmodified.
 *
 *   gs -sDEVICE=pbmraw | pbm2raster -r600 -c13 | rastertoqpdl ...
 *
 * Two details that are easy to get wrong and produce blank pages:
 *
 *   1. cupsCompression is NOT a CUPS compression mode here.  SpliX reads
 *      it as the QPDL band-compression algorithm (13 = 0x0D, 17 = 0x11,
 *      19 = 0x13, 21 = 0x15) -- CUPS normally copies that value out of the
 *      PPD's *ColorModel setpagedevice dictionary.  A value SpliX does not
 *      know makes it abort with "Compression algorithm 0x.. does not
 *      exist" after writing a few hundred bytes of header.
 *   2. cupsBytesPerLine must equal the PBM stride.  For 1 bit per pixel
 *      both are (width + 7) / 8, so rows are copied verbatim.
 *
 * The pixel data is written uncompressed; that is consistent, because the
 * field above is already being used for something else.
 *
 * Licence: GPL-2.0-or-later.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>

#include <cups/raster.h>
#include <cups/ppd.h>

#ifndef HDR_SIZE
/*
 * A CUPS raster page is exactly three things:
 *
 *     4 bytes   sync word, "RaS3"
 *     1796      page header (the version 2 layout)
 *     N bytes   pixel data, cupsBytesPerLine * cupsHeight, uncompressed
 *
 * There is NO length field: the reader derives the page size from the
 * header.  All integers are little-endian.  (Verified byte for byte
 * against a stream written by real libcups -- bench/mkrast2.c.)
 *
 * The v1 header is only the first 420 bytes; gstoraster, which is what
 * SpliX normally receives, writes the full 1796, so we do too.  The tail
 * stays zero because SpliX never looks at it.
 */
#define HDR_SIZE 1796
#endif
#define HDR_V1_SIZE 420       /* the part this program actually fills in */

static int verbose;

static void put_le32(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

/* Read one PBM token, skipping whitespace and '#' comments. */
static int pbm_token(FILE *fp, char *buf, size_t len)
{
    size_t n = 0;
    int c;

    for (;;) {
        c = getc(fp);
        if (c == '#') {
            while (c != EOF && c != '\n')
                c = getc(fp);
            continue;
        }
        if (c == EOF)
            return 0;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
            continue;
        break;
    }

    while (c != EOF && c != ' ' && c != '\t' && c != '\r' && c != '\n') {
        if (n + 1 < len)
            buf[n++] = (char)c;
        c = getc(fp);
    }
    buf[n] = 0;
    return n > 0;
}

/*
 * Read a P4 header.  Returns 1 for a page, 0 at end of input, -1 on a
 * malformed stream.  A single trailing whitespace byte after the height
 * is consumed, as PBM requires.
 */
static int pbm_header(FILE *fp, unsigned *w, unsigned *h)
{
    char tok[64];
    char magic[8];

    if (!pbm_token(fp, magic, sizeof(magic)))
        return 0;                     /* clean EOF */
    if (strncmp(magic, "P4", 2)) {
        fprintf(stderr, "pbm2raster: unsupported PBM magic '%s' "
                "(need P4 raw bitmap)\n", magic);
        return -1;
    }
    if (!pbm_token(fp, tok, sizeof(tok)))
        return -1;
    *w = (unsigned)strtoul(tok, NULL, 10);
    if (!pbm_token(fp, tok, sizeof(tok)))
        return -1;
    *h = (unsigned)strtoul(tok, NULL, 10);
    if (!*w || !*h || *w > 65535 || *h > 65535) {
        fprintf(stderr, "pbm2raster: implausible page size %ux%u\n", *w, *h);
        return -1;
    }
    return 1;
}

static int write_page(FILE *in, FILE *out, unsigned w, unsigned h,
                      unsigned dpi_x, unsigned dpi_y, unsigned compression,
                      unsigned copies)
{
    cups_page_header_t hdr;
    unsigned char raw[HDR_SIZE];
    unsigned char sync[4];
    unsigned char *row;
    unsigned stride = (w + 7) / 8;
    unsigned long pagelen = (unsigned long)stride * h;
    unsigned y;
    int i;

    memset(&hdr, 0, sizeof(hdr));

    hdr.HWResolution[0] = dpi_x;
    hdr.HWResolution[1] = dpi_y;
    hdr.NumCopies = copies ? copies : 1;
    /* Pixels -> points, so that a filter which trusts the header instead of
     * the PPD still gets the right physical page. */
    hdr.PageSize[0] = (unsigned)(w * 72.0 / dpi_x + 0.5);
    hdr.PageSize[1] = (unsigned)(h * 72.0 / dpi_y + 0.5);

    hdr.cupsWidth = w;
    hdr.cupsHeight = h;
    hdr.cupsBitsPerColor = 1;
    hdr.cupsBitsPerPixel = 1;
    hdr.cupsBytesPerLine = stride;
    hdr.cupsColorOrder = CUPS_ORDER_CHUNKED;
    hdr.cupsColorSpace = CUPS_CSPACE_K;    /* one ink, 1 bit each */
    hdr.cupsCompression = compression;     /* QPDL algorithm, see header */
    hdr.cupsRowCount = 0;
    hdr.cupsRowFeed = 0;
    hdr.cupsRowStep = 0;
    hdr.Margins[0] = 0;
    hdr.Margins[1] = 0;

    /* Serialise: the four 64-byte strings are ASCII, then 41 little-endian
     * words.  The remaining 1376 bytes of the v2 header stay zero. */
    memset(raw, 0, sizeof(raw));
    memcpy(raw, &hdr, HDR_V1_SIZE);
    for (i = 0; i < 41; i++)
        put_le32(raw + 256 + i * 4, ((unsigned *)&hdr)[64 + i]);

    /* The sync word is a little-endian uint32, 0x52615333 ("RaS3" spelled
     * backwards on disk).  Writing the ASCII string instead is the classic
     * way to produce a stream that real libcups silently refuses. */
    put_le32(sync, 0x52615333u);
    if (fwrite(sync, 1, 4, out) != 4)
        return -1;
    if (fwrite(raw, 1, HDR_SIZE, out) != HDR_SIZE)
        return -1;

    row = malloc(stride);
    if (!row) {
        fprintf(stderr, "pbm2raster: out of memory for a %u byte row\n",
                stride);
        return -1;
    }
    for (y = 0; y < h; y++) {
        if (fread(row, 1, stride, in) != stride) {
            fprintf(stderr, "pbm2raster: truncated pixel data at line %u "
                    "of %u\n", y, h);
            free(row);
            return -1;
        }
        if (fwrite(row, 1, stride, out) != stride) {
            fprintf(stderr, "pbm2raster: short write: %s\n", strerror(errno));
            free(row);
            return -1;
        }
    }
    free(row);

    if (verbose)
        fprintf(stderr, "pbm2raster: page %ux%u px, %u B/line, %lu B, "
                "algo 0x%X, %u dpi\n", w, h, stride, pagelen,
                compression, dpi_x);
    return 0;
}

/*
 * Pull the two numbers that describe the printer's dialect out of its PPD:
 * the QPDL compression algorithm (SpliX reads it from the *ColorModel
 * setpagedevice dictionary, where CUPS normally keeps it) and the
 * resolution the model expects.  Both are per-model, so hard-coding them
 * would make every new PPD a code change.
 */
static void load_ppd(const char *path, unsigned *compression,
                     unsigned *dpi_x, unsigned *dpi_y)
{
    ppd_file_t *ppd = ppdOpenFile(path);
    ppd_choice_t *c;
    const char *p;
    float ax, ay;

    if (!ppd) {
        fprintf(stderr, "pbm2raster: cannot read PPD %s, keeping defaults "
                "(algo 0x%X, %ux%u dpi)\n", path, *compression,
                *dpi_x, *dpi_y);
        return;
    }
    ppdMarkDefaults(ppd);

    c = ppdFindMarkedChoice(ppd, "ColorModel");
    if (c && (p = strstr(c->code, "/cupsCompression")) != NULL) {
        unsigned v;
        if (sscanf(p + 16, "%u", &v) == 1)
            *compression = v;
    }

    c = ppdFindMarkedChoice(ppd, "Resolution");
    if (c && (p = strstr(c->code, "/HWResolution[")) != NULL) {
        if (sscanf(p + 15, "%f %f", &ax, &ay) == 2 && ax > 0 && ay > 0) {
            *dpi_x = (unsigned)(ax + 0.5);
            *dpi_y = (unsigned)(ay + 0.5);
        }
    }

    ppdClose(ppd);
}

int main(int argc, char **argv)
{
    unsigned dpi_x = 600, dpi_y = 600;
    unsigned compression = 13;     /* 0x0D, what the SCX-4x21 PPDs ask for */
    unsigned copies = 1;
    const char *ppd_path = NULL;
    FILE *in = stdin;
    int opt, pages = 0;

    while ((opt = getopt(argc, argv, "r:c:n:p:v")) != -1) {
        switch (opt) {
        case 'p':
            ppd_path = optarg;
            break;
        case 'r':
            if (sscanf(optarg, "%ux%u", &dpi_x, &dpi_y) != 2) {
                dpi_y = dpi_x;
                if (sscanf(optarg, "%u", &dpi_x) != 1) {
                    fprintf(stderr, "pbm2raster: bad -r '%s'\n", optarg);
                    return 2;
                }
                dpi_y = dpi_x;
            }
            break;
        case 'c':
            compression = (unsigned)strtoul(optarg, NULL, 0);
            break;
        case 'n':
            copies = (unsigned)strtoul(optarg, NULL, 10);
            if (!copies)
                copies = 1;
            break;
        case 'v':
            verbose = 1;
            break;
        default:
            fprintf(stderr,
                    "Usage: pbm2raster [-r dpi[xdpi]] [-c algo] [-n copies] "
                    "[-p ppd] [-v] [file]\n"
                    "  Reads a P4 (raw PBM) stream, possibly multi-page, "
                    "and writes a CUPS raster.\n"
                    "  -c is the QPDL band algorithm (default 13 = 0x0D).\n"
                    "  -p reads the algorithm and resolution from a SpliX "
                    "PPD instead.\n");
            return 2;
        }
    }

    /* The PPD is the authority: it is what rastertoqpdl will be given, so
     * both stages must agree on the dialect. */
    if (ppd_path)
        load_ppd(ppd_path, &compression, &dpi_x, &dpi_y);

    if (optind < argc) {
        in = fopen(argv[optind], "rb");
        if (!in) {
            fprintf(stderr, "pbm2raster: cannot open %s: %s\n",
                    argv[optind], strerror(errno));
            return 2;
        }
    }
    setvbuf(stdout, NULL, _IOFBF, 64 * 1024);

    for (;;) {
        unsigned w, h;
        int rc = pbm_header(in, &w, &h);
        if (rc == 0)
            break;
        if (rc < 0)
            return 1;
        if (write_page(in, stdout, w, h, dpi_x, dpi_y, compression,
                       copies) < 0)
            return 1;
        pages++;
    }

    if (fflush(stdout)) {
        fprintf(stderr, "pbm2raster: flush failed: %s\n", strerror(errno));
        return 1;
    }
    if (!pages) {
        fprintf(stderr, "pbm2raster: no page found in the input\n");
        return 1;
    }
    return 0;
}
