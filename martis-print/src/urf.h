#ifndef URF_H
#define URF_H

#include <stddef.h>

/*
 * urf - Apple Raster (image/urf) to PBM.
 *
 * This is what macOS and iOS actually send to an AirPrint printer that
 * advertises image/urf, and it is the only page format a client produces
 * that does not need Ghostscript: the client has already rasterised the
 * page, so the device only unpacks it. That matters on targets where gs
 * does not fit (16 MB flash routers) -- without this decoder such a device
 * can print from Windows/Mopria but not from a Mac.
 *
 * The output is a multi-page PBM (P4), the same shape pwg_to_pbm() produces,
 * so it lands on the encoder stage that already exists.
 */

/* Decode `in` (positioned at the "UNIRAST" sync word, which the caller has
 * already peeked at) into PBM on `out`.
 *
 * `want_dpi` is the rate the encoder downstream will encode at. A URF page
 * header carries its own dpi (unlike PWG, where only the IPP
 * printer-resolution attribute knows it), so the page is refused *before* any
 * pixels are written when the two disagree -- a 300 dpi page encoded as 600
 * comes out as half a sheet. Pass 0 to skip the check.
 *
 * Returns the number of pages written, or -1 when the stream is not URF this
 * build can handle (unknown bits per pixel, size mismatch, truncation).
 * Failures are already logged; the caller only has to answer the client. */
int urf_to_pbm(int in, int out, int want_dpi);

#endif /* URF_H */
