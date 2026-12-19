#ifndef PWG_H
#define PWG_H

#include <stddef.h>

/*
 * pwg - PWG Raster (PWG 5102.4) to PBM.
 *
 * This is what Microsoft's IPP class driver sends: it renders the job to
 * PWG Raster and streams it over IPP, so no XPS/XAML renderer is needed on
 * the device. The decoder writes a multi-page PBM (P4) which is exactly what
 * the existing host-based encoder stage already consumes.
 */

/* Decode `in` (positioned at the "RaS2" sync word) into PBM on `out`.
 *
 * `want_dpi` is the rate the encoder stage will encode at; each page header
 * carries its own HWResolution, so a page rasterised at another rate is
 * refused *before* any pixels are written (a 300 dpi page encoded at 600
 * would print at half size). Pass 0 to skip the check.
 *
 * Returns the number of pages written, or -1 when the stream is not PWG
 * Raster this build can handle (unknown colour space, truncation, ...).
 * Failures are already logged; the caller only has to answer the client. */
int pwg_to_pbm(int in, int out, int want_dpi);

#endif /* PWG_H */
