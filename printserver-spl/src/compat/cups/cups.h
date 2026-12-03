/*
 * cups/cups.h -- minimal stand-in for the CUPS core header.
 *
 * SpliX is built against libcups, but it only ever touches a handful of
 * entry points: the raster reader and the PPD reader.  The full library
 * costs ~700 KB installed plus libpng, which is a lot of flash for a
 * router whose only job is to turn a raster into a QPDL stream.
 *
 * So instead of linking libcups we provide the slice SpliX actually uses.
 * The ABI and the semantics are copied from CUPS 2.2 (Apache-2.0); the
 * implementation lives in ../cups_compat.c.  SpliX itself is not modified
 * in any way -- it still says #include <cups/cups.h> and still calls the
 * functions by their real names.
 *
 * What is intentionally NOT here: destinations, IPP, HTTP, job tickets,
 * subscriptions, printer enumeration.  Nothing in this project needs them.
 */
#ifndef _CUPS_CUPS_H_
#define _CUPS_CUPS_H_

/*
 * Real CUPS pulls the usual C library headers in through cups.h, and SpliX
 * relies on that: document.cpp uses memset()/memcpy()/STDIN_FILENO without
 * including anything itself.  Keep the same contract or the sources stop
 * compiling, which would defeat the point of not touching them.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A single "name=value" pair from an options string.  Owned by the caller
 * after cupsParseOptions() and released with cupsFreeOptions(). */
typedef struct cups_option_s
{
    char *name;
    char *value;
} cups_option_t;

/*
 * Parse "name=value name2=value2" into an array.  Quoted values ("a b")
 * keep their spaces.  num_options may be 0 and the array may be NULL;
 * the result is appended to the existing array, exactly like CUPS.
 */
int cupsParseOptions(const char *arg, int num_options, cups_option_t **options);

/* Free an array returned by cupsParseOptions(). */
void cupsFreeOptions(int num_options, cups_option_t *options);

#ifdef __cplusplus
}
#endif

#endif /* _CUPS_CUPS_H_ */
