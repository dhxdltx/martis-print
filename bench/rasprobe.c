/* test-only: read a CUPS raster with REAL libcups and report what it makes
 * of it, so interop failures can be diagnosed instead of guessed. */
#include <cups/raster.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    cups_raster_t *r = cupsRasterOpen(0, CUPS_RASTER_READ);
    cups_page_header_t h;
    unsigned char buf[8192];
    int page = 0;

    if (!r) { printf("open failed\n"); return 1; }
    memset(&h, 0, sizeof(h));
    while (cupsRasterReadHeader(r, &h)) {
        unsigned got = 0, want = (h.cupsWidth * h.cupsBitsPerPixel + 7) / 8;
        unsigned long total = 0;
        page++;
        printf("page %d: %ux%u bpp=%u bpl=%u comp=%u cs=%u res=%ux%u "
               "pagesize=%ux%u margins=%u,%u copies=%u\n",
               page, h.cupsWidth, h.cupsHeight, h.cupsBitsPerPixel,
               h.cupsBytesPerLine, h.cupsCompression, h.cupsColorSpace,
               h.HWResolution[0], h.HWResolution[1],
               h.PageSize[0], h.PageSize[1], h.Margins[0], h.Margins[1],
               h.NumCopies);
        while ((got = cupsRasterReadPixels(r, buf, sizeof(buf))) > 0)
            total += got;
        printf("  read %lu bytes of pixels (want %lu, row=%u)\n",
               total, (unsigned long)want * h.cupsHeight, want);
    }
    printf("done, %d page(s)\n", page);
    cupsRasterClose(r);
    return 0;
}
