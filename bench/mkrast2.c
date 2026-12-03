/* test-only: have REAL libcups write a v2 raster page, so the byte layout
 * our bridge produces can be diffed against the reference. */
#include <cups/raster.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

int main(void)
{
    cups_raster_t *r = cupsRasterOpen(1, CUPS_RASTER_WRITE);
    cups_page_header2_t h;
    unsigned char *line;
    int y;

    if (!r) { fprintf(stderr, "open failed\n"); return 1; }
    memset(&h, 0, sizeof(h));
    h.HWResolution[0] = h.HWResolution[1] = 600;
    h.PageSize[0] = 595;
    h.PageSize[1] = 842;
    h.cupsWidth = 4958;
    h.cupsHeight = 10;          /* short page, header layout is what matters */
    h.cupsBitsPerColor = 1;
    h.cupsBitsPerPixel = 1;
    h.cupsBytesPerLine = (h.cupsWidth + 7) / 8;
    h.cupsColorOrder = CUPS_ORDER_CHUNKED;
    h.cupsColorSpace = 3;       /* CUPS_CSPACE_K */
    h.cupsCompression = 13;     /* SpliX's QPDL algorithm number */
    h.NumCopies = 1;
    strcpy(h.cupsPageSizeName, "A4");

    if (!cupsRasterWriteHeader2(r, &h)) { fprintf(stderr, "hdr failed\n"); return 2; }
    line = malloc(h.cupsBytesPerLine);
    memset(line, 0xFF, h.cupsBytesPerLine);
    for (y = 0; y < (int)h.cupsHeight; y++)
        if (!cupsRasterWritePixels(r, line, h.cupsBytesPerLine)) return 3;
    free(line);
    cupsRasterClose(r);
    return 0;
}
