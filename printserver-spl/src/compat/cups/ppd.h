/*
 * cups/ppd.h -- minimal stand-in for the CUPS PPD header.
 *
 * Only the readers SpliX calls are declared.  The parsing rules follow
 * CUPS exactly, including the detail that trips people up: for a line
 * like
 *
 *     *QPDL BandSize: "128"
 *
 * CUPS stores name="QPDL" and spec="BandSize" -- the FIRST word becomes
 * the name and the SECOND becomes the spec, which is the opposite of
 * what the parameter names suggest.  SpliX calls
 * ppdFindAttr(ppd, "QPDL", "BandSize") accordingly, so the "wrong"
 * order here is actually the compatible one.  Verified against CUPS
 * 2.4 with bench/ppdprobe.c before writing this file.
 */
#ifndef _CUPS_PPD_H_
#define _CUPS_PPD_H_

#include <cups/cups.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PPD_MAX_NAME 64
#define PPD_MAX_TEXT 128
#define PPD_MAX_CHAR 256

/* One "*Word1: value" or "*Word1 Word2: value" line. */
typedef struct ppd_attr_s
{
    char name[PPD_MAX_NAME];  /* first word, e.g. "QPDL"          */
    char spec[PPD_MAX_NAME];  /* second word or "", e.g. "BandSize" */
    char value[PPD_MAX_CHAR]; /* text after the colon, unquoted   */
} ppd_attr_t;

/* One choice of an option, e.g. "*PageSize A4/A4: "<</PageSize[...]>>"". */
typedef struct ppd_choice_s
{
    char keyword[PPD_MAX_NAME]; /* owning option, e.g. "PageSize" */
    char choice[PPD_MAX_NAME];  /* choice name, e.g. "A4"         */
    char text[PPD_MAX_TEXT];    /* human readable part after '/'  */
    char code[PPD_MAX_CHAR];    /* PostScript fragment            */
    int marked;                 /* 1 when it is the default       */
} ppd_choice_t;

/* Page geometry in points, as returned by ppdPageSize(). */
typedef struct ppd_size_s
{
    char name[PPD_MAX_NAME];
    float width, length;        /* paper size                     */
    float left, bottom;         /* imageable area lower-left      */
    float right, top;           /* imageable area upper-right     */
} ppd_size_t;

typedef struct ppd_file_s ppd_file_t;

ppd_file_t *ppdOpenFile(const char *filename);
void ppdClose(ppd_file_t *ppd);

/* Mark every "*Default<Option>: <choice>" as the current choice. */
void ppdMarkDefaults(ppd_file_t *ppd);

/* Apply "Option=Choice" pairs, as CUPS does for the 5th filter argument. */
void cupsMarkOptions(ppd_file_t *ppd, int num_options, cups_option_t *options);

/*
 * Look up an attribute.  name compares against ppd_attr_t.name (the first
 * word), spec against ppd_attr_t.spec (the second word).  Either may be
 * NULL to mean "don't care".  ppdFindAttr(ppd, "Manufacturer", NULL)
 * therefore returns the plain "*Manufacturer: ..." line.
 */
ppd_attr_t *ppdFindAttr(ppd_file_t *ppd, const char *name, const char *spec);

/* The choice currently marked for an option keyword, or NULL. */
ppd_choice_t *ppdFindMarkedChoice(ppd_file_t *ppd, const char *keyword);

/*
 * Page size in points.  name may be NULL for the currently marked
 * PageSize.  Sizes come from "*PageSize <name>: "<</PageSize[w h]>>""
 * (or the older "*PaperDimension <name>: "w h""), the margins from
 * "*ImageableArea <name>: "l b r t"".
 */
ppd_size_t *ppdPageSize(ppd_file_t *ppd, const char *name);

#ifdef __cplusplus
}
#endif

#endif /* _CUPS_PPD_H_ */
