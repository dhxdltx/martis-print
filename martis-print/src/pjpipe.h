#ifndef PJPIPE_H
#define PJPIPE_H

#include <stddef.h>
#include <sys/types.h>

/*
 * pjpipe - page-parallel PostScript/PDF -> XQX pipeline.
 *
 *   gs (1 process)                      renders page by page into a pipe
 *        |
 *   splitter (1 thread)                 cuts the PBM stream into pages and
 *        |                              hands each page to an encoder
 *   foo2xqx x N (N processes)           JBIG-encodes one page each, in
 *        |                              parallel, into anonymous temp files
 *   assembler (calling thread)          writes one job frame and the page
 *                                       fragments, strictly in page order
 *
 * The printer still receives exactly one job (PJL JOB ... EOJ), so nothing
 * changes on the wire; only the host-side preprocessing is parallelised.
 */
typedef struct {
	const char *gs;        /* Ghostscript binary                        */
	const char *encoder;   /* foo2xqx binary (must support -F / -K)     */
	const char *res;       /* raster resolution, e.g. 600x600           */
	const char *paper;     /* paper name passed to gs, e.g. A4          */
	int         paper_code; /* foo2xqx -p DMPAPER id for that sheet     */
	/* Printable area, in PostScript points, as decimal strings ("572.2963").
	 * -sPAPERSIZE names the sheet in the tray; this pair says how much of
	 * it the engine can actually reach, and gs then fits the page into
	 * that. NULL keeps the whole sheet (edge-to-edge printers). */
	const char *dev_w;
	const char *dev_h;
	int         src_fd;    /* job source, read by gs (socket or file)   */
	off_t       src_off;   /* first document byte inside src_fd; 0 for a
	                        * socket, > 0 when the IPP endpoint spooled
	                        * the body behind its own envelope           */
	int         dev_fd;    /* printer device node, written by us        */
	int         workers;   /* parallel encoders (clamped to 1..8)       */
	int         window;    /* max pages in flight, 0 = auto             */
} pjpipe_cfg_t;

/*
 * Run one whole job. Blocks until every page has been handed to dev_fd.
 * Returns 0 on success, -1 on failure with a human readable message in err.
 */
int pjpipe_run(const pjpipe_cfg_t *cfg, char *err, size_t errlen);

/* Number of physical cores (SMT siblings are not counted twice).
 * Falls back to the online CPU count when /proc/cpuinfo says nothing. */
int pjpipe_cores(void);

/*
 * How many page encoders to run: `want` if it is 1..8, otherwise the number
 * of physical cores, always clamped by
 *   - free RAM: every in-flight page exists twice (the spool file on /tmp,
 *     which is tmpfs, plus the encoder's own raster), 8.3 MB each at 600 dpi
 *     A4 and 34.8 MB at 1200 dpi, plus ~4 MB per encoder;
 *   - free space on /tmp for the spool files;
 *   - PP_MEM_RESERVE left for Ghostscript and the system.
 * A 128 MB 2-core router lands on 2, a 4/8-core ARM or x86 box on 4/8.
 */
int pjpipe_workers(int want, const char *res);

#endif /* PJPIPE_H */
