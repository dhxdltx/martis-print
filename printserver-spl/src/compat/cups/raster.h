/*
 * cups/raster.h -- minimal stand-in for the CUPS raster header.
 *
 * The 420-byte "version 1" page header is reproduced field for field in
 * the CUPS wire order, and all integers on disk are big-endian, so a
 * stream written here can be read by real CUPS and vice versa.
 *
 * SpliX overloads one field in a way that is worth knowing before
 * touching this file: cups_page_header_t.cupsCompression does NOT hold a
 * CUPS compression mode.  It carries the QPDL band-compression algorithm
 * number (0x0D / 0x0E / 0x11 / 0x13 / 0x15), which CUPS happens to copy
 * out of the PPD's *ColorModel setpagedevice dictionary.  The pixel data
 * itself is never compressed.  See document.cpp in SpliX.
 */
#ifndef _CUPS_RASTER_H_
#define _CUPS_RASTER_H_

/* CUPS's raster.h includes cups.h, and SpliX counts on the C library
 * headers that come with it (document.cpp uses STDIN_FILENO directly). */
#include <cups/cups.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Only the values this project can emit or must recognise are listed. */
typedef enum cups_cspace_e
{
    CUPS_CSPACE_W = 0,        /* grayscale                       */
    CUPS_CSPACE_RGB = 1,      /* red, green, blue                */
    CUPS_CSPACE_K = 3,        /* black, 1 bit = 1 ink            */
    CUPS_CSPACE_CMYK = 6      /* cyan, magenta, yellow, black    */
} cups_cspace_t;

typedef enum cups_order_e
{
    CUPS_ORDER_CHUNKED = 0,   /* chunky pixels (the only one used) */
    CUPS_ORDER_BANDED = 1,
    CUPS_ORDER_PLANAR = 2
} cups_order_t;

typedef enum cups_rasteinfo_e
{
    CUPS_RASTER_READ = 0,
    CUPS_RASTER_WRITE = 1
} cups_rasteinfo_t;

typedef struct cups_page_header_s
{
    /**** Standard Page Device Dictionary String Values ****/
    char MediaClass[64];
    char MediaColor[64];
    char MediaType[64];
    char OutputType[64];

    /**** Standard Page Device Dictionary Integer Values ****/
    unsigned AdvanceDistance;
    unsigned AdvanceMedia;
    unsigned Collate;
    unsigned CutMedia;
    unsigned Duplex;
    unsigned HWResolution[2];
    unsigned ImagingBoundingBox[4];
    unsigned InsertSheet;
    unsigned Jog;
    unsigned LeadingEdge;
    unsigned Margins[2];
    unsigned ManualFeed;
    unsigned MediaPosition;
    unsigned MediaWeight;
    unsigned MirrorPrint;
    unsigned NegativePrint;
    unsigned NumCopies;
    unsigned Orientation;
    unsigned OutputFaceUp;
    unsigned PageSize[2];
    unsigned Separations;
    unsigned TraySwitch;
    unsigned Tumble;

    /**** CUPS Page Device Dictionary Values ****/
    unsigned cupsWidth;
    unsigned cupsHeight;
    unsigned cupsMediaType;
    unsigned cupsBitsPerColor;
    unsigned cupsBitsPerPixel;
    unsigned cupsBytesPerLine;
    unsigned cupsColorOrder;
    unsigned cupsColorSpace;
    unsigned cupsCompression;
    unsigned cupsRowCount;
    unsigned cupsRowFeed;
    unsigned cupsRowStep;
} cups_page_header_t;

typedef struct cups_raster_s cups_raster_t;

cups_raster_t *cupsRasterOpen(int fd, int mode);
void cupsRasterClose(cups_raster_t *r);
unsigned cupsRasterReadHeader(cups_raster_t *r, cups_page_header_t *h);
unsigned cupsRasterReadPixels(cups_raster_t *r, unsigned char *buf, unsigned len);

#ifdef __cplusplus
}
#endif

#endif /* _CUPS_RASTER_H_ */
