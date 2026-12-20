/*
 * printjob.c - raw 9100 print service.
 *
 * Chain:  socket :9100 -> [gs (ps/pdf -> printer language)] -> /dev/usb/lp0
 *
 * There are two families of targets, and the difference decides whether the
 * chain has a second stage at all:
 *
 *   standard languages (pcl5/pcl5e/pcl5c/pcl6/pcl6c/ps)
 *       Ghostscript writes the language itself; the stream goes straight to
 *       the device. One process, no encoder.
 *
 *   host-based / "GDI" printers (xqx/zjs/zjs-z1/zjs-z2/zjs-z3/hp/qpdl/slx/
 *   lava/hbpl2/hiperc/oak/oak-z1)
 *       The printer has no page description language: the host must rasterise
 *       the page and wrap it in a vendor stream. Ghostscript emits a bitmap
 *       (pbmraw for monochrome, bitcmyk for colour) and the matching foo2xxx
 *       tool encodes it.
 */
#include "printjob.h"
#include "pjpipe.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <time.h>
#include <signal.h>
#include <poll.h>
#include <syslog.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define PJ_QUEUE_MAX   4
#define PJ_PEEK_LEN    512
/* One job command line. A JPEG job carries the whole PDF wrapper (head and
 * tail, see jpeg_pdf_parts()) inline, so 1024 was no longer comfortable:
 * wrapper (~750 B) + gs/encoder arguments (~400 B) + shell syntax (~60 B). */
#define PJ_LINE_MAX    2048
/* The two halves of the PDF wrapper around a JPEG; see jpeg_pdf_parts().
 * Head: header line + objects 1-4 + the image object up to "stream". Tail:
 * the rest of the image object + xref + trailer. */
#define PJ_JPEG_HEAD   896
#define PJ_JPEG_TAIL   384
/* A wedged renderer must never block the queue forever: the USB node has a
 * single writer, so one stuck gs would take the whole printer offline. */
#define PJ_JOB_TIMEOUT 600

/* What the attached printer natively speaks.
 *
 * encoder     foo2xxx tool that turns the bitmap into the printer's wire
 *             format, or NULL when Ghostscript writes the language itself.
 *             The binary lives in /usr/bin (or the -x override).
 * args        fixed arguments for that encoder (the foo2 tools use -z to
 *             pick a protocol *variant*: -z1 is a different ZjStream dialect,
 *             not a cosmetic option, so it belongs to the type).
 * dev_mono    Ghostscript device for a monochrome job.
 * dev_color   Ghostscript device for a colour job; NULL = this type cannot
 *             do colour at all (the old standalone PCL5 devices, mostly).
 * max_dpi     ceiling of the language/printer class, 0 = no clamp.
 * color       -1 = this family ships both mono and colour engines, so the
 *             model (IEEE 1284 device ID) decides; 0 / 1 = the family is
 *             monochrome / colour throughout and the model cannot change it.
 * preamble    bytes the gs device does NOT emit but the printer needs before
 *             it will accept the stream (a printf(1) format string).
 *
 * Notes measured on Ghostscript 10.05.1:
 *   - pxlmono/pxlcolor already emit UEL + "@PJL ... ENTER LANGUAGE = PCLXL"
 *     themselves, so adding our own would send a second UEL and terminate
 *     the PJL session gs just opened. No preamble for PCL XL.
 *   - ljet3/ljet4/cljet5pr start with ESC E ("PCL reset") but do not leave a
 *     PJL session, so a leading UEL is what gets a printer out of a stuck
 *     language from a previous job. 9 bytes, ignored by non-PJL printers.
 *   - cljet5 (without "pr") rejects any portrait media size with
 *     "rangecheck in .putdeviceprops": the Color LaserJet 5 device is
 *     landscape-native and refuses to rotate. cljet5pr is the same driver
 *     with rotation handled internally, so portrait A4 works.
 *   - ljet3 and cljet5* only support 75/100/150/300 dpi; ljet4 and the PCL XL
 *     devices do 600.
 *   - bitcmyk writes raw CMYK planes with NO header, so a colour job must
 *     also pass -g WxH to the encoder (see page_pixels()); pbmraw carries
 *     its own P4 header and needs nothing.
 *
 * The type names follow the foomatic driver names in the foo2zjs tree
 * (foomatic-db/driver/<driver>.xml), so "zjs-z1" here is exactly what
 * "foo2zjs-wrapper -z1" means upstream, and the printer lists in the LuCI
 * page come from the matching printer/<model>.xml entries.
 */
static const struct {
	const char *name;
	const char *encoder;
	const char *args;
	const char *dev_mono;
	const char *dev_color;
	int         max_dpi;
	int         color;
	const char *preamble;
} pdl_tab[] = {
	/* ---- host-based: raster, then a foo2xxx encoder ----------------
	 * The trailing -zN is *not* cosmetic: it selects the protocol variant
	 * the model expects, and the same binary drives wildly different
	 * hardware with it. The mapping below is taken from each tool's own
	 * model list in its source header (and matches foomatic-db's
	 * driver/<driver>.xml one-to-one), not from guesswork:
	 *   foo2zjs   -z0 2200DL/2300DL/2430DL, HP1000/1005
	 *             -z1 HP1018/1020/1022
	 *             -z2 HP LaserJet Pro P1102/P1566/P1606
	 *             -z3 HP LaserJet Pro CP1025nw (colour only)
	 *   foo2qpdl  -z0 CLP-300/CLX-2160/3160, -z1 CLP-600
	 *             -z2 CLP-310/315/325/610/CLX-3175, -z3 CLP-365/620
	 *   foo2lava  -z0 magicolor 2490/2530 + Phaser 6115MFP
	 *             -z1 magicolor 2480, -z2 magicolor 16xx/4690 + Oki C110
	 *   foo2oak   -z0 HP Color LaserJet 1500, -z1 Kyocera KM-1635/2035
	 * (foo2xqx, foo2hp, foo2slx, foo2hbpl2 and foo2hiperc have no -z.) */
	{ "xqx",      "foo2xqx",   NULL,  "pbmraw",  "bitcmyk", 0,  0, NULL },
	{ "zjs",      "foo2zjs",   "-z0", "pbmraw",  "bitcmyk", 0, -1, NULL },
	{ "zjs-z1",   "foo2zjs",   "-z1", "pbmraw",  "bitcmyk", 0,  0, NULL },
	{ "zjs-z2",   "foo2zjs",   "-z2", "pbmraw",  "bitcmyk", 0,  0, NULL },
	{ "zjs-z3",   "foo2zjs",   "-z3", "pbmraw",  "bitcmyk", 0,  1, NULL },
	{ "hp",       "foo2hp",    NULL,  "pbmraw",  "bitcmyk", 0,  1, NULL },
	{ "qpdl",     "foo2qpdl",  "-z0", "pbmraw",  "bitcmyk", 0,  1, NULL },
	{ "qpdl-z1",  "foo2qpdl",  "-z1", "pbmraw",  "bitcmyk", 0,  1, NULL },
	{ "qpdl-z2",  "foo2qpdl",  "-z2", "pbmraw",  "bitcmyk", 0,  1, NULL },
	{ "qpdl-z3",  "foo2qpdl",  "-z3", "pbmraw",  "bitcmyk", 0,  1, NULL },
	{ "slx",      "foo2slx",   NULL,  "pbmraw",  "bitcmyk", 0,  1, NULL },
	{ "lava",     "foo2lava",  "-z0", "pbmraw",  "bitcmyk", 0,  1, NULL },
	{ "lava-z1",  "foo2lava",  "-z1", "pbmraw",  "bitcmyk", 0,  1, NULL },
	{ "lava-z2",  "foo2lava",  "-z2", "pbmraw",  "bitcmyk", 0,  1, NULL },
	{ "hbpl2",    "foo2hbpl2", NULL,  "pbmraw",  "bitcmyk", 0, -1, NULL },
	{ "hiperc",   "foo2hiperc",NULL,  "pbmraw",  "bitcmyk", 0, -1, NULL },
	{ "oak",      "foo2oak",   "-z0", "pbmraw",  "bitcmyk", 0,  1, NULL },
	{ "oak-z1",   "foo2oak",   "-z1", "pbmraw",  "bitcmyk", 0,  0, NULL },
	/* ---- SPL: gs -> pbm2raster -> rastertoqpdl (SpliX) ---------------
	 * Samsung's mono lasers are not QPDL: the SCX-4x21S/4200/4500 line
	 * speaks "SPL", banded, with its own header bytes and compression
	 * algorithms. The only open implementation is SpliX, which is a CUPS
	 * filter and therefore cannot read the PBM the foo2 tools take --
	 * pbm2raster sits in between and wraps it as a CUPS raster.
	 * The dialect (band size, QPDL version, header bytes, algorithm) is
	 * entirely in the PPD named by cfg->spl_ppd, so supporting another
	 * model means dropping another PPD in, not rebuilding. Monochrome
	 * only: every SPL model in SpliX's PPD set is a mono engine. */
	{ "spl",      "rastertoqpdl", NULL, "pbmraw", NULL,    600, 0, NULL },
	/* ---- Brother HBP/GDI: gs -> pbmraw -> rastertobrlaser ------------
	 * Not a page language at all: the HL-2140/2240/2260 family reports
	 * "CMD:PJL,HBP" and the HL-2260 datasheet lists its emulation as GDI,
	 * so the host has to rasterise and wrap the page in Brother's own
	 * stream. brlaser is that encoder (upstream is a CUPS filter; we
	 * replaced only its input side -- see printserver-brlaser/src/ORIGIN.md).
	 *
	 * 600 is the hard ceiling on purpose. The 1200 dpi mode these engines
	 * advertise is reached through PJL RAS1200MODE, which is the same
	 * horizontal-doubling trick as hl1250 -- and HL-2140 owners report
	 * blank pages when that mode is used. The encoder implements it, the
	 * default does not use it.
	 *
	 * Colour 0: every model in brlaser's list is a mono engine. */
	{ "brlaser",  "rastertobrlaser", NULL, "pbmraw", NULL, 600, 0, NULL },
	/* ---- devices Ghostscript implements itself, no encoder ------------
	 * These printers speak neither PCL nor PostScript and are not
	 * host-based: gs has a native driver that emits their own byte stream.
	 * hl1250/hl1240 are fixed, well-known lasers with real demand, so they
	 * get first-class entries; everything else lives under "legacy" and is
	 * picked by name from /usr/share/martis-print/legacy/devices.tsv, which
	 * is also what the LuCI dropdown reads. One file, so the menu and the
	 * renderer cannot drift apart.
	 *
	 * The resolution of a legacy device is NOT a ceiling to clamp against:
	 * dot-matrix engines accept only a couple of exact grids (epson at
	 * 240x72, okiibm at 240x144, ...) and mis-render at anything else, so
	 * clamp_res() forces the row's grid instead of clamping. */
	{ "hl1250",   NULL, NULL, "hl1250", NULL,  1200, 0, NULL },
	{ "hl1240",   NULL, NULL, "hl1240", NULL,   600, 0, NULL },
	{ "legacy",   NULL, NULL, NULL,     NULL,     0, -1, NULL },
	/* ---- standard page description languages ------------------------ */
	{ "pcl5",   NULL, NULL, "ljet3",    "cljet5pr", 300, -1, "\\033%%-12345X" },
	{ "pcl5e",  NULL, NULL, "ljet4",    "cljet5pr", 300, -1, "\\033%%-12345X" },
	{ "pcl5c",  NULL, NULL, "cljet5pr", "cljet5pr", 300, 1, "\\033%%-12345X" },
	{ "pcl6",   NULL, NULL, "pxlmono",  "pxlcolor", 600, -1, NULL },
	{ "pcl6c",  NULL, NULL, "pxlcolor", "pxlcolor", 600, 1, NULL },
	{ "ps",     NULL, NULL, "ps2write", NULL,       0,  -1, NULL },
};
#define PDL_N  ((int)(sizeof(pdl_tab) / sizeof(pdl_tab[0])))
#define PDL_XQX 0

/* SpliX keeps one PPD per model; the packaged ones live here. The default is
 * the SCX-4x21S series (4321/4521/4321NS/4521HS share one dialect). */
#define PDL_SPL_PPD_DIR     "/usr/share/martis-print/spl"
#define PDL_SPL_DEFAULT_PPD "scx4521f.ppd"

static struct {
	int  listen_fd;
	int  listen6_fd;                /* IPv6 listener, same port            */
	int  port;
	char dev[128];
	char mode[8];
	char pdl[16];                   /* index into pdl_tab */
	int  pdl_idx;
	int  color;                     /* 1 = render for a colour engine */
	int  render;                    /* 1 = gs 重渲染, 0 = 数据直通 */
	int  accept_unknown;            /* 1 = IPP passes unrecognised bytes
	                                 * straight to the printer (off by
	                                 * default, see ipp.accept_unknown) */
	int  gs_ok;                     /* 1 = Ghostscript 可执行（init 时探测） */
	char res[24];
	char paper[16];
	char enc[192];                  /* encoder binary for this type, or "" */
	char spl_ppd[256];              /* PPD carrying the SPL dialect, or "" */
	char legacy_dev[24];            /* gs device for type "legacy", e.g.
	                                 * "epson" / "cdj850"                  */
	char gs[128];
	int  threads;                   /* parallel encoders, 0 = auto */
	double margin_x;                /* mm off each side, see pj_config_t */
	double margin_y;                /* mm off the height in total        */

	/* Each queued job carries its own format: the IPP endpoint knows the
	 * MIME type up front, while the 9100 endpoint sniffs the stream.
	 *
	 * `off` is where the document starts inside `fd`. It is always 0 for a
	 * 9100 socket (streams do not seek), but the IPP endpoint spools the
	 * request body and the document begins after the IPP envelope, so the
	 * pipeline must not rewind to 0 or gs parses the envelope instead. */
	struct {
		int    fd;
		off_t  off;
		size_t len;             /* document bytes, 0 = "until EOF"    */
		char   fmt[8];
	} queue[PJ_QUEUE_MAX];
	int  q_head, q_tail, q_count;

	pid_t job_pid;
	char  job_fmt[8];
	time_t job_start;
	int   err_fd;                   /* worker -> daemon message pipe */
	int   job_workers;              /* encoders used by the running job */

	unsigned int jobs_total;
	unsigned int jobs_failed;
	char last_error[192];
	char last_fmt[8];
} pj = {
	.listen_fd = -1,
	.listen6_fd = -1,
	.job_pid   = -1,
	.err_fd    = -1,
};

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

static void set_error(const char *fmt, const char *a, const char *b)
{
	snprintf(pj.last_error, sizeof(pj.last_error), fmt,
	         a ? a : "", b ? b : "");
}

/* Same, but for a message that is already complete (and may contain '%'). */
static void set_error_raw(const char *msg)
{
	snprintf(pj.last_error, sizeof(pj.last_error), "%s", msg ? msg : "");
}

/* Keep digits/letters/'x' only so a value can be pasted into a shell
 * command line without quoting problems. */
static int token_ok(const char *s, size_t maxlen)
{
	size_t n = 0;
	if (!s || !*s) {
		return 0;
	}
	for (const char *p = s; *p; p++, n++) {
		if (n >= maxlen) {
			return 0;
		}
		if (!((*p >= '0' && *p <= '9') ||
		      (*p >= 'a' && *p <= 'z') ||
		      (*p >= 'A' && *p <= 'Z'))) {
			return 0;
		}
	}
	return 1;
}

/* "[::ffff:]1.2.3.4" -> "1.2.3.4"; keeps logs short. */
static const char *peer_str(const struct sockaddr *sa, char *buf, size_t len)
{
	if (!sa) {
		snprintf(buf, len, "?");
		return buf;
	}
	if (sa->sa_family == AF_INET6) {
		const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *)sa;
		if (IN6_IS_ADDR_V4MAPPED(&s6->sin6_addr)) {
			struct in_addr v4;
			memcpy(&v4, &s6->sin6_addr.s6_addr[12], 4);
			snprintf(buf, len, "%s", inet_ntoa(v4));
			return buf;
		}
		if (!inet_ntop(AF_INET6, &s6->sin6_addr, buf, (socklen_t)len)) {
			snprintf(buf, len, "?");
		}
		return buf;
	}
	const struct sockaddr_in *s4 = (const struct sockaddr_in *)sa;
	const char *ip = inet_ntoa(s4->sin_addr);
	snprintf(buf, len, "%s", ip ? ip : "?");
	return buf;
}

/* Listening socket for one address family. See pj_socket_listen() in the
 * header: both the 9100 service and the IPP endpoint build their listeners
 * here, so a client that reaches the box over IPv6 is served on either port
 * (or neither) instead of "whichever one someone remembered to bind". */
int pj_socket_listen(int family, int port, int backlog)
{
	int fd = socket(family, SOCK_STREAM, 0);
	if (fd < 0) {
		return -1;
	}
	int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

	if (family == AF_INET6) {
		setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof(one));
		struct sockaddr_in6 a;
		memset(&a, 0, sizeof(a));
		a.sin6_family = AF_INET6;
		a.sin6_addr = in6addr_any;
		a.sin6_port = htons((unsigned short)port);
		if (bind(fd, (struct sockaddr *)&a, sizeof(a)) != 0 ||
		    listen(fd, backlog) != 0) {
			close(fd);
			return -1;
		}
	} else {
		struct sockaddr_in a;
		memset(&a, 0, sizeof(a));
		a.sin_family = AF_INET;
		a.sin_addr.s_addr = htonl(INADDR_ANY);
		a.sin_port = htons((unsigned short)port);
		if (bind(fd, (struct sockaddr *)&a, sizeof(a)) != 0 ||
		    listen(fd, backlog) != 0) {
			close(fd);
			return -1;
		}
	}

	int fl = fcntl(fd, F_GETFL, 0);
	if (fl >= 0) {
		fcntl(fd, F_SETFL, fl | O_NONBLOCK);
	}
	/* Print jobs are forked children: without CLOEXEC they inherit this
	 * listening socket and keep the port bound after a daemon restart. */
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	return fd;
}

/* ------------------------------------------------------------------ */
/* job pipeline                                                        */
/* ------------------------------------------------------------------ */

static const char *sniff_format(const unsigned char *b, size_t n)
{
	if (n >= 4 && memcmp(b, "%PDF", 4) == 0) {
		return "pdf";
	}
	if (n >= 2 && memcmp(b, "%!", 2) == 0) {
		return "ps";
	}
	if (n >= 2 && b[0] == 0xc5 && b[1] == 0xd0) {   /* binary PS */
		return "ps";
	}
	if (n >= 2 && b[0] == 'P' && (b[1] == '4' || b[1] == '5')) {
		return "pbm";
	}
	return "raw";
}

static void lowercase(char *dst, size_t len, const char *src)
{
	size_t i = 0;
	for (; src[i] && i + 1 < len; i++) {
		dst[i] = (src[i] >= 'A' && src[i] <= 'Z') ? (char)(src[i] + 32) : src[i];
	}
	dst[i] = '\0';
}

/* Host-based targets need a raster + encoder stage; the standard languages do
 * not. One predicate so the conversion decision, the "is the tool installed"
 * check and the command builder can never disagree. */
static int is_hostbased(void)
{
	return pdl_tab[pj.pdl_idx].encoder != NULL;
}

/* Legacy devices: gs device name, raster grid, colour, plus a human label the
 * LuCI dropdown reuses. One file for both sides, so the menu cannot offer
 * something the renderer will refuse. Columns, tab separated:
 *     device <TAB> x-dpi <TAB> y-dpi <TAB> colour(0|1) <TAB> label
 * '#' starts a comment. The grid matters more than it looks: a dot-matrix
 * driver emits a fixed interlace pattern, so rendering the page at any other
 * resolution yields skewed or truncated output, not merely soft output. */
#define LEGACY_TSV  "/usr/share/martis-print/legacy/devices.tsv"
#define LEGACY_MAX  48

struct legacy_dev {
	char name[24];
	int  rx, ry, color;
};

static struct legacy_dev legacy_tab[LEGACY_MAX];
static int legacy_n = -1;               /* -1 = not loaded yet */

static void legacy_load(void)
{
	FILE *f;
	char line[320];

	legacy_n = 0;
	f = fopen(LEGACY_TSV, "r");
	if (!f) {
		/* No table, no legacy devices. The type stays selectable but every
		 * job is refused by the encoder check rather than sent to a
		 * "legacy" device gs has never heard of. */
		return;
	}
	while (legacy_n < LEGACY_MAX && fgets(line, sizeof(line), f)) {
		struct legacy_dev *d = &legacy_tab[legacy_n];
		char *p = line, *tab;

		while (*p == ' ' || *p == '\t') {
			p++;
		}
		if (*p == '#' || *p == '\n' || *p == '\0') {
			continue;
		}
		tab = strchr(p, '\t');
		if (!tab) {
			continue;
		}
		*tab = '\0';
		snprintf(d->name, sizeof(d->name), "%s", p);

		p = tab + 1;
		d->rx = atoi(p);
		tab = strchr(p, '\t');
		if (!tab) {
			continue;
		}
		p = tab + 1;
		d->ry = atoi(p);
		tab = strchr(p, '\t');
		if (!tab) {
			continue;
		}
		p = tab + 1;
		d->color = atoi(p);

		/* Rows without a grid are unusable: forcing the grid is the whole
		 * point of the table, so skip rather than guess. */
		if (d->name[0] && d->rx > 0 && d->ry > 0) {
			legacy_n++;
		}
	}
	fclose(f);
}

static const struct legacy_dev *legacy_find(const char *name)
{
	if (legacy_n < 0) {
		legacy_load();
	}
	for (int i = 0; i < legacy_n; i++) {
		if (strcmp(legacy_tab[i].name, name) == 0) {
			return &legacy_tab[i];
		}
	}
	return NULL;
}

/* Is this device compiled into the gs we shipped? printserver-gs installs the
 * list it was built with, which lets us refuse a job with a real explanation
 * instead of letting Ghostscript print "Unknown device". When the list is
 * absent (gs installed by an older package) we cannot tell, so we say yes and
 * let gs speak for itself. */
static int gs_has_device(const char *dev)
{
	FILE *f = fopen("/usr/share/martis-print/gs-devices.txt", "r");
	char line[64];
	int found = 0, any = 0;

	if (!f) {
		return 1;
	}
	while (fgets(line, sizeof(line), f)) {
		char *nl = strchr(line, '\n');
		if (nl) {
			*nl = '\0';
		}
		if (!line[0]) {
			continue;
		}
		any = 1;
		if (strcmp(line, dev) == 0) {
			found = 1;
			break;
		}
	}
	fclose(f);
	return any ? found : 1;
}

/* 1 when the current type can actually describe colour to the engine. */
static int type_can_color(void)
{
	if (pdl_tab[pj.pdl_idx].dev_mono == NULL) {
		const struct legacy_dev *d = legacy_find(pj.legacy_dev);
		return d && d->color;
	}
	return pdl_tab[pj.pdl_idx].dev_color != NULL;
}

/* Ghostscript device to render with for the current job. */
static const char *eff_device(void)
{
	/* "legacy" carries the device name in the configuration, not in the
	 * table: one type covers a couple of dozen unrelated engines whose only
	 * common trait is that gs drives them directly. */
	if (pdl_tab[pj.pdl_idx].dev_mono == NULL) {
		return pj.legacy_dev;
	}
	const char *c = pdl_tab[pj.pdl_idx].dev_color;
	return (pj.color && c) ? c : pdl_tab[pj.pdl_idx].dev_mono;
}

/* Physical page size in points, as Ghostscript's own MediaSize table has it.
 * Needed because bitcmyk (the colour raster device) writes raw CMYK planes
 * with no header at all: the encoder can only learn the geometry from -g.
 * Values verified against gs 10.05.1 by rendering each paper at 300/600/1200
 * dpi and reading the P4 header of a parallel pbmraw run. */
static const struct {
	const char *name;
	int         w_pt;
	int         h_pt;
} paper_tab[] = {
	{ "a3",        842, 1191 },
	{ "a4",        595,  842 },
	{ "a5",        420,  595 },
	{ "a6",        297,  420 },
	{ "b4",        709, 1002 },
	{ "b5",        499,  709 },
	{ "executive", 522,  756 },
	{ "legal",     612, 1008 },
	{ "letter",    612,  792 },
	{ "ledger",   1224,  792 },
	{ "tabloid",   792, 1224 },
	{ NULL,          0,    0 }
};

/* Sheet geometry in points, already shrunk to the printable area.
 * Ghostscript's own -sPAPERSIZE table uses the integer sizes below, so the
 * values here must come from the same table (not from 595.276) or the raster
 * width changes by two pixels at 600 dpi. */
static void printable_points(double *w_pt, double *h_pt)
{
	char paper_lc[16];
	lowercase(paper_lc, sizeof(paper_lc), pj.paper);

	double w = 0, h = 0;
	for (int i = 0; paper_tab[i].name; i++) {
		if (!strcmp(paper_tab[i].name, paper_lc)) {
			w = paper_tab[i].w_pt;
			h = paper_tab[i].h_pt;
			break;
		}
	}
	/* Unknown paper: fall back to A4 so the job still produces something
	 * printable rather than failing on a name the table has not met. */
	if (w <= 0) {
		w = 595;
		h = 842;
	}

	w -= 2.0 * pj.margin_x * 72.0 / 25.4;
	h -= 2.0 * pj.margin_y * 72.0 / 25.4;
	/* Never let a silly margin collapse the page. */
	if (w < 72) w = 72;
	if (h < 72) h = 72;

	*w_pt = w;
	*h_pt = h;
}

/* "-dDEVICEWIDTHPOINTS=.. -dDEVICEHEIGHTPOINTS=.." for the gs command line,
 * empty when the whole sheet is printable (keeps the old byte-for-byte
 * behaviour, which matters for printers that really do print edge to edge).
 * These have to travel with -sPAPERSIZE, not instead of it: -sPAPERSIZE names
 * the sheet the tray holds, the DEVICE* pair says how much of it we can
 * actually reach. */
/* Printable-area width/height as decimal point strings, empty when the whole
 * sheet is printable. Split out of device_args() because the parallel
 * pipeline builds its gs command line as an argv array (it cannot skip an
 * optional argument the way a printf format can). */
static void device_dims(char *wb, size_t wl, char *hb, size_t hl)
{
	wb[0] = '\0';
	hb[0] = '\0';
	if (pj.margin_x <= 0 && pj.margin_y <= 0) {
		return;
	}
	double w = 0, h = 0;
	printable_points(&w, &h);
	snprintf(wb, wl, "%.4f", w);
	snprintf(hb, hl, "%.4f", h);
}

static void device_args(char *out, size_t len)
{
	char wb[24] = "", hb[24] = "";
	device_dims(wb, sizeof(wb), hb, sizeof(hb));
	if (!wb[0]) {
		out[0] = '\0';
		return;
	}
	snprintf(out, len, "-dDEVICEWIDTHPOINTS=%s -dDEVICEHEIGHTPOINTS=%s ",
	         wb, hb);
}

/* Raster geometry for the current paper and resolution.
 * Ghostscript computes pixels as round(points * dpi / 72); the +0.5 before the
 * truncation is that rounding, and getting it wrong by one pixel makes every
 * row shift. Returns 0 on success, -1 if the paper is unknown (A4 is assumed,
 * so the caller can still print, but says so). */
static int page_pixels(int *w, int *h)
{
	char paper_lc[16];
	lowercase(paper_lc, sizeof(paper_lc), pj.paper);

	int known = 0;
	for (int i = 0; paper_tab[i].name; i++) {
		if (!strcmp(paper_tab[i].name, paper_lc)) {
			known = 1;
			break;
		}
	}

	char *end = NULL;
	int dx = (int)strtol(pj.res, &end, 10);
	int dy = (end && (*end == 'x' || *end == 'X'))
	         ? (int)strtol(end + 1, NULL, 10) : dx;
	if (dx <= 0) {
		dx = dy > 0 ? dy : 600;
	}
	if (dy <= 0) {
		dy = dx;
	}

	double w_pt = 0, h_pt = 0;
	printable_points(&w_pt, &h_pt);
	*w = (int)(w_pt * dx / 72.0 + 0.5);
	*h = (int)(h_pt * dy / 72.0 + 0.5);
	return known ? 0 : -1;
}

/* Does this job have to be converted before it reaches the printer?
 *   render off -> never  (every byte goes straight to the device)
 *   mode raw   -> never
 *   mode xqx   -> always
 *   mode auto  -> unless the stream is already what this printer speaks
 * Keeping the decision in one place guarantees the "can this job even run"
 * checks in start_job() agree with the command built below. */
static int convert_for(const char *fmt)
{
	if (strcmp(pj.mode, "raw") == 0) {
		return 0;
	}
	if (strcmp(pj.mode, "xqx") == 0) {
		return 1;
	}
	if (strcmp(fmt, "raw") == 0) {
		/* Printer-native stream: hand it over untouched. */
		return 0;
	}
	if (strcmp(fmt, "pbm") == 0) {
		/* A bare bitmap only means something to a raster encoder; a
		 * PCL/PostScript printer cannot use PBM at all.
		 *
		 * Deliberately above the print.render test: this path never runs
		 * Ghostscript. PWG Raster arrives already rasterised by the
		 * client, so `render=0` (or a device with no gs installed at
		 * all) has nothing to do with whether the encoder stage can
		 * handle it. Gating it there used to send the decoded bitmap
		 * into `exec cat`, i.e. a page of garbage to the printer. */
		return is_hostbased();
	}
	if (!pj.render) {
		return 0;
	}
	/* A PostScript printer takes PostScript as it is: re-rendering it would
	 * cost CPU and lose fidelity for nothing. */
	if (strcmp(fmt, "ps") == 0 && strcmp(pj.pdl, "ps") == 0) {
		return 0;
	}
	return 1;
}

/* DMPAPER code for foo2xqx's -p (xqx.h / DEVMODE paper ids; foo2xqx only
 * knows these values). Without -p the QXQ page header says DMPAPER_LETTER
 * (1) on every sheet, so an A4 raster still arrives on the wire declared as
 * Letter. The other foo2 encoders have their own paper-code tables and are
 * not given this option. */
static int xqx_paper_code(const char *paper)
{
	static const struct { const char *name; int code; } t[] = {
		{ "letter",    1 },   /* DMPAPER_LETTER  */
		{ "ledger",    4 },   /* DMPAPER_LEDGER  (17 x 11 in) */
		{ "tabloid",   3 },   /* DMPAPER_TABLOID (11 x 17 in) */
		{ "legal",     5 },   /* DMPAPER_LEGAL   */
		{ "executive", 7 },   /* DMPAPER_EXECUTIVE */
		{ "a3",        8 },   /* DMPAPER_A3      */
		{ "a4",        9 },   /* DMPAPER_A4      */
		{ "a5",       11 },   /* DMPAPER_A5      */
		{ "b4",       12 },   /* DMPAPER_B4      */
		{ "b5",       13 },   /* DMPAPER_B5      */
	};
	for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
		if (strcasecmp(paper, t[i].name) == 0) {
			return t[i].code;
		}
	}
	return 9;                       /* A4, same fallback as page_pixels() */
}

/* pbm2raster always ships next to rastertoqpdl, so derive its path from the
 * encoder instead of hard-coding /usr/bin: the test harness overrides -x and
 * keeps both binaries in one scratch directory. */
static void spl_bridge_path(char *out, size_t len)
{
	const char *slash = strrchr(pj.enc, '/');

	if (slash && (size_t)(slash - pj.enc) + 12 < len)
		snprintf(out, len, "%.*s/pbm2raster", (int)(slash - pj.enc), pj.enc);
	else
		snprintf(out, len, "/usr/bin/pbm2raster");
}

/* Build the /bin/sh command line for one job.
 *
 * Every Ghostscript invocation below carries -dFIXEDMEDIA -dFitPage, and the
 * pair is deliberate:
 *
 *   -dFIXEDMEDIA  pins the sheet to the configured paper, so the raster is
 *                 always exactly page_pixels() wide/tall. Without it a
 *                 landscape page would make the encoder produce a sheet the
 *                 physical tray does not have.
 *   -dFitPage     scales the *page* into that sheet and rotates it when that
 *                 fits better. Without it the page is drawn 1:1 from the
 *                 origin and clipped: a phone sending a landscape A4 page
 *                 (842x595) onto an A4 portrait sheet kept only its left
 *                 595pt -- "the left half, upright" -- and any page bigger
 *                 than the sheet (A3, an oversized PDF export) came out
 *                 larger than the same job printed from a desktop driver,
 *                 with its right/bottom edge missing.
 *
 * It has to be -dFitPage, not -dPDFFitPage: the latter exists only in the PDF
 * interpreter, so a phone or driver that uploads PostScript stayed clipped
 * (measured: -dPDFFitPage changed nothing for PS input, -dFitPage did).
 * When the page already matches the sheet it is a no-op -- an A4 portrait PDF
 * renders byte-identical with and without the flag on gs 10.05.1, so 1:1
 * desktop jobs keep their exact pixels.
 */
static void build_command(char *out, size_t len, const char *fmt)
{
	char paper_lc[16];
	/* "printf '<preamble>' && " — emitted by the same shell that runs gs,
	 * both writing to the device, so the bytes reach the printer in order. */
	char pre[96] = "";
	/* "-dDEVICEWIDTHPOINTS=.. " or "" — see device_args(). */
	char dev[96] = "";
	lowercase(paper_lc, sizeof(paper_lc), pj.paper);

	if (!convert_for(fmt)) {
		snprintf(out, len, "exec cat");
		return;
	}

	device_args(dev, sizeof(dev));

	const char *device = eff_device();
	const char *preamble = pdl_tab[pj.pdl_idx].preamble;
	if (preamble) {
		snprintf(pre, sizeof(pre), "printf '%s' && ", preamble);
	}

	if (is_hostbased()) {
		const char *args = pdl_tab[pj.pdl_idx].args;

		/* SPL is the odd one out: its encoder is a CUPS filter, so the
		 * bitmap has to be re-wrapped as a CUPS raster on the way in.
		 * pbm2raster reads -r and the compression algorithm from the same
		 * PPD the encoder gets, so the two stages cannot disagree.
		 * rastertoqpdl's arguments are "job-id user title copies options";
		 * we always print one copy (the job queue owns copies). */
		if (strcmp(pj.pdl, "spl") == 0) {
			char bridge[192];
			spl_bridge_path(bridge, sizeof(bridge));
			if (strcmp(fmt, "pbm") == 0) {
				snprintf(out, len,
				         "%s -r%s -p %s | "
				         "PPD=%s %s 1 martis-print martis-print 1 \"\"",
				         bridge, pj.res, pj.spl_ppd,
				         pj.spl_ppd, pj.enc);
				return;
			}
			snprintf(out, len,
			         "TMPDIR=/tmp %s -q -dBATCH -dNOPAUSE "
			         "-sDEVICE=pbmraw -r%s -sPAPERSIZE=%s "
			         "-dFIXEDMEDIA %s-dFitPage "
			         "-sOutputFile=- - | %s -r%s -p %s | "
			         "PPD=%s %s 1 martis-print martis-print 1 \"\"",
			         pj.gs, pj.res, paper_lc, dev, bridge, pj.res, pj.spl_ppd,
			         pj.spl_ppd, pj.enc);
			return;
		}

		if (!args) {
			args = "";
		}
		/* The brlaser encoder needs the paper name: its PJL header carries
		 * @PJL SET PAPER, and Ghostscript has already rendered the page at
		 * that size, so the two must agree or the raster is laid out for a
		 * different sheet than the printer thinks it is loading. The other
		 * encoders either do not care (foo2 takes the geometry from the P4
		 * header) or get it from the PPD (spl), so this stays scoped.
		 * `env` rather than a bare assignment prefix keeps `exec` semantics
		 * -- the watchdog kills a process group, and a wrapper shell would
		 * sit between us and the encoder. */
		char launcher[192];
		if (strcmp(pj.pdl, "brlaser") == 0) {
			snprintf(launcher, sizeof(launcher),
			         "exec env PJ_PAPER=%s", paper_lc);
		} else {
			snprintf(launcher, sizeof(launcher), "exec");
		}

		/* bitcmyk writes raw CMYK planes with no header, so the encoder
		 * has to be told the geometry AND that the input is CMYK: every
		 * foo2 tool autodetects a P4 header but cannot autodetect a
		 * headless stream, and without -c it rejects the job with
		 * "Not a pbm file!" after writing a few hundred bytes of header.
		 * (Measured: the whole colour path silently produced header-only
		 * jobs before -c was added.) */
		char opt[48] = "";
		/* xqx-only: -p <DMPAPER> so the page header names the sheet that is
		 * actually in the tray (see xqx_paper_code). */
		char pap[16] = "";
		if (strcmp(pj.pdl, "xqx") == 0) {
			snprintf(pap, sizeof(pap), " -p%d", xqx_paper_code(pj.paper));
		}
		/* Only for a Ghostscript render: bitcmyk writes raw CMYK planes
		 * with no header, so the encoder has to be told the geometry AND
		 * that the input is CMYK.
		 *
		 * A `pbm` job is NOT that. It arrives as 1bpp monochrome (a PWG
		 * Raster page decoded by pwg.c, or a bitmap a client sent
		 * directly) whatever print.color says, and passing -c makes the
		 * foo2 tools look for four planes in a single-plane stream:
		 * measured rc=1, 364 bytes of header, "Premature EOF(pksm) on
		 * page 1 hdr, plane 1". So a colour printer gets a monochrome
		 * page here, which every colour engine accepts. */
		if (pj.color && strcmp(fmt, "pbm") != 0) {
			int w = 0, h = 0;
			page_pixels(&w, &h);
			snprintf(opt, sizeof(opt), " -c -g%dx%d", w, h);
		}
		/* NOTE: the foo2 tools' -g only accepts a WxH geometry in dots,
		 * not a paper name ("Illegal format 'A4' for -g"). Without -g the
		 * PBM reader takes the page size from the P4 header, which is why
		 * the monochrome path needs no geometry at all. */
		if (strcmp(fmt, "pbm") == 0) {
			snprintf(out, len, "%s %s %s%s -r%s%s",
			         launcher, pj.enc, args, opt, pj.res, pap);
			return;
		}
		/* ps / pdf: render at the printer resolution, then encode.
		 * TMPDIR is pinned to /tmp (tmpfs): Ghostscript must never spill
		 * its temporary files onto the small flash partition. */
		snprintf(out, len,
		         "TMPDIR=/tmp %s -q -dBATCH -dNOPAUSE -sDEVICE=%s "
		         "-r%s -sPAPERSIZE=%s -dFIXEDMEDIA %s-dFitPage "
		         "-sOutputFile=- - | "
		         "%s %s %s%s -r%s%s",
		         pj.gs, device, pj.res, paper_lc, dev,
		         launcher, pj.enc, args, opt, pj.res, pap);
		return;
	}

	/* PCL5 / PCL XL / PostScript: Ghostscript writes the printer language
	 * itself, so there is no encoder stage after it. */
	if (strcmp(pj.pdl, "ps") == 0) {
		/* ps2write is vector output: a raster resolution is meaningless
		 * and would only add noise to the page description. */
		snprintf(out, len,
		         "export TMPDIR=/tmp; %s%s -q -dBATCH -dNOPAUSE "
		         "-sDEVICE=%s -sPAPERSIZE=%s -dFIXEDMEDIA %s-dFitPage "
		         "-sOutputFile=- -",
		         pre, pj.gs, device, paper_lc, dev);
		return;
	}
	snprintf(out, len,
	         "export TMPDIR=/tmp; %s%s -q -dBATCH -dNOPAUSE -sDEVICE=%s "
	         "-r%s -sPAPERSIZE=%s -dFIXEDMEDIA %s-dFitPage -sOutputFile=- -",
	         pre, pj.gs, device, pj.res, paper_lc, dev);
}

/* ------------------------------------------------------------------ */
/* JPEG input                                                          */
/* ------------------------------------------------------------------ */
/* A phone's "print this photo" arrives as image/jpeg (PDF is what the
 * document cases produce, which is why PDF always worked and albums did not).
 * Ghostscript has no JPEG *page description*: hand it the bytes and the
 * interpreter chews the entropy-coded data as PostScript. Measured on
 * 10.05.1: usually "/undefined in <binary>" with nothing printed, and with
 * the wrong bit pattern it can block inside an unterminated string literal
 * until the job watchdog fires -- exactly the "job accepted, no paper,
 * spinner never ends" the user saw.
 *
 * So the document is turned into a one-page PDF that carries the JPEG as a
 * /DCTDecode image XObject -- the same thing the PDF files that already
 * print do internally. The wrapper is generated in C (all numbers are known
 * up front) and written with `printf`/`head` in front of the gs stage, so
 * the JPEG itself is never copied and never leaves its spool file:
 *   { printf '<head>'; head -c <len>; printf '<tail>'; } | gs ... | encoder
 *
 * A PostScript wrapper was tried first and does NOT work on this build:
 *   - `image` ignores ImageMatrix scaling (a 100-unit matrix still draws a
 *     1-unit square; only the CTM is honoured),
 *   - `3 colorimage` comes out with the components permuted (dark, blank
 *     page) and `true 3 colorimage` dies with /stackunderflow,
 *   - `currentfile /DCTDecode filter` is not binary-token safe: a JPEG whose
 *     entropy data contains 0x7B makes the parser see a procedure.
 * The PDF route has none of those problems because gs decodes DCTDecode
 * stream data, exactly as it does for a photo embedded in a PDF. */
struct jpeg_info {
	int w, h;      /* sample grid */
	int comps;     /* 1 grey, 3 YCbCr/RGB, 4 CMYK */
	int orient;    /* EXIF Orientation 1..8, 0 = absent */
	int adobe;     /* APP14 present: CMYK samples are stored inverted */
};

static int jread(int fd, off_t off, void *buf, size_t n)
{
	ssize_t r = pread(fd, buf, n, off);
	return r == (ssize_t)n ? 0 : -1;
}

static unsigned int be16(const unsigned char *p)
{
	return ((unsigned int)p[0] << 8) | p[1];
}

static unsigned int ti16(const unsigned char *p, int le)
{
	return le ? (((unsigned int)p[1] << 8) | p[0])
	          : (((unsigned int)p[0] << 8) | p[1]);
}

static unsigned long ti32(const unsigned char *p, int le)
{
	return le ? ((unsigned long)p[3] << 24 | (unsigned long)p[2] << 16 |
	             (unsigned long)p[1] << 8 | p[0])
	          : ((unsigned long)p[0] << 24 | (unsigned long)p[1] << 16 |
	             (unsigned long)p[2] << 8 | p[3]);
}

/* EXIF Orientation out of an APP1 payload. Phones store the sensor frame and
 * a tag saying how to turn it, so without this every portrait photo would
 * print on its side. 0 = absent or unparsable (treated as 1). */
static int exif_orient(const unsigned char *p, int len)
{
	if (len < 14 || memcmp(p, "Exif\0\0", 6) != 0) {
		return 0;
	}
	const unsigned char *t = p + 6;
	int le;
	if (t[0] == 'I' && t[1] == 'I') {
		le = 1;
	} else if (t[0] == 'M' && t[1] == 'M') {
		le = 0;
	} else {
		return 0;
	}
	if (ti16(t + 2, le) != 42) {
		return 0;
	}
	unsigned long ifd = ti32(t + 4, le);
	if (ifd < 8 || ifd + 2 > (unsigned long)(len - 6)) {
		return 0;
	}
	unsigned int n = ti16(t + ifd, le);
	if (n > 512) {
		n = 512;                        /* corrupt count: stay in bounds */
	}
	for (unsigned int i = 0; i < n; i++) {
		unsigned long e = ifd + 2 + (unsigned long)i * 12;
		if (e + 12 > (unsigned long)(len - 6)) {
			break;
		}
		if (ti16(t + e, le) != 0x0112) {
			continue;
		}
		int v = (int)ti16(t + e + 8, le);
		return (v >= 1 && v <= 8) ? v : 0;
	}
	return 0;
}

/* Walk the marker chain up to the first SOF. Everything is read with pread at
 * explicit offsets: the fd also feeds the pipeline later, so its own position
 * must not move, and the IPP body may be megabytes. */
static int jpeg_probe(int fd, off_t off, struct jpeg_info *ji,
                      char *err, size_t errlen)
{
	unsigned char m[4];

	memset(ji, 0, sizeof(*ji));
	if (jread(fd, off, m, 2) != 0 || m[0] != 0xff || m[1] != 0xd8) {
		snprintf(err, errlen, "missing SOI marker");
		return -1;
	}

	off_t p = off + 2;
	for (int guard = 0; guard < 1024; guard++) {
		if (jread(fd, p, m, 4) != 0) {
			snprintf(err, errlen, "truncated before frame header");
			return -1;
		}
		if (m[0] != 0xff) {
			snprintf(err, errlen, "bad marker at +%ld", (long)(p - off));
			return -1;
		}
		unsigned int code = m[1];
		if (code == 0xd8 || code == 0x01 || (code >= 0xd0 && code <= 0xd7)) {
			p += 2;                 /* standalone markers */
			continue;
		}
		if (code == 0xd9 || code == 0xda) {
			snprintf(err, errlen, "no frame header");
			return -1;
		}
		int seglen = (int)be16(m + 2);
		if (seglen < 2) {
			snprintf(err, errlen, "bad segment length");
			return -1;
		}
		if (code == 0xe1) {             /* APP1: EXIF */
			unsigned char buf[4096];
			int want = seglen - 2;
			if (want > (int)sizeof(buf)) {
				want = (int)sizeof(buf);
			}
			if (jread(fd, p + 4, buf, (size_t)want) == 0) {
				int o = exif_orient(buf, want);
				if (o) {
					ji->orient = o;
				}
			}
		} else if (code == 0xee) {      /* APP14: Adobe */
			/* An Adobe CMYK JPEG stores ink as 0..255 inverted (0 = full
			 * ink), which is why such a file has to be declared with
			 * /Decode [1 0 1 0 1 0 1 0]. Measured: without it the page
			 * comes out as a photographic negative. */
			unsigned char ah[12];
			if (jread(fd, p + 4, ah, sizeof(ah)) == 0 &&
			    memcmp(ah, "Adobe", 5) == 0) {
				ji->adobe = 1;
			}
		} else if (code >= 0xc0 && code <= 0xcf && code != 0xc4 &&
		           code != 0xc8 && code != 0xcc) {
			unsigned char sof[6];
			if (jread(fd, p + 4, sof, sizeof(sof)) != 0) {
				snprintf(err, errlen, "truncated frame header");
				return -1;
			}
			ji->h = (int)be16(sof + 1);
			ji->w = (int)be16(sof + 3);
			ji->comps = sof[5];
			if (ji->w <= 0 || ji->h <= 0 || ji->comps <= 0) {
				snprintf(err, errlen, "bad frame %dx%dx%d",
				         ji->w, ji->h, ji->comps);
				return -1;
			}
			if (ji->comps != 1 && ji->comps != 3 && ji->comps != 4) {
				snprintf(err, errlen, "%d colour components", ji->comps);
				return -1;
			}
			return 0;
		}
		p += 2 + seglen;
	}
	snprintf(err, errlen, "no frame header in first 1024 segments");
	return -1;
}

/* Build the two text halves of a one-page PDF around one JPEG.
 *
 * Object layout (the same one that was verified on the printer):
 *   1 catalog, 2 pages, 3 page (MediaBox = printable area), 4 content
 *   stream, 5 the image XObject whose stream data IS the JPEG.
 * The JPEG is not touched: it is streamed from the spool file between the
 * two halves, and /Length is the number of bytes we are about to send.
 *
 * Returns 0 on success, -1 if a buffer would have been truncated (never
 * emit a half-written PDF -- gs would either choke or, worse, print a
 * plausible-looking blank page).
 *
 * offsets: obj[1..5] are byte offsets from the start of the file, which is
 * what the xref table has to contain, and startxref is the offset of the
 * `xref` keyword itself -- so the tail depends on the JPEG length. */
static int jpeg_pdf_parts(const struct jpeg_info *ji, size_t jlen,
                          char *head, size_t hcap, size_t *hlen,
                          char *tail, size_t tcap, size_t *tlen)
{
	double pw, ph;
	printable_points(&pw, &ph);

	/* EXIF 5..8 swap the axes. */
	int swap = (ji->orient >= 5 && ji->orient <= 8);
	double dw = swap ? (double)ji->h : (double)ji->w;
	double dh = swap ? (double)ji->w : (double)ji->h;

	double s = pw / dw;
	if (ph / dh < s) {
		s = ph / dh;
	}
	double bw = s * dw, bh = s * dh;

	/* Orientation as a sign pattern on a bw x bh box; the CTM below does
	 * the turning, the image keeps the top-down matrix PDF uses. Because the
	 * page y axis points up while image rows run down, EXIF 5 and 7 come out
	 * as the mirror image of the obvious matrix -- verified one by one on the
	 * printer against Pillow's exif_transpose(), not derived on paper. */
	static const double orient[9][4] = {
		{ 0, 0, 0, 0 },                 /* 0: unused           */
		{ 1, 0, 0, 1 },                 /* 1: as stored        */
		{ -1, 0, 0, 1 },                /* 2: mirror horizontal */
		{ -1, 0, 0, -1 },               /* 3: rotate 180       */
		{ 1, 0, 0, -1 },                /* 4: mirror vertical  */
		{ 0, -1, -1, 0 },               /* 5: transpose        */
		{ 0, -1, 1, 0 },                /* 6: rotate 90 cw     */
		{ 0, 1, 1, 0 },                 /* 7: transverse       */
		{ 0, 1, -1, 0 },                /* 8: rotate 270 cw    */
	};
	int o = (ji->orient >= 1 && ji->orient <= 8) ? ji->orient : 1;
	double a = orient[o][0] * bw, b = orient[o][1] * bh;
	double c = orient[o][2] * bw, d = orient[o][3] * bh;

	/* Centre the transformed unit square: its bounding box is not always
	 * anchored at the origin (mirrored/rotated cases go negative). */
	double xs[4] = { 0, a, c, a + c };
	double ys[4] = { 0, b, d, b + d };
	double x0 = 0, y0 = 0;
	for (int i = 1; i < 4; i++) {
		if (xs[i] < x0) {
			x0 = xs[i];
		}
		if (ys[i] < y0) {
			y0 = ys[i];
		}
	}
	double e = (pw - bw) / 2.0 - x0;
	double f = (ph - bh) / 2.0 - y0;

	char cont[192];
	int clen = snprintf(cont, sizeof(cont),
	                    "q %.4f %.4f %.4f %.4f %.4f %.4f cm /Im0 Do Q\n",
	                    a, b, c, d, e, f);
	if (clen < 0 || clen >= (int)sizeof(cont)) {
		return -1;
	}

	const char *cs = ji->comps == 1 ? "/DeviceGray"
	                 : ji->comps == 4 ? "/DeviceCMYK" : "/DeviceRGB";
	/* Adobe CMYK JPEGs carry inverted samples (see jpeg_probe). */
	const char *dec = (ji->comps == 4 && ji->adobe)
	                  ? " /Decode [1 0 1 0 1 0 1 0]" : "";

	size_t obj[6] = { 0 };
	size_t p = 0;
	int n;

	/* Plain ASCII on purpose: this text ends up inside a shell
	 * single-quoted string, so no byte may collide with the quoting and a
	 * binary-comment line would only add risk. Readers do not need it. */
	n = snprintf(head, hcap, "%%PDF-1.4\n%% Martis Print\n");
	if (n < 0 || (size_t)n >= hcap - p) {
		return -1;
	}
	p += (size_t)n;

	obj[1] = p;
	n = snprintf(head + p, hcap - p,
	             "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
	if (n < 0 || (size_t)n >= hcap - p) {
		return -1;
	}
	p += (size_t)n;

	obj[2] = p;
	n = snprintf(head + p, hcap - p,
	             "2 0 obj\n<< /Type /Pages /Kids [3 0 R] /Count 1 >>\n"
	             "endobj\n");
	if (n < 0 || (size_t)n >= hcap - p) {
		return -1;
	}
	p += (size_t)n;

	obj[3] = p;
	n = snprintf(head + p, hcap - p,
	             "3 0 obj\n<< /Type /Page /Parent 2 0 R "
	             "/MediaBox [0 0 %.4f %.4f] "
	             "/Resources << /XObject << /Im0 5 0 R >> >> "
	             "/Contents 4 0 R >>\nendobj\n", pw, ph);
	if (n < 0 || (size_t)n >= hcap - p) {
		return -1;
	}
	p += (size_t)n;

	obj[4] = p;
	n = snprintf(head + p, hcap - p,
	             "4 0 obj\n<< /Length %d >>\nstream\n", clen);
	if (n < 0 || (size_t)n >= hcap - p) {
		return -1;
	}
	p += (size_t)n;
	n = snprintf(head + p, hcap - p, "%s", cont);
	if (n < 0 || (size_t)n >= hcap - p) {
		return -1;
	}
	p += (size_t)n;
	n = snprintf(head + p, hcap - p, "endstream\nendobj\n");
	if (n < 0 || (size_t)n >= hcap - p) {
		return -1;
	}
	p += (size_t)n;

	obj[5] = p;
	n = snprintf(head + p, hcap - p,
	             "5 0 obj\n<< /Type /XObject /Subtype /Image "
	             "/Width %d /Height %d /ColorSpace %s%s "
	             "/BitsPerComponent 8 /Filter /DCTDecode /Length %lu >>\n"
	             "stream\n",
	             ji->w, ji->h, cs, dec, (unsigned long)jlen);
	if (n < 0 || (size_t)n >= hcap - p) {
		return -1;
	}
	p += (size_t)n;
	*hlen = p;

	/* The JPEG bytes follow the head verbatim, then the tail starts on a
	 * fresh line (harmless: it is past /Length bytes of stream data). */
	size_t xref = p + jlen + sizeof("\nendstream\nendobj\n") - 1;

	size_t q = 0;
	n = snprintf(tail, tcap, "\nendstream\nendobj\n"
	             "xref\n0 6\n0000000000 65535 f \n");
	if (n < 0 || (size_t)n >= tcap - q) {
		return -1;
	}
	q += (size_t)n;
	for (int i = 1; i <= 5; i++) {
		n = snprintf(tail + q, tcap - q, "%010lu 00000 n \n",
		             (unsigned long)obj[i]);
		if (n < 0 || (size_t)n >= tcap - q) {
			return -1;
		}
		q += (size_t)n;
	}
	n = snprintf(tail + q, tcap - q,
	             "trailer\n<< /Size 6 /Root 1 0 R >>\n"
	             "startxref\n%lu\n%%%%EOF\n", (unsigned long)xref);
	if (n < 0 || (size_t)n >= tcap - q) {
		return -1;
	}
	q += (size_t)n;
	*tlen = q;
	return 0;
}

/* Does this job go through the page-parallel pipeline instead of the classic
 * single-process "gs | foo2xqx" shell pipeline?
 *
 * Only the XQX target benefits: the expensive stage there is the page
 * encoder, and pages are independent. For PCL/PCL XL/PostScript the second
 * stage does not exist - Ghostscript alone produces the output stream, and
 * splitting it would mean running one gs per page range whose startup cost
 * (~1 s) is larger than a page. PBM input already is printer-independent
 * raster and raw streams are not rendered at all. */
static int want_parallel(const char *fmt)
{
	if (pj.pdl_idx != PDL_XQX) {
		return 0;
	}
	/* The parallel pipeline is written against the monochrome raster
	 * (pbmraw + -F/-K slicing). A colour XQX job must go through the
	 * sequential bitcmyk path, otherwise the colour request is silently
	 * dropped and the user gets a grey page. */
	if (pj.color) {
		return 0;
	}
	if (!pj.render) {
		return 0;
	}
	if (strcmp(pj.mode, "raw") == 0) {
		return 0;
	}
	if (strcmp(fmt, "pdf") != 0 && strcmp(fmt, "ps") != 0) {
		return 0;
	}
	return pj.job_workers >= 2;
}

static void start_job(void)
{
	int cfd = pj.queue[pj.q_head].fd;
	off_t src_off = pj.queue[pj.q_head].off;
	size_t src_len = pj.queue[pj.q_head].len;
	char qfmt[8];
	snprintf(qfmt, sizeof(qfmt), "%s", pj.queue[pj.q_head].fmt);
	pj.q_head = (pj.q_head + 1) % PJ_QUEUE_MAX;
	pj.q_count--;

	char cmd[PJ_LINE_MAX];
	const char *fmt = qfmt[0] ? qfmt : "raw";
	/* Publish the format of the running job for status.json. */
	snprintf(pj.job_fmt, sizeof(pj.job_fmt), "%s", fmt);

	int convert = convert_for(fmt);

	/* A raster job on a colour engine is encoded monochrome -- the data is
	 * already 1bpp when it gets here (see the -c note in build_command).
	 * Worth saying once rather than leaving the operator wondering where
	 * the colour went. */
	{
		static int warned;
		if (!warned && pj.color && strcmp(fmt, "pbm") == 0) {
			warned = 1;
			syslog(LOG_NOTICE, "raster jobs on this colour engine are "
			       "encoded monochrome (PWG Raster and PBM carry 1bpp)");
		}
	}

	/* JPEG only: the PDF wrapper this job must be fed through. Filled in
	 * below, used to bracket the command built by build_command(). */
	char jhead[PJ_JPEG_HEAD] = "";
	char jtail[PJ_JPEG_TAIL] = "";
	size_t jhead_len = 0, jtail_len = 0;
	int  jpeg_wrap = 0;


	/* Rendering disabled: a PDF (or PS on a non-PostScript printer) can never
	 * be understood by the printer as-is, so refuse the job with a message
	 * instead of spooling binary garbage into the engine. A PostScript
	 * printer still accepts PostScript with rendering off - that is a
	 * legitimate passthrough setup. */
	if (!pj.render &&
	    (strcmp(fmt, "pdf") == 0 || strcmp(fmt, "jpeg") == 0 ||
	     (strcmp(fmt, "ps") == 0 && strcmp(pj.pdl, "ps") != 0))) {
		set_error("已关闭 Ghostscript 重渲染，%s 任务被拒绝"
		          "（请在设置中开启重渲染，或改用打印机原生格式）",
		          strcmp(fmt, "pdf") == 0   ? "PDF"
		          : strcmp(fmt, "jpeg") == 0 ? "图片"
		                                     : "PostScript", NULL);
		close(cfd);
		pj.jobs_failed++;
		return;
	}

	/* Fail early with a message the UI can actually show, instead of letting
	 * a missing gs/encoder turn into an anonymous pipeline exit code.
	 *
	 * The encoders live in a SEPARATE package (printserver-foo2) so that a
	 * device whose printer speaks PCL/PCL XL/PostScript natively does not
	 * have to install nine raster encoders it will never call. Say so in the
	 * error, otherwise the user sees "missing foo2zjs" and has no idea what
	 * to install. */
	if (convert && is_hostbased() && access(pj.enc, X_OK) != 0) {
		char tmp[288];
		snprintf(tmp, sizeof(tmp),
		         "缺少编码器 %s（%s），无法生成 %s 数据；"
		         "请安装 %s 驱动包，或在设置中改用其他类型",
		         pdl_tab[pj.pdl_idx].encoder, pj.enc, pj.pdl,
		         strcmp(pj.pdl, "spl") == 0     ? "printserver-spl"
		         : strcmp(pj.pdl, "brlaser") == 0 ? "printserver-brlaser"
		                                          : "printserver-foo2");
		set_error_raw(tmp);
		close(cfd);
		pj.jobs_failed++;
		return;
	}
	/* The SPL path needs a second helper next to the encoder; a half
	 * installed package should say so rather than fail inside the pipe. */
	if (convert && strcmp(pj.pdl, "spl") == 0) {
		char bridge[192];
		spl_bridge_path(bridge, sizeof(bridge));
		if (access(bridge, X_OK) != 0) {
			char tmp[288];
			snprintf(tmp, sizeof(tmp),
			         "缺少 SPL 转换桥（%s），无法把位图交给 SpliX；"
			         "请重装 printserver-spl 包", bridge);
			set_error_raw(tmp);
			close(cfd);
			pj.jobs_failed++;
			return;
		}
		/* The PPD is the only thing that tells SpliX which dialect to
		 * speak. Without it the encoder exits with a message nobody
		 * sees, so refuse the job here with the actual path. */
		if (access(pj.spl_ppd, R_OK) != 0) {
			char tmp[288];
			snprintf(tmp, sizeof(tmp),
			         "缺少 SPL 机型描述文件（%s），无法确定该机的指令方言；"
			         "请在设置中改用其他类型，或重装 printserver-spl 包",
			         pj.spl_ppd);
			set_error_raw(tmp);
			close(cfd);
			pj.jobs_failed++;
			return;
		}
	}
	if (convert && !(is_hostbased() && strcmp(fmt, "pbm") == 0) &&
	    access(pj.gs, X_OK) != 0) {
		char tmp[256];
		snprintf(tmp, sizeof(tmp),
		         "缺少 Ghostscript（%s），无法把 %s 转换成 %s；请安装 printserver-gs 包",
		         pj.gs, fmt, pj.pdl);
		set_error_raw(tmp);
		close(cfd);
		pj.jobs_failed++;
		return;
	}

	/* A legacy device name that this gs build does not carry would only
	 * surface as "Unknown device" deep inside the pipeline, or worse, as a
	 * silent empty job. Say which package is wrong while we still know. */
	if (convert && !strcmp(pj.pdl, "legacy") && !gs_has_device(pj.legacy_dev)) {
		char tmp[288];
		snprintf(tmp, sizeof(tmp),
		         "本机 Ghostscript 未编译 %s 驱动，无法生成 %s 数据；"
		         "请重装 printserver-gs 包，或在设置中改用其他类型",
		         pj.legacy_dev, pj.legacy_dev);
		set_error_raw(tmp);
		close(cfd);
		pj.jobs_failed++;
		return;
	}

	/* image/jpeg arrives from "print this photo": there is no page description
	 * in it, so it has to be wrapped before Ghostscript sees it. Build the
	 * wrapper here, while the fd still points at the first document byte and
	 * the failure can still be reported to the client. */
	if (convert && strcmp(fmt, "jpeg") == 0) {
		struct jpeg_info ji;
		char jerr[64] = "";
		if (!src_len) {
			/* The wrapper has to state the image length in /Length, and
			 * a live socket (raw 9100) never says where the document
			 * ends. Phones print through IPP, which always spools to a
			 * file first, so this only catches raw-port clients. */
			set_error("无法确定图片数据长度，图片任务需通过 IPP/AirPrint 提交",
			          NULL, NULL);
			close(cfd);
			pj.jobs_failed++;
			return;
		}
		if (jpeg_probe(cfd, src_off, &ji, jerr, sizeof(jerr)) != 0) {
			set_error("无法解析 JPEG 图像（%s），请改用 PDF 格式打印",
			          jerr, NULL);
			syslog(LOG_WARNING, "jpeg rejected: %s", jerr);
			close(cfd);
			pj.jobs_failed++;
			return;
		}
		if (jpeg_pdf_parts(&ji, src_len, jhead, sizeof(jhead), &jhead_len,
		                   jtail, sizeof(jtail), &jtail_len) != 0) {
			set_error("JPEG 包装数据超出内部缓冲区，请改用 PDF 格式打印",
			          NULL, NULL);
			syslog(LOG_WARNING, "jpeg wrapper truncated");
			close(cfd);
			pj.jobs_failed++;
			return;
		}
		jpeg_wrap = 1;
		syslog(LOG_INFO, "jpeg %dx%d, %d component(s), EXIF orientation %d, "
		       "wrapped as %lu+%lu+%lu byte PDF",
		       ji.w, ji.h, ji.comps, ji.orient ? ji.orient : 1,
		       (unsigned long)jhead_len, (unsigned long)src_len,
		       (unsigned long)jtail_len);
	}

	build_command(cmd, sizeof(cmd), fmt);
	if (jpeg_wrap) {
		/* Bracket the gs stage between the two halves of the PDF wrapper.
		 * Nothing is copied: the group's stdout feeds the payload stage's
		 * stdin (it already reads `-`, i.e. stdin), and `head -c` bounds
		 * the read to this document so whatever follows the JPEG in the
		 * spool file can never reach the interpreter. */
		char wrapped[PJ_LINE_MAX];
		int n = snprintf(wrapped, sizeof(wrapped),
		                 "{ printf '%%s' '%s'; head -c %lu; "
		                 "printf '%%s' '%s'; } | { %s; }",
		                 jhead, (unsigned long)src_len, jtail, cmd);
		if (n < 0 || n >= (int)sizeof(wrapped)) {
			set_error("打印命令行超出内部缓冲区，请改用 PDF 格式打印",
			          NULL, NULL);
			close(cfd);
			pj.jobs_failed++;
			return;
		}
		snprintf(cmd, sizeof(cmd), "%s", wrapped);
	}
	int parallel = want_parallel(fmt);

	/* Message pipe: the worker runs in its own process, so it cannot write
	 * pj.last_error directly. A human readable reason beats an exit code. */
	int ep[2] = { -1, -1 };
	if (pipe(ep) == 0) {
		/* CLOEXEC on the write end: gs and foo2xqx must not inherit it,
		 * otherwise the daemon blocks in read() waiting for a message that
		 * can never arrive. */
		fcntl(ep[1], F_SETFD, FD_CLOEXEC);
	} else {
		ep[0] = ep[1] = -1;
	}

	pid_t pid = fork();
	if (pid < 0) {
		set_error("fork 失败: %s", strerror(errno), NULL);
		if (ep[0] >= 0) {
			close(ep[0]);
			close(ep[1]);
		}
		close(cfd);
		pj.jobs_failed++;
		return;
	}
	if (pid == 0) {
		/* Own process group: the watchdog has to take gs and the encoders
		 * down together with us, otherwise an orphaned gs keeps rendering
		 * into a dead pipe and holds the USB node's page buffers. */
		setpgid(0, 0);
		if (ep[0] >= 0) {
			close(ep[0]);
		}
		int dev = open(pj.dev, O_WRONLY);
		if (dev < 0) {
			_exit(3);
		}
		int nul = open("/dev/null", O_RDWR);
		if (nul >= 0) {
			dup2(nul, 2);
		}

		if (parallel) {
			/* Built before the fork so the child does not have to call
			 * back into the daemon's paper tables after being detached. */
			char dw[24] = "", dh[24] = "";
			device_dims(dw, sizeof(dw), dh, sizeof(dh));
			pjpipe_cfg_t pc = {
				.gs      = pj.gs,
				.encoder = pj.enc,
				.res     = pj.res,
				.paper   = pj.paper,
				.paper_code = xqx_paper_code(pj.paper),
				.dev_w   = dw[0] ? dw : NULL,
				.dev_h   = dh[0] ? dh : NULL,
				.src_fd  = cfd,
				.src_off = src_off,
				.dev_fd  = dev,
				.workers = pj.job_workers,
				.window  = 0,
			};
			char perr[192] = "";
			int rc = pjpipe_run(&pc, perr, sizeof(perr));
			if (rc != 0 && ep[1] >= 0 && perr[0]) {
				size_t n = strlen(perr);
				ssize_t w = write(ep[1], perr, n);
				(void)w;
			}
			if (ep[1] >= 0) {
				close(ep[1]);
			}
			_exit(rc == 0 ? 0 : 5);
		}

		if (ep[1] >= 0) {
			close(ep[1]);
		}
		/* Child: stdin <- job source, stdout -> printer node.  An IPP
		 * document starts behind the IPP envelope, so honour the stored
		 * offset; a 9100 socket fails the seek (ESPIPE) and is at 0. */
		if (src_off > 0) {
			lseek(cfd, src_off, SEEK_SET);
		}
		dup2(cfd, 0);
		dup2(dev, 1);
		execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		_exit(127);
	}

	/* Both sides set the group: whichever wins, the group exists before the
	 * daemon can possibly want to kill it. */
	setpgid(pid, pid);

	if (ep[1] >= 0) {
		close(ep[1]);
	}
	close(cfd);
	pj.err_fd = ep[0];
	pj.job_pid = pid;
	pj.job_start = time(NULL);
}

/* Returns 1 if the job state changed. */
static int reap_job(void)
{
	if (pj.job_pid <= 0) {
		return 0;
	}
	int status = 0;
	pid_t r = waitpid(pj.job_pid, &status, WNOHANG);
	if (r != pj.job_pid) {
		return 0;
	}

	/* The worker writes a full message (parallel pipeline); the classic shell
	 * pipeline never writes, so the read just returns EOF. */
	char msg[192] = "";
	if (pj.err_fd >= 0) {
		ssize_t n = read(pj.err_fd, msg, sizeof(msg) - 1);
		if (n > 0) {
			msg[n] = '\0';
		}
		close(pj.err_fd);
		pj.err_fd = -1;
	}

	int ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
	if (ok) {
		pj.jobs_total++;
		pj.last_error[0] = '\0';
	} else {
		pj.jobs_failed++;
		if (WIFEXITED(status)) {
			int code = WEXITSTATUS(status);
			if (code == 3) {
				set_error("无法打开打印设备 %s", pj.dev, NULL);
			} else if (code == 127) {
				set_error("管道命令无法执行（检查编码器 / gs 路径）", NULL, NULL);
			} else if (msg[0]) {
				set_error_raw(msg);
			} else {
				char cbuf[8];
				snprintf(cbuf, sizeof(cbuf), "%d", code);
				set_error("打印管道退出码 %s", cbuf, NULL);
			}
		} else {
			set_error("打印进程异常终止", NULL, NULL);
		}
	}
	snprintf(pj.last_fmt, sizeof(pj.last_fmt), "%s", pj.job_fmt);
	pj.job_pid = -1;
	return 1;
}

/* ------------------------------------------------------------------ */
/* listener                                                            */
/* ------------------------------------------------------------------ */

/* Some printer languages cannot carry the configured resolution. PCL5
 * (ljet3, LaserJet III era) tops out at 300 dpi; asking for 600 would emit a
 * raster-resolution command the engine silently clamps - the page comes out
 * at 300 dpi but scaled as if it were 600, i.e. quarter size. Clamp up front
 * so gs, the IPP advertisement and status.json all agree. */
static void clamp_res(void)
{
	/* Devices that support exactly one raster grid. For these the
	 * resolution is not a quality knob but a correctness requirement —
	 * the driver emits a fixed interlace pattern, so anything else comes
	 * out skewed or half-height. Forced, not clamped, and the configured
	 * value is ignored on purpose. */
	int fx = 0, fy = 0;

	if (strcmp(pj.pdl, "hl1250") == 0) {
		fx = 1200;
		fy = 600;      /* the HL-1250's only high-quality grid is 1200x600 */
	} else if (strcmp(pj.pdl, "hl1240") == 0) {
		fx = 600;
		fy = 600;
	} else if (strcmp(pj.pdl, "legacy") == 0) {
		const struct legacy_dev *d = legacy_find(pj.legacy_dev);
		if (d) {
			fx = d->rx;
			fy = d->ry;
		}
	}
	if (fx > 0 && fy > 0) {
		char want[24];
		snprintf(want, sizeof(want), "%dx%d", fx, fy);
		if (strcmp(pj.res, want) != 0) {
			snprintf(pj.res, sizeof(pj.res), "%s", want);
			syslog(LOG_NOTICE, "printer type %s renders at %s "
			       "(fixed grid for %s)", pj.pdl, pj.res,
			       pj.legacy_dev[0] ? pj.legacy_dev : pj.pdl);
		}
		return;
	}

	int max = pdl_tab[pj.pdl_idx].max_dpi;
	if (max <= 0) {
		return;
	}
	char *end = NULL;
	long dx = strtol(pj.res, &end, 10);
	long dy = (end && (*end == 'x' || *end == 'X'))
	          ? strtol(end + 1, NULL, 10) : dx;
	if (dx <= 0) {
		dx = 600;
	}
	if (dy <= 0) {
		dy = dx;
	}
	if (dx > max || dy > max) {
		snprintf(pj.res, sizeof(pj.res), "%dx%d", max, max);
		syslog(LOG_NOTICE, "printer type %s is limited to %d dpi, "
		       "rendering at %s", pj.pdl, max, pj.res);
	}
}

int pj_init(const pj_config_t *cfg)
{
	if (!cfg) {
		return -1;
	}
	snprintf(pj.dev, sizeof(pj.dev), "%s", cfg->dev ? cfg->dev : "/dev/usb/lp0");
	snprintf(pj.mode, sizeof(pj.mode), "%s",
	         (cfg->mode && token_ok(cfg->mode, sizeof(pj.mode))) ? cfg->mode : "auto");
	snprintf(pj.res, sizeof(pj.res), "%s",
	         (cfg->res && token_ok(cfg->res, sizeof(pj.res))) ? cfg->res : "600x600");
	snprintf(pj.paper, sizeof(pj.paper), "%s",
	         (cfg->paper && token_ok(cfg->paper, sizeof(pj.paper))) ? cfg->paper : "A4");
	snprintf(pj.gs, sizeof(pj.gs), "%s", cfg->gs ? cfg->gs : "/usr/bin/gs");
	/* Printable area. Clamped to something that still leaves a page: a
	 * negative value would grow the canvas past the sheet, and a value
	 * larger than the paper itself is a configuration mistake, not a
	 * request to print nothing. printable_points() repeats the floor after
	 * the subtraction; this bound only keeps the logs honest. */
	pj.margin_x = (cfg->margin_x > 0 && cfg->margin_x < 100) ? cfg->margin_x : 0;
	pj.margin_y = (cfg->margin_y > 0 && cfg->margin_y < 100) ? cfg->margin_y : 0;
	pj.render = cfg->render ? 1 : 0;
	pj.accept_unknown = cfg->accept_unknown ? 1 : 0;
	/* "Render enabled" is not the same as "can render": the interpreter has
	 * to exist. Probed once -- a gs that appears mid-run comes with a package
	 * install, which restarts this daemon anyway. */
	pj.gs_ok = (access(pj.gs, X_OK) == 0);
	if (pj.render && !pj.gs_ok) {
		syslog(LOG_WARNING, "Ghostscript %s is not executable: PDF, "
		       "PostScript and JPEG cannot be rendered and are not "
		       "advertised to clients", pj.gs);
	}
	pj.port = cfg->port;

	/* Printer language. An unknown value must NOT fall through to the first
	 * entry silently: rendering for the wrong language prints garbage (or
	 * nothing), which is far worse than a visible warning in the log. */
	{
		const char *want = (cfg->pdl && *cfg->pdl) ? cfg->pdl : "xqx";
		int idx = -1;
		for (int i = 0; i < PDL_N; i++) {
			if (strcmp(want, pdl_tab[i].name) == 0) {
				idx = i;
				break;
			}
		}
		if (idx < 0) {
			syslog(LOG_WARNING,
			       "unknown printer type '%s', falling back to xqx", want);
			idx = PDL_XQX;
		}
		pj.pdl_idx = idx;
		snprintf(pj.pdl, sizeof(pj.pdl), "%s", pdl_tab[idx].name);
	}

	/* Legacy device. Validated against the shipped table rather than
	 * trusted: an unknown name would reach Ghostscript as an unknown device
	 * and print nothing at all, which looks exactly like a broken printer.
	 * Falling back to the generic dot-matrix driver is the least surprising
	 * recovery, and the log says so. */
	if (strcmp(pj.pdl, "legacy") == 0) {
		const char *want = (cfg->legacy_dev && *cfg->legacy_dev)
		                   ? cfg->legacy_dev : "epson";
		if (legacy_find(want)) {
			snprintf(pj.legacy_dev, sizeof(pj.legacy_dev), "%s", want);
		} else {
			snprintf(pj.legacy_dev, sizeof(pj.legacy_dev), "epson");
			syslog(LOG_WARNING, "unknown legacy device '%s' (see %s), "
			       "falling back to epson", want, LEGACY_TSV);
		}
	} else {
		pj.legacy_dev[0] = '\0';
	}

	/* Colour. -1 means "derive it": the type's own default, which the
	 * device ID may already have refined in the caller. A type with no
	 * dev_color is a language that simply cannot describe colour (plain
	 * PCL5), so asking for colour there is a configuration mistake worth
	 * a log line rather than a silently grayscale job. */
	{
		int c;
		if (cfg->color >= 0) {
			c = cfg->color ? 1 : 0;         /* explicit print.color */
		} else if (pdl_tab[pj.pdl_idx].color >= 0) {
			c = pdl_tab[pj.pdl_idx].color;  /* the family is one or the other */
		} else if (!strcmp(pj.pdl, "legacy")) {
			/* Colour capability is a property of the chosen device, not of
			 * the "legacy" bucket, so it comes from the table. */
			const struct legacy_dev *d = legacy_find(pj.legacy_dev);
			c = (d && d->color) ? 1 : 0;
		} else {
			/* Mixed family: only the model can tell. -1 in the hint
			 * means "not known", and a wrong guess towards colour is
			 * worse than a grayscale page, so default to mono. */
			c = (cfg->color_hint > 0) ? 1 : 0;
		}
		if (c && !type_can_color()) {
			syslog(LOG_WARNING, "printer type %s cannot render colour, "
			       "falling back to monochrome", pj.pdl);
			c = 0;
		}
		pj.color = c;
	}

	/* Encoder binary. -x overrides the path outright (the test harness
	 * points it at /bin/true); otherwise it is /usr/bin/<encoder>. The
	 * standard-language types have no encoder at all. */
	{
		const char *enc = pdl_tab[pj.pdl_idx].encoder;
		if (!enc) {
			pj.enc[0] = '\0';
		} else if (cfg->encoder && *cfg->encoder) {
			snprintf(pj.enc, sizeof(pj.enc), "%s", cfg->encoder);
		} else {
			snprintf(pj.enc, sizeof(pj.enc), "/usr/bin/%s", enc);
		}
	}

	/* SPL dialect PPD. Every model-specific decision (band size, QPDL
	 * version, document header, PJL wrappers, the compression algorithm
	 * carried in cupsCompression) lives in the PPD, so selecting a printer
	 * here is selecting a file — no code changes, and the encoder and the
	 * raster bridge read the same one and therefore cannot disagree.
	 * A bare name is resolved under the packaged PPD directory; anything
	 * with a slash is taken as given so the test harness can point at a
	 * scratch copy. Non-SPL types keep it empty and never look at it. */
	if (strcmp(pj.pdl, "spl") == 0) {
		const char *want = (cfg->spl_ppd && *cfg->spl_ppd)
		                   ? cfg->spl_ppd : PDL_SPL_DEFAULT_PPD;
		if (strchr(want, '/')) {
			snprintf(pj.spl_ppd, sizeof(pj.spl_ppd), "%s", want);
		} else {
			snprintf(pj.spl_ppd, sizeof(pj.spl_ppd), "%s/%s",
			         PDL_SPL_PPD_DIR, want);
		}
	} else {
		pj.spl_ppd[0] = '\0';
	}

	clamp_res();
	/* Worker count is decided here (free memory and page size decide it),
	 * and re-checked per job so a device that has meanwhile freed memory
	 * can use more of it... but the value is stable for the daemon's life
	 * to keep the status file and logs honest. */
	pj.threads = pjpipe_workers(cfg->threads > 0 ? cfg->threads : 0, pj.res);
	pj.job_workers = pj.threads;

	/* What the IPP endpoint is about to advertise, and why. Without this
	 * line "PDF is missing from document-format-supported" costs a source
	 * reading session; the answer is always one of these four values. */
	syslog(LOG_INFO, "capabilities: page description %s, raster %s "
	       "(render=%d, gs %s, mode=%s, encoder %s)",
	       pj_render_enabled() ? "on" : "off",
	       (pj_encode_enabled() && !pj_type_colour_only()) ? "on" : "off",
	       pj.render, pj.gs_ok ? "present" : "missing", pj.mode,
	       pj.enc[0] ? pj.enc : "-");
	if (pj_type_colour_only()) {
		/* Say it once, here: the IPP attribute list will look "missing"
		 * PWG Raster on exactly these types, and the reason is not a
		 * configuration mistake. */
		syslog(LOG_WARNING, "printer type %s is a colour-only engine: "
		       "the raster path (PWG Raster / Apple Raster) is not offered "
		       "-- it needs a CMYK stage this build does not have; "
		       "PDF/PS still print in colour through Ghostscript",
		       pj.pdl);
	}

	if (pj.port <= 0) {
		return 0;               /* listener disabled by configuration */
	}

	int fd = pj_socket_listen(AF_INET, pj.port, 16);
	int fd6 = pj_socket_listen(AF_INET6, pj.port, 16);
	if (fd < 0 && fd6 < 0) {
		int e = errno;
		snprintf(pj.last_error, sizeof(pj.last_error),
		         "bind :%d 失败: %s", pj.port, strerror(e));
		return -1;
	}
	pj.listen_fd = fd;
	pj.listen6_fd = fd6;
	return 0;
}

static void enqueue(int cfd)
{
	if (pj.q_count >= PJ_QUEUE_MAX) {
		close(cfd);
		pj.jobs_failed++;
		set_error("打印队列已满，连接被拒绝", NULL, NULL);
		return;
	}

	/* Peek (do not consume) the head of the stream to pick a pipeline. */
	unsigned char buf[PJ_PEEK_LEN];
	ssize_t n = recv(cfd, buf, sizeof(buf), MSG_PEEK);
	if (n <= 0) {
		/* A client that connects and leaves without a byte is worth a log
		 * line: the Windows port monitor probes ports this way, and a
		 * silent close made "nothing happened" indistinguishable from
		 * "the job never arrived". */
		syslog(LOG_WARNING, "9100: connection closed without data");
		close(cfd);
		return;
	}

	int slot = pj.q_tail;
	pj.queue[slot].fd = cfd;
	pj.queue[slot].off = 0;          /* socket: the job starts at byte 0 */
	pj.queue[slot].len = 0;          /* stream: no length known up front */
	snprintf(pj.queue[slot].fmt, sizeof(pj.queue[slot].fmt), "%s",
	         sniff_format(buf, (size_t)n));
	pj.q_tail = (pj.q_tail + 1) % PJ_QUEUE_MAX;
	pj.q_count++;
}

/* The IPP endpoint has already collected the document into a temp file and
 * knows its MIME type, so no sniffing is needed here. */
int pj_submit_fd(int fd, const char *fmt, size_t len)
{
	if (fd < 0) {
		return -1;
	}
	if (pj.q_count >= PJ_QUEUE_MAX) {
		pj.jobs_failed++;
		set_error("打印队列已满，IPP 任务被拒绝", NULL, NULL);
		return -1;
	}
	/* The document does not necessarily start at 0: submit_doc() seeks to
	 * the first document byte before handing the fd over, and the IPP
	 * envelope in front of it must be skipped by the renderer. Record the
	 * position here, while it is still valid -- the queue is written by the
	 * IPP thread and consumed later by start_job(). */
	off_t off = lseek(fd, 0, SEEK_CUR);
	if (off < 0) {
		off = 0;                 /* not seekable: treat as a stream */
	}

	int slot = pj.q_tail;
	pj.queue[slot].fd = fd;
	pj.queue[slot].off = off;
	/* Document length, so a wrapper can stop at the real end of the document
	 * instead of trusting "until EOF" on a spool file that may hold more. */
	pj.queue[slot].len = len;
	snprintf(pj.queue[slot].fmt, sizeof(pj.queue[slot].fmt), "%s",
	         (fmt && *fmt) ? fmt : "raw");
	pj.q_tail = (pj.q_tail + 1) % PJ_QUEUE_MAX;
	pj.q_count++;
	return 0;
}

int pj_poll(int timeout_ms)
{
	/* Watchdog: kill a job that has been streaming for too long. The whole
	 * process group goes down, otherwise gs and the encoders survive their
	 * supervisor and keep the CPU (and the USB node) busy. */
	if (pj.job_pid > 0 && pj.job_start > 0 &&
	    time(NULL) - pj.job_start > PJ_JOB_TIMEOUT) {
		kill(-pj.job_pid, SIGKILL);
		kill(pj.job_pid, SIGKILL);
		waitpid(pj.job_pid, NULL, 0);
		if (pj.err_fd >= 0) {
			close(pj.err_fd);
			pj.err_fd = -1;
		}
		pj.job_pid = -1;
		pj.jobs_failed++;
		set_error("打印作业超过 %s 秒未完成，已强制终止", "600", NULL);
		syslog(LOG_WARNING, "job watchdog fired after %d s",
		       PJ_JOB_TIMEOUT);
	}

	int changed = reap_job();

	if (pj.listen_fd >= 0 || pj.listen6_fd >= 0) {
		struct pollfd pfd[2];
		int np = 0;
		if (pj.listen_fd >= 0) {
			pfd[np].fd = pj.listen_fd;
			pfd[np].events = POLLIN;
			pfd[np].revents = 0;
			np++;
		}
		if (pj.listen6_fd >= 0) {
			pfd[np].fd = pj.listen6_fd;
			pfd[np].events = POLLIN;
			pfd[np].revents = 0;
			np++;
		}
		int pr = poll(pfd, (nfds_t)np, timeout_ms);
		if (pr > 0) {
			for (int i = 0; i < np; i++) {
				if (!(pfd[i].revents & POLLIN)) {
					continue;
				}
				struct sockaddr_storage ss;
				socklen_t slen = sizeof(ss);
				int cfd = accept(pfd[i].fd, (struct sockaddr *)&ss,
				                 &slen);
				if (cfd >= 0) {
					char peer[64];
					peer_str((const struct sockaddr *)&ss, peer,
					         sizeof(peer));
					syslog(LOG_INFO, "9100: job from %s", peer);
					enqueue(cfd);
				}
			}
		}
	} else if (timeout_ms > 0) {
		usleep((useconds_t)timeout_ms * 1000);
	}

	/* The USB node tolerates exactly one writer: serialise strictly. */
	if (pj.job_pid < 0 && pj.q_count > 0) {
		start_job();
		changed = 1;
	}
	return changed;
}

int pj_active(void) { return pj.job_pid > 0; }

/* 1 when the gs rendering chain is enabled (PDF/PS print jobs accepted). */
int pj_render_enabled(void) { return pj.render && pj.gs_ok; }

/* 1 when the encoder stage is really usable: the data path is not a pure
 * passthrough, the printer type has a raster encoder, and that binary is
 * installed.
 *
 * PWG Raster needs exactly this much and nothing more. The client has already
 * rasterised the page, so Ghostscript is not part of that path -- print.render
 * says nothing about it, and neither does the presence of /usr/bin/gs. A
 * device that ships without the gs package can still print raster jobs. */
int pj_encode_enabled(void)
{
	if (strcmp(pj.mode, "raw") == 0 || !is_hostbased()) {
		return 0;
	}
	return access(pj.enc, X_OK) == 0;
}

/* Printer language actually in use after validation ("xqx" if unset). */
const char *pj_pdl(void) { return pj.pdl; }

const char *pj_paper(void) { return pj.paper; }

const char *pj_mode(void) { return pj.mode; }

int pj_accept_unknown(void) { return pj.accept_unknown; }

/* Resolution the pipeline really renders at (after the pdl clamp). */
const char *pj_res(void) { return pj.res; }

/* 1 when this job is rendered for a colour engine. */
int pj_pdl_color(void) { return pj.color; }

/* 1 when the type itself is a colour-only engine. */
int pj_type_colour_only(void) { return pdl_tab[pj.pdl_idx].color == 1; }

/* 1 when the printer type needs a raster encoder stage (host-based printer). */
int pj_pdl_hostbased(void) { return is_hostbased(); }

/* The encoder binary actually used, or "" for a standard language. */
const char *pj_encoder(void) { return pj.enc; }

/* SPL model PPD in use, or "" for every other printer type. */
const char *pj_spl_ppd(void) { return pj.spl_ppd; }
const char *pj_legacy_dev(void) { return pj.legacy_dev; }

/* Page encoders the pipeline may use (1 = parallel pipeline disabled). */
int pj_worker_count(void) { return pj.threads; }

const char *pj_active_fmt(void) { return pj.job_fmt; }

void pj_stats(unsigned int *total, unsigned int *failed, const char **last_err)
{
	if (total) {
		*total = pj.jobs_total;
	}
	if (failed) {
		*failed = pj.jobs_failed;
	}
	if (last_err) {
		*last_err = pj.last_error;
	}
}

void pj_shutdown(void)
{
	if (pj.listen_fd >= 0) {
		close(pj.listen_fd);
		pj.listen_fd = -1;
	}
	if (pj.listen6_fd >= 0) {
		close(pj.listen6_fd);
		pj.listen6_fd = -1;
	}
	while (pj.q_count > 0) {
		close(pj.queue[pj.q_head].fd);
		pj.q_head = (pj.q_head + 1) % PJ_QUEUE_MAX;
		pj.q_count--;
	}
	if (pj.job_pid > 0) {
		kill(-pj.job_pid, SIGKILL);
		kill(pj.job_pid, SIGKILL);
		waitpid(pj.job_pid, NULL, 0);
		pj.job_pid = -1;
	}
	if (pj.err_fd >= 0) {
		close(pj.err_fd);
		pj.err_fd = -1;
	}
}
