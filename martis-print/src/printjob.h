#ifndef PRINTJOB_H
#define PRINTJOB_H

#include <stddef.h>             /* size_t, for pj_submit_fd()'s length */

/*
 * printjob - raw 9100 (HP JetDirect / "socket") print service.
 *
 * Accepts print jobs on TCP 9100 and streams them to the USB printer device
 * node (/dev/usb/lp0). Input formats understood:
 *
 *   raw  - data already in the printer's own wire language (PCL, XQX, ...)
 *          and passed through unmodified;
 *   pbm  - PBM P4/P5 bitmap, fed straight into the raster encoder;
 *   ps/pdf - PostScript or PDF, converted into whatever the attached printer
 *          speaks (see pdl below).
 *
 * "pdl" says what the PRINTER understands, not what the client sends; it is
 * the single knob that decides the rendering target. Two families:
 *
 *   host-based / "GDI" printers - the printer has no page description
 *   language, so the host rasterises each page and wraps it in a vendor
 *   stream. One entry per encoder family (the foo2zjs tools):
 *
 *     xqx      HP XQX       LaserJet M1005/M1120/M1132/M1136, P1005-P2014, M1212nf
 *     zjs      ZjStream     LaserJet 1000/1005, Minolta magicolor 2200/2300
 *     zjs-z1   ZjStream -z1 LaserJet 1018/1020/1022/P2035/M1319
 *     zjs-z2   ZjStream -z2 LaserJet Pro P1102/P1566/P1606dn
 *     zjs-z3   ZjStream -z3 LaserJet Pro CP1025nw (colour)
 *     hp       ZjStream     Color LaserJet 1600/2600n/CP1215
 *     qpdl     QPDL         Samsung CLP-300..620, CLX-2160..3185
 *     slx      SLX          Lexmark C500
 *     lava     LAVA         KM magicolor 1600W..4690MF, Oki C110
 *     hbpl2    HBPL2        Dell 1355/C1765, Epson AcuLaser, Fuji Xerox
 *     hiperc   Hiperc       Oki C301..C5800, Olivetti d-Color
 *     oak      OAK          HP Color LaserJet 1500
 *     oak-z1   OAK -z1      Kyocera KM-1635/2035
 *
 *   One host-based family is NOT a foo2 tool: Samsung's mono lasers
 *   (SCX-4200 / 4x21S / 4500) speak SPL, a banded language of their own.
 *   SpliX implements it, but SpliX is a CUPS filter and wants a CUPS raster,
 *   so the pipeline gains a conversion stage:
 *
 *     spl      SPL/QPDL     Samsung SCX-4321/4521HS/4521F, SCX-4200/4216F/4500
 *              gs pbmraw -> pbm2raster -> rastertoqpdl -> SPL
 *              the dialect (band size, header bytes, algorithm) lives in the
 *              PPD named by cfg->spl_ppd, so a new model is a new PPD file,
 *              not a code change.
 *
 *   standard page description languages - Ghostscript writes the language
 *   itself, no encoder stage:
 *
 *     pcl5   PCL5  - LaserJet III era, 300 dpi ceiling;
 *     pcl5e  PCL5e - LaserJet 4 and later, 600 dpi (also drives most printers
 *            that only claim plain "PCL5");
 *     pcl5c  PCL5c - colour PCL5 (Color LaserJet 5 and friends);
 *     pcl6   PCL XL / PCL6, monochrome (LaserJet 5/6, 4000 series, ...);
 *     pcl6c  PCL XL / PCL6, colour;
 *     ps     PostScript - PS jobs are passed through untouched, PDF is
 *            converted with ps2write.
 *
 *   printers Ghostscript drives natively, still no encoder stage:
 *
 *     hl1250 Brother HL-1050/1070/1250/1270N, forced to 1200x600;
 *     hl1240 Brother HL-1030/1240, forced to 600x600;
 *     legacy everything else gs knows how to talk to: dot-matrix (ESC/P,
 *            ESC/P 2, IBM ProPrinter, OKI MicroLine), older HP DeskJet and
 *            Canon BJC inkjets, Brother HL-720/730, Lexmark 3200. The actual
 *            device name, its fixed raster grid and whether it prints colour
 *            come from cfg->legacy_dev plus the table installed at
 *            /usr/share/martis-print/legacy/devices.tsv.
 *
 * Jobs are served strictly one at a time (the USB device can only be written
 * by one process), with a small accept queue in front of the worker so that
 * a client connecting while another job is printing is not refused outright.
 */

typedef struct {
	const char *dev;      /* printer device node, e.g. /dev/usb/lp0      */
	int         port;     /* TCP port, 0 disables the listener            */
	const char *mode;     /* auto | raw | xqx                             */
	const char *pdl;      /* printer type, see the list above             */
	int         color;    /* 1 = render for a colour engine, 0 = monochrome,
	                       * -1 = decide from the type (default)         */
	int         color_hint; /* what the device ID says the engine is:
	                       * 1 colour, 0 mono, -1 unknown. Only consulted
	                       * when color is -1 and the type ships both.   */
	int         render;   /* 1 = render PS/PDF through Ghostscript,
	                       * 0 = pass every byte straight to the printer
	                       *     (low-CPU mode for slow routers)          */
	int         accept_unknown; /* 1 = let the IPP endpoint pass documents
	                       * whose format nothing recognised straight to
	                       * the printer (special environments; default 0).
	                       * See ipp.accept_unknown in the config file.  */
	const char *res;      /* resolution, e.g. 600x600                     */
	const char *paper;    /* paper name, e.g. A4 / letter                 */
	const char *encoder;  /* encoder binary override (test harness); when
	                       * NULL the type's encoder is looked up in
	                       * /usr/bin                                    */
	const char *spl_ppd;  /* for type "spl": PPD file name (or absolute
	                       * path) under /usr/share/martis-print/spl that
	                       * carries the printer's QPDL dialect           */
	const char *legacy_dev; /* for type "legacy": the Ghostscript device
	                       * name (epson, cdj850, ...). Validated against
	                       * the installed device table; an unknown name
	                       * falls back to "epson" with a log line.      */
	const char *gs;       /* path to Ghostscript (may be absent)          */
	int         threads;  /* parallel page encoders: 0 = auto (physical
	                       * cores), 1 = disable the parallel pipeline   */
	/* Printable area, in mm, relative to the sheet.
	 *
	 * gs renders the page into -dDEVICEWIDTHPOINTS/-dDEVICEHEIGHTPOINTS, and
	 * the raster is then handed to the printer 1:1. Driving the device with
	 * the *paper* size assumes the printer can put ink on the last pixel of
	 * every edge, which no laser can: the mechanism grips the sheet, so a
	 * band on each side never gets toner. Whatever falls outside that band
	 * is physically cut away -- measured on the M1005, a page whose frame
	 * sat exactly on the sheet edge lost its bottom 5 mm and kept a 5 mm
	 * white band at the top (the sheet is pulled 5 mm past the transfer
	 * point). Rendering into the printable area instead keeps every glyph.
	 *
	 * Both are mm shaved off EACH side, so the sheet keeps 2*margin_x of
	 * width and 2*margin_y of height. "Each side" rather than "in total"
	 * because that is how the same number reads for both axes; the caller
	 * sets one value and both ends move together.
	 *
	 * Measured on the M1005: a page whose frame sat exactly on the sheet
	 * edge lost 5 mm at the bottom and kept a 5 mm white band at the top,
	 * i.e. the engine pulls the sheet about 5 mm past the transfer point,
	 * so the whole image lands 5 mm low. A symmetric 5 mm works for that as
	 * well as for the ordinary "the mechanism grips the edge" case, and
	 * leaves 1-2 mm of slack for the sheet-to-sheet drift the same engine
	 * shows (a repeat of the same page lost 3 mm instead of 5 mm).
	 *
	 * 0/0 restores the old "use the whole sheet" behaviour, which is right
	 * for printers that really do print edge to edge. */
	double      margin_x;
	double      margin_y;
} pj_config_t;

/* Create the listening socket. Returns 0 on success, -1 on error
 * (reason available via pj_last_error()). */
int  pj_init(const pj_config_t *cfg);

/* Service one poll cycle: reap a finished job, accept a new connection,
 * start the next queued job. timeout_ms bounds the wait for new
 * connections. Returns 1 when the job state changed (so the caller can
 * refresh its status snapshot), 0 otherwise. */
int  pj_poll(int timeout_ms);

/* 1 while a job is being streamed to the printer. */
int  pj_active(void);

/* 1 when Ghostscript rendering is enabled AND the interpreter is present.
 * Advertising PDF/PostScript/JPEG without it gives the client a "successful"
 * job that can never produce paper, so the IPP attribute list is built from
 * this answer rather than from the configuration flag alone. */
int  pj_render_enabled(void);

/* 1 when the encoder stage is reachable: rendering is on and the data path is
 * not a pure passthrough (print.mode=raw). PWG Raster only needs this much --
 * the client already rasterised the page, Ghostscript is not involved. */
int  pj_encode_enabled(void);

/* Paper currently configured (print.paper, e.g. "A4" / "letter"). The IPP
 * endpoint reports it so a client's paper list preselects what is loaded. */
const char *pj_paper(void);

/* Printer language actually in use ("xqx" when unset or unknown). */
const char *pj_pdl(void);

/* Configured data path: "auto" / "raw" / "xqx". The IPP endpoint needs it to
 * refuse a PWG Raster job when print.mode=raw would send the decoded bitmap
 * to the printer untouched. */
const char *pj_mode(void);

/* 1 when ipp.accept_unknown is enabled: the IPP endpoint hands documents it
 * cannot identify to the printer unchanged instead of answering 0x040a.
 * Off by default -- this is an escape hatch for a legacy client that can only
 * speak IPP and emits the printer's native stream (e.g. HP QXQ). */
int  pj_accept_unknown(void);

/* Resolution the pipeline really renders at: the configured value, clamped to
 * what the printer language can carry (PCL5/ljet3 tops out at 300 dpi). */
const char *pj_res(void);

/* 1 when this job is rendered for a colour engine (bitcmyk + colour devices). */
int  pj_pdl_color(void);

/* 1 when the printer *type* is a colour-only engine (pdl_tab.color == 1):
 * it cannot print a monochrome page at all and needs CMYK input. Distinct
 * from pj_pdl_color(), which is the runtime choice -- a mono engine with
 * print.color=1 still takes 1bpp through the raster path. */
int  pj_type_colour_only(void);

/* 1 when the printer type needs a raster encoder stage, i.e. it is a
 * host-based / "GDI" printer with no page description language of its own. */
int  pj_pdl_hostbased(void);

/* Encoder binary actually in use, or "" for a standard language. */
const char *pj_encoder(void);

/* SPL model description (PPD) in use, or "" for every other printer type. */
const char *pj_spl_ppd(void);

/* Device name actually used for type "legacy" ("" for other types). */
const char *pj_legacy_dev(void);

/* Page encoders the parallel pipeline uses (1 = single-process pipeline). */
int  pj_worker_count(void);

/* Format of the running (or most recent) job: raw/pbm/ps/pdf/"" */
const char *pj_active_fmt(void);

/* Queue a job whose data already lives in a file descriptor (used by the
 * IPP endpoint, which spools the request body to a temp file). The fd must
 * be seeked to the first document byte; ownership passes to printjob on
 * success. fmt is one of raw/pbm/pdf/ps/jpeg. len is the document size in
 * bytes (0 = unknown, read until EOF): an image/jpeg job is wrapped in a
 * one-page PDF container and needs to know where the JPEG ends. Returns 0 on
 * success. */
int  pj_submit_fd(int fd, const char *fmt, size_t len);

/* Counters + last error, for the status file / LuCI. */
void pj_stats(unsigned int *total, unsigned int *failed, const char **last_err);

/* Create a non-blocking listening socket for one address family, with
 * SO_REUSEADDR and FD_CLOEXEC already set. Returns the fd, or -1 when the
 * family or the port is unavailable. Shared by the 9100 and 631 listeners so
 * both are dual-stack in exactly the same way. */
int  pj_socket_listen(int family, int port, int backlog);

/* Close the listener and wait for a running job to finish. */
void pj_shutdown(void);

#endif /* PRINTJOB_H */
