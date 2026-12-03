/* test-only: emit a CUPS raster v3 stream so splix's filter can be driven
 * exactly the way the real pipeline will. Not shipped with the package. */
#include <cups/raster.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    int w = atoi(argv[1]), h = atoi(argv[2]);
    int res = argc > 3 ? atoi(argv[3]) : 600;
    cups_raster_t *r = cupsRasterOpen(1, CUPS_RASTER_WRITE);
    cups_page_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.HWResolution[0] = hdr.HWResolution[1] = res;
    hdr.PageSize[0] = w; hdr.PageSize[1] = h;
    hdr.cupsWidth = w;  hdr.cupsHeight = h;
    hdr.cupsBitsPerColor = 1; hdr.cupsBitsPerPixel = 1;
    hdr.cupsBytesPerLine = (w + 7) / 8;
    hdr.cupsColorOrder = CUPS_ORDER_CHUNKED;
    hdr.cupsColorSpace = 3;   /* CUPS_K */
    /* SpliX overloads this field: it is not a CUPS compression mode but the
     * QPDL band-compression algorithm (13 = 0x0D, 17 = 0x11, 19 = 0x13,
     * 21 = 0x15). CUPS normally copies it out of the PPD's *ColorModel
     * setpagedevice dictionary; nobody compresses the raster itself. */
    hdr.cupsCompression = argc > 4 ? atoi(argv[4]) : 13;
    hdr.NumCopies = 1;
    if (!cupsRasterWriteHeader(r, &hdr)) return 1;
    unsigned char *line = malloc(hdr.cupsBytesPerLine);
    for (int y = 0; y < h; y++) {
        memset(line, 0xFF, hdr.cupsBytesPerLine);
        if (y > 20 && y < 60) memset(line, 0x00, hdr.cupsBytesPerLine);
        if (!cupsRasterWritePixels(r, line, hdr.cupsBytesPerLine)) return 2;
    }
    cupsRasterClose(r); free(line);
    return 0;
}
