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

/* Decode `in` (positioned at the first page) into PBM on `out`.
 * Returns the number of pages written, or -1 when the stream is not PWG
 * Raster this build can handle (unknown colour space, JPEG rows, ...).
 * Failures are already logged; the caller only has to answer the client. */
int pwg_to_pbm(int in, int out);

#endif /* PWG_H */
