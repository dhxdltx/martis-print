#include "consumables.h"
#include "printjob.h"
#include "ipp.h"
#include "devid.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <syslog.h>
#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <dirent.h>
#include <strings.h>
#include <libusb-1.0/libusb.h>

#define MAX_PRINTERS 8

/* usblp's LPGETSTATUS: issues a class GET_STATUS control request on the
 * printer interface and hands back one status byte. Not in every libc's
 * headers, so define it here (linux/lp.h). */
#ifndef LPGETSTATUS
#define LPGETSTATUS 0x060b
#endif

static volatile sig_atomic_t g_running = 1;

/* Last raw status byte from the printer (bit per IEEE-1284 status line),
 * -1 when the device could not be queried. */
static int  g_lp_raw = -1;
/* Non-empty when the raw byte maps to a real fault condition. */
static char g_lp_state[16];

/* Advertised IPP identity, mirrored into status.json so the UI can show
 * exactly what clients see in the AirPrint / Mopria dialog. */
static char g_ipp_name[96]  = "Martis Print";
static char g_ipp_model[96] = "HP LaserJet M1005";
static int  g_ipp_port      = 0;

/* What the printer says it is and what languages it claims (IEEE 1284 device
 * ID). Refreshed on every poll so a swapped printer shows up in the UI; the
 * *type* itself is resolved once at startup, because changing it would mean
 * tearing down the print pipeline mid-flight. */
static devid_t    g_devid;
static int        g_devid_state = -1;   /* 0 = read, -1 = no file, -2 = empty */
static char       g_devid_path[128];
static const char *g_devid_suggest;     /* recommendation for the model seen
                                         * now (may differ from the resolved
                                         * type if the printer was swapped) */
static const char *g_devid_unsupported_type; /* "capt" or NULL: a protocol we
                                              * know but cannot drive */
static const char *g_pdl_requested = "xqx";  /* what UCI/CLI asked for */
static char        g_pdl_resolved[8] = "xqx"; /* what is actually in use */

/* Emit a JSON string literal (quotes included) with the escaping the JSON
 * spec requires. A user-supplied printer name may contain quotes, backslashes
 * or non-ASCII bytes, and an unescaped name would corrupt the whole status
 * file (the UI then shows "状态文件无法解析"). */
static void json_esc(FILE *f, const char *s)
{
	fputc('"', f);
	if (s) {
		for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
			switch (*p) {
			case '"':  fputs("\\\"", f); break;
			case '\\': fputs("\\\\", f); break;
			case '\b': fputs("\\b", f);  break;
			case '\f': fputs("\\f", f);  break;
			case '\n': fputs("\\n", f);  break;
			case '\r': fputs("\\r", f);  break;
			case '\t': fputs("\\t", f);  break;
			default:
				if (*p < 0x20) {
					fprintf(f, "\\u%04x", *p);
				} else {
					fputc(*p, f);
				}
			}
		}
	}
	fputc('"', f);
}

static void on_signal(int sig)
{
	(void)sig;
	g_running = 0;
}

/* ---------------------------------------------------------------- */
/* usblp guard                                                       */
/* ---------------------------------------------------------------- */
/*
 * Printing goes through /dev/usb/lp0, i.e. the kernel's usblp driver bound to
 * the printer interface. Any SANE/eSCL scan (hpmud inside hpaio) resets the
 * USB device and takes the printer interface away, which leaves usblp
 * unbound and printing silently dead until the next replug. This watchdog
 * notices a missing device node and rebinds usblp to the interface that has
 * no driver yet.
 *
 * It must not fight an in-progress scan, so printscan() holds
 * /var/run/martis-print/scan.lock for the duration of a scan and we stay out
 * of the way while that lock is fresh.
 */
#define LP_BIND   "/sys/bus/usb/drivers/usblp/bind"
#define SCAN_LOCK "/var/run/martis-print/scan.lock"
#define SCAN_LOCK_FRESH 300     /* seconds: an abandoned lock expires */

static int scan_in_progress(void)
{
	struct stat st;
	if (stat(SCAN_LOCK, &st) != 0) {
		return 0;
	}
	return (time(NULL) - st.st_mtime) < SCAN_LOCK_FRESH;
}

static int usblp_rebind(const char *dev)
{
	if (access(dev, F_OK) == 0) {
		return 0;               /* nothing to do */
	}
	if (scan_in_progress()) {
		return 0;               /* a scan owns the device right now */
	}

	DIR *d = opendir("/sys/bus/usb/devices");
	if (!d) {
		return -1;
	}
	struct dirent *e;
	char bindme[64] = "";
	while ((e = readdir(d)) != NULL) {
		if (!strchr(e->d_name, ':')) {
			continue;       /* only interfaces (1-1:1.0) */
		}
		char p[256], cls[8] = "";
		snprintf(p, sizeof(p), "/sys/bus/usb/devices/%s/bInterfaceClass", e->d_name);
		FILE *f = fopen(p, "r");
		if (f) {
			if (fgets(cls, sizeof(cls), f)) {
				/* strip newline */
				char *nl = strchr(cls, '\n');
				if (nl) {
					*nl = '\0';
				}
			}
			fclose(f);
		}
		if (strcmp(cls, "07") != 0) {
			continue;       /* not a printer-class interface */
		}
		/* Skip interfaces that already have a driver. */
		snprintf(p, sizeof(p), "/sys/bus/usb/devices/%s/driver", e->d_name);
		struct stat dst;
		if (stat(p, &dst) == 0) {
			continue;
		}
		snprintf(bindme, sizeof(bindme), "%s", e->d_name);
		break;
	}
	closedir(d);

	if (!bindme[0]) {
		return -1;
	}
	FILE *b = fopen(LP_BIND, "w");
	if (!b) {
		return -1;
	}
	fprintf(b, "%s", bindme);
	fclose(b);
	/* usblp needs a moment to create the character device. */
	for (int i = 0; i < 20; i++) {
		if (access(dev, F_OK) == 0) {
			syslog(LOG_NOTICE, "usblp rebound to %s (printer node restored)", bindme);
			return 0;
		}
		usleep(50000);
	}
	syslog(LOG_WARNING, "usblp rebind to %s failed", bindme);
	return -1;
}

/* libc-portable backgrounding (musl does not always declare daemon()). */
static int do_fork(void)
{
	pid_t pid = fork();
	if (pid < 0) {
		return -1;
	}
	if (pid > 0) {
		_exit(0);
	}
	setsid();
	return 0;
}

/* One enumerated printer plus everything the UI needs to show about it. */
typedef struct {
	char usb_id[16];
	char model[128];
	char backend[32];
	char device_status[16];      /* idle | low_toner | (future: printing/scanning/...) */
	int  consumables_supported;
	cons_slot_t slots[CONS_MAX_SLOTS];
	size_t n_slots;
} printer_status_t;

/*
 * Decide whether a USB device is a printer. A device may declare the PRINTER
 * class at the device level (bDeviceClass == 7), or it may be a composite /
 * PER_INTERFACE device that only exposes a printer *interface*. The latter is
 * the common case for real USB printers (e.g. the HP LaserJet M1005), but it is
 * ALSO the case for USB hubs and virtual devices (e.g. VMware's virtual USB
 * hub, 0e0f:*) that merely use the PER_INTERFACE device class. To avoid
 * mistaking those for printers we only accept a PER_INTERFACE device after
 * confirming it actually has a printer interface.
 */
static int device_is_printer(libusb_device *dev,
                             const struct libusb_device_descriptor *d)
{
	if (d->bDeviceClass == LIBUSB_CLASS_PRINTER)
		return 1;

	if (d->bDeviceClass == LIBUSB_CLASS_PER_INTERFACE ||
	    d->bDeviceClass == LIBUSB_CLASS_MISCELLANEOUS) {
		struct libusb_config_descriptor *cfg = NULL;
		if (libusb_get_active_config_descriptor(dev, &cfg) == 0 && cfg) {
			int found = 0;
			for (uint8_t i = 0; i < cfg->bNumInterfaces && !found; i++) {
				const struct libusb_interface *iface = &cfg->interface[i];
				for (int a = 0; a < iface->num_altsetting; a++) {
					if (iface->altsetting[a].bInterfaceClass ==
					    LIBUSB_CLASS_PRINTER) {
						found = 1;
						break;
					}
				}
			}
			libusb_free_config_descriptor(cfg);
			return found;
		}
	}
	return 0;
}

/*
 * Enumerate every attached USB printer and fill out[] (up to max).
 * Returns the number of printers found, or -1 if libusb could not be
 * initialised or the device list could not be retrieved (detection failure).
 * A return of 0 means "probed successfully but no printer present" — i.e. the
 * printer is not connected / powered off — which is a VALID state, not an error.
 */
static int find_printers(printer_status_t *out, size_t max)
{
	libusb_context *ctx = NULL;
	size_t n = 0;

	if (libusb_init(&ctx) != 0) {
		return -1;
	}

	libusb_device **list = NULL;
	ssize_t cnt = libusb_get_device_list(ctx, &list);
	if (cnt < 0) {
		libusb_exit(ctx);
		return -1;
	}
	for (ssize_t i = 0; i < cnt && n < max; i++) {
		struct libusb_device_descriptor d;
		if (libusb_get_device_descriptor(list[i], &d) != 0) {
			continue;
		}
		if (!device_is_printer(list[i], &d)) {
			continue;
		}

		printer_status_t *p = &out[n];
		p->usb_id[0] = '\0';
		p->model[0] = '\0';
		p->backend[0] = '\0';
		p->consumables_supported = 0;
		p->n_slots = 0;

		libusb_device_handle *h = NULL;
		if (libusb_open(list[i], &h) == 0 && h != NULL) {
			unsigned char prod[128];
			if (libusb_get_string_descriptor_ascii(
			        h, d.iProduct, prod, sizeof(prod)) > 0) {
				snprintf(p->model, sizeof(p->model), "%s", (char *)prod);
			}
			libusb_close(h);
		}
		snprintf(p->usb_id, sizeof(p->usb_id), "%04x:%04x",
		         d.idVendor, d.idProduct);

		/* Consumables abstraction: classify + (maybe) read levels. */
		cons_report_t rep;
		cons_collect(p->usb_id[0] ? p->usb_id : NULL,
		             p->model[0] ? p->model : NULL, &rep);
		snprintf(p->backend, sizeof(p->backend), "%s", rep.backend);
		p->consumables_supported = rep.consumables_supported;
		p->n_slots = rep.n_slots;
		memcpy(p->slots, rep.slots, sizeof(cons_slot_t) * rep.n_slots);

		/*
		 * Device working status (v1). The reliable states we can derive
		 * today are "idle" (present) and "low_toner" (a counted slot is at
		 * or below 10%). Richer states (printing / scanning / jam /
		 * out_of_paper) require either job monitoring or SNMP/Printer-MIB
		 * feedback and are filled in by backends / job watchers later;
		 * until then the UI falls back to "idle" for a present printer.
		 */
		const char *st = "idle";
		if (p->consumables_supported) {
			for (size_t s = 0; s < p->n_slots; s++) {
				if (p->slots[s].level >= 0 && p->slots[s].level <= 10) {
					st = "low_toner";
					break;
				}
			}
		}
		snprintf(p->device_status, sizeof(p->device_status), "%s", st);
		n++;
	}

	libusb_free_device_list(list, 1);
	libusb_exit(ctx);
	return n;
}

/* ------------------------------------------------------------------ */
/* device status via usblp LPGETSTATUS                                 */
/* ------------------------------------------------------------------ */

/* Measured on an HP LaserJet M1005 while idle with paper loaded: 0x18.
 * A *set* bit means the corresponding status line is healthy (paper
 * present, selected, ready), which is why an idle printer is not 0x00.
 *   bit3 0x08  paper    : 0 -> out of paper / no media in the tray
 *   bit4 0x10  select   : 0 -> off-line (cover open, tray removed, asleep)
 *   bit5 0x20  error    : 1 -> engine error (paper jam, no cartridge)
 * The mapping is deliberately conservative: we only report a fault when a
 * healthy bit disappears or the error bit appears, so a printer we do not
 * fully understand is still reported as idle rather than inventing faults. */
static const char *lp_state_from(int raw)
{
	if (raw < 0) {
		return NULL;            /* not queried: keep the backend verdict */
	}
	if (!(raw & 0x08)) {
		return "out_of_paper";
	}
	if (!(raw & 0x10)) {
		return "offline";
	}
	if (raw & 0x20) {
		/* Generic engine-error line: on a LaserJet this is nearly always a
		 * feed/jam condition, which is also the label the UI already has
		 * translated (卡纸). */
		return "jam";
	}
	return NULL;
}

/* Exposed to the IPP endpoint so printer-state-reasons can carry the same
 * verdict ("media-empty-error" etc.) instead of a blanket "none". */
static const char *ps_lp_state(void)
{
	return g_lp_state[0] ? g_lp_state : NULL;
}

static int lp_read_status(const char *dev)
{
	int fd = open(dev, O_RDWR | O_NONBLOCK);
	if (fd < 0) {
		fd = open(dev, O_WRONLY | O_NONBLOCK);
	}
	if (fd < 0) {
		return -1;
	}
	int st = 0;
	int rc = ioctl(fd, LPGETSTATUS, &st);
	close(fd);
	return rc == 0 ? (st & 0xff) : -1;
}

/* ------------------------------------------------------------------ */
/* IEEE 1284 device ID: what is plugged in, and what it claims to speak */
/* ------------------------------------------------------------------ */

static void refresh_devid(void)
{
	memset(&g_devid, 0, sizeof(g_devid));
	g_devid_suggest = NULL;
	g_devid_unsupported_type = NULL;
	if (!g_devid_path[0]) {
		g_devid_state = -1;
		return;
	}
	g_devid_state = devid_read(g_devid_path, &g_devid);
	if (g_devid_state == 0) {
		g_devid_suggest = devid_suggest(&g_devid, NULL);
		g_devid_unsupported_type = devid_unsupported(&g_devid, NULL);
	}
}

static void write_json(const char *path, const printer_status_t *printers,
                       size_t n, time_t updated,
                       const char *conn_state, const char *errmsg,
                       int job_active, const char *job_fmt,
                       unsigned int jtotal, unsigned int jfailed,
                       const char *jerr)
{
	FILE *f = fopen(path, "w");
	if (!f) {
		return;
	}
	fprintf(f, "{\n");
	fprintf(f, "  \"updated\": %ld,\n", (long)updated);
	fprintf(f, "  \"connection_state\": \"%s\",\n",
	        conn_state ? conn_state : "unknown");
	fprintf(f, "  \"error\": ");
	json_esc(f, errmsg ? errmsg : "");
	fprintf(f, ",\n");
	fprintf(f, "  \"printer_count\": %zu,\n", n);
	fprintf(f, "  \"device_status_raw\": %d,\n", g_lp_raw);
	fprintf(f, "  \"render\": %d,\n", pj_render_enabled() ? 1 : 0);
	/* What the printer natively speaks; this decides the rendering target
	 * and therefore what a client may throw at us. */
	fprintf(f, "  \"printer_type\": \"%s\",\n", pj_pdl());
	fprintf(f, "  \"printer_color\": %d,\n", pj_pdl_color() ? 1 : 0);
	fprintf(f, "  \"printer_hostbased\": %d,\n", pj_pdl_hostbased() ? 1 : 0);
	fprintf(f, "  \"resolution\": \"%s\",\n", pj_res());
	/* Which gs device the "legacy" type resolved to ("" otherwise). Shown
	 * on the status page so that "it prints nothing" can be traced to the
	 * right driver instead of the generic printer type. */
	fprintf(f, "  \"gs_device\": \"%s\",\n", pj_legacy_dev());
	/* What UCI asked for vs. what is in use ("auto" is resolved at startup by
	 * reading the printer's own IEEE 1284 device ID). */
	fprintf(f, "  \"printer_type_requested\": \"%s\",\n",
	        g_pdl_requested ? g_pdl_requested : "");
	fprintf(f, "  \"printer_id\": {\"available\": %s, \"mfg\": ",
	        g_devid_state == 0 ? "true" : "false");
	json_esc(f, g_devid.mfg);
	fprintf(f, ", \"model\": ");
	json_esc(f, g_devid.mdl);
	fprintf(f, ", \"commands\": ");
	json_esc(f, g_devid.cmd);
	/* Recommendation for the printer attached RIGHT NOW. If it differs from
	 * printer_type the printer was swapped (or the type was picked by hand
	 * and is wrong) - the UI turns that into a warning. */
	fprintf(f, ", \"suggested_type\": ");
	json_esc(f, g_devid_suggest ? g_devid_suggest : "");
	/* A protocol we recognise but cannot drive ("capt" today). Empty when
	 * the printer is something this build can actually print to. The UI
	 * turns this into an explanation; without it the user sees a job that
	 * never produces paper and no reason why. */
	fprintf(f, ", \"unsupported\": ");
	json_esc(f, g_devid_unsupported_type ? g_devid_unsupported_type : "");
	fprintf(f, "},\n");
	/* Page encoders used by the parallel render pipeline (1 = serial). */
	fprintf(f, "  \"workers\": %d,\n", pj_worker_count());
	/* What the clients actually see in their print dialog (AirPrint /
	 * Mopria pick printer-name / ty up from here), so the UI can show it. */
	fprintf(f, "  \"ipp\": {\"enabled\": %s, \"port\": %d, \"name\": ",
	        g_ipp_port > 0 ? "true" : "false", g_ipp_port);
	json_esc(f, g_ipp_name);
	fprintf(f, ", \"model\": ");
	json_esc(f, g_ipp_model);
	fprintf(f, "},\n");
	fprintf(f, "  \"job\": {\n");
	fprintf(f, "    \"active\": %s,\n", job_active ? "true" : "false");
	fprintf(f, "    \"format\": \"%s\",\n", job_fmt ? job_fmt : "");
	fprintf(f, "    \"total\": %u,\n", jtotal);
	fprintf(f, "    \"failed\": %u,\n", jfailed);
	fprintf(f, "    \"last_error\": ");
	json_esc(f, jerr ? jerr : "");
	fprintf(f, "\n  },\n");
	fprintf(f, "  \"printers\": [\n");
	for (size_t i = 0; i < n; i++) {
		const printer_status_t *p = &printers[i];
		fprintf(f, "%s    {\n", i ? ",\n" : "");
		fprintf(f, "      \"usb_id\": \"%s\",\n", p->usb_id);
		fprintf(f, "      \"model\": ");
		json_esc(f, p->model);
		fprintf(f, ",\n");
		fprintf(f, "      \"backend\": \"%s\",\n", p->backend);
		/* A running print job is a stronger signal than the idle snapshot,
		 * so it wins for the first (usually only) printer. */
		if (job_active && i == 0) {
			fprintf(f, "      \"device_status\": \"printing\",\n");
		} else if (g_lp_state[0] && i == 0) {
			/* Real status byte from the engine wins over the idle guess. */
			fprintf(f, "      \"device_status\": \"%s\",\n", g_lp_state);
		} else {
			fprintf(f, "      \"device_status\": \"%s\",\n", p->device_status);
		}
		fprintf(f, "      \"consumables_supported\": %s,\n",
		        p->consumables_supported ? "true" : "false");
		fprintf(f, "      \"slots\": [");
		for (size_t s = 0; s < p->n_slots; s++) {
			fprintf(f, "%s\n        {\"type\": %d, \"name\": \"%s\", \"level\": %d}",
			        s ? "," : "", p->slots[s].type, p->slots[s].name,
			        p->slots[s].level);
		}
		fprintf(f, "\n      ]\n    }");
	}
	fprintf(f, "\n  ]\n}\n");
	fclose(f);
}

/* ---------------------------------------------------------------- */
/* Test print                                                        */
/* ---------------------------------------------------------------- */
/* The LuCI page cannot drive a printer directly: the daemon owns the
 * device, the encoder and the job queue. It writes a small trigger file
 * instead; we pick it up on the next poll cycle and submit a built-in
 * PostScript page through the exact same queue / pipeline as a client
 * job (so type=auto, xqx, zjs, PCL, PS and the parallel encoder are all
 * exercised). A PostScript source works for every printer type: PS
 * printers get it untouched in mode=auto, everything else renders it
 * with Ghostscript and encodes it. */
#define TEST_TRIGGER "/var/run/martis-print/test-print"

static void ps_escape(char *dst, size_t cap, const char *src)
{
	size_t o = 0;
	if (!cap) {
		return;
	}
	for (const unsigned char *p = (const unsigned char *)src; p && *p; p++) {
		unsigned char c = *p;
		if (c < 0x20 || c > 0x7e) {
			c = '?';
		}
		if ((c == '(' || c == ')' || c == '\\') && o + 1 < cap) {
			dst[o++] = '\\';
		}
		if (o + 1 >= cap) {
			break;
		}
		dst[o++] = (char)c;
	}
	dst[o] = '\0';
}

static void test_paper_pts(const char *paper, int *w, int *h)
{
	*w = 595; *h = 842;                  /* A4 */
	if (!paper) {
		return;
	}
	if (!strcasecmp(paper, "letter"))      { *w = 612; *h = 792; }
	else if (!strcasecmp(paper, "legal"))  { *w = 612; *h = 1008; }
	else if (!strcasecmp(paper, "A5"))     { *w = 420; *h = 595; }
	else if (!strcasecmp(paper, "B5"))     { *w = 499; *h = 709; }
	else if (!strcasecmp(paper, "A6"))     { *w = 298; *h = 420; }
}

static int build_test_page(char *out, size_t cap)
{
	int w, h;
	test_paper_pts(pj_paper(), &w, &h);
	int left = (w < 360) ? 24 : 50;
	int right = w - left;
	int top = h - 42;
	int bottom = (h >= 600) ? 60 : 30;
	int frame_top = top - 96;
	int frame_w = right - left;

	char when[40] = "";
	time_t now = time(NULL);
	struct tm tmv;
	if (localtime_r(&now, &tmv)) {
		strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", &tmv);
	}

	char l_printer[200], l_info[240], l_date[128];
	snprintf(l_printer, sizeof(l_printer), "Printer: %s",
	         g_ipp_name[0] ? g_ipp_name : "Martis Print");
	snprintf(l_info, sizeof(l_info), "Type: %s   Resolution: %s   Paper: %s",
	         pj_pdl() && pj_pdl()[0] ? pj_pdl() : "?",
	         pj_res() && pj_res()[0] ? pj_res() : "?",
	         pj_paper() && pj_paper()[0] ? pj_paper() : "?");
	snprintf(l_date, sizeof(l_date), "Date: %s", when);

	char e_printer[420], e_info[500], e_date[280];
	ps_escape(e_printer, sizeof(e_printer), l_printer);
	ps_escape(e_info, sizeof(e_info), l_info);
	ps_escape(e_date, sizeof(e_date), l_date);

	int n = snprintf(out, cap,
		"%%!PS-Adobe-3.0\n"
		"%%%%BoundingBox: 0 0 %d %d\n"
		"%%%%Pages: 1\n"
		"%%%%EndComments\n"
		"%%%%Page: 1 1\n"
		"/Helvetica-Bold findfont 20 scalefont setfont\n"
		"%d %d moveto (Martis Print - Test Page) show\n"
		"/Helvetica findfont 11 scalefont setfont\n"
		"%d %d moveto (%s) show\n"
		"%d %d moveto (%s) show\n"
		"%d %d moveto (%s) show\n"
		"%d %d moveto (If this text is readable, the print pipeline is working.) show\n"
		"1 setlinewidth\n"
		"%d %d moveto %d 0 rlineto 0 %d rlineto %d 0 rlineto closepath stroke\n"
		"0.5 setlinewidth\n"
		"%d %d moveto %d %d lineto stroke\n"
		"%d %d moveto %d %d lineto stroke\n",
		w, h,
		left, top,
		left, top - 26, e_printer,
		left, top - 44, e_info,
		left, top - 62, e_date,
		left, top - 80,
		left, bottom, frame_w, frame_top - bottom, -frame_w,
		left, bottom, right, frame_top,
		left, frame_top, right, bottom);
	if (n < 0 || (size_t)n >= cap) {
		return -1;
	}

	/* Five grey patches (90% .. 10%) low inside the frame: a quick visual
	 * check that the raster path resolves grey levels, not just black text. */
	{
		static const char *const grey[] = { "0.90", "0.70", "0.50", "0.30", "0.10" };
		int px = left + 24;
		int py = bottom + 24;
		for (unsigned int i = 0; i < sizeof(grey) / sizeof(grey[0]); i++) {
			if (px + 56 > right - 10) {
				break;
			}
			n += snprintf(out + n, cap - (size_t)n,
			              "%s setgray %d %d 56 20 rectfill\n",
			              grey[i], px, py);
			px += 66;
			if ((size_t)n >= cap) {
				return -1;
			}
		}
	}

	n += snprintf(out + n, cap - (size_t)n,
		"0 setgray\n"
		"/Helvetica findfont 9 scalefont setfont\n"
		"%d %d moveto (Martis Print test page) show\n"
		"showpage\n"
		"%%%%EOF\n",
		left, bottom - 16);
	if (n < 0 || (size_t)n >= cap) {
		return -1;
	}
	return n;
}

static int test_print_pending(void)
{
	if (access(TEST_TRIGGER, F_OK) != 0) {
		return 0;
	}
	unlink(TEST_TRIGGER);

	char ps[4096];
	int len = build_test_page(ps, sizeof(ps));
	if (len <= 0) {
		syslog(LOG_WARNING, "test print: could not build the test page");
		return 0;
	}

	char path[] = "/tmp/martis-test-XXXXXX";
	int fd = mkstemp(path);
	if (fd < 0) {
		syslog(LOG_WARNING, "test print: mkstemp failed: %s", strerror(errno));
		return 0;
	}
	unlink(path);                        /* anonymous inode: vanishes on close */
	size_t done = 0;
	while (done < (size_t)len) {
		ssize_t wr = write(fd, ps + done, (size_t)len - done);
		if (wr <= 0) {
			syslog(LOG_WARNING, "test print: write failed: %s",
			       strerror(errno));
			close(fd);
			return 0;
		}
		done += (size_t)wr;
	}
	if (lseek(fd, 0, SEEK_SET) != 0) {
		syslog(LOG_WARNING, "test print: lseek failed: %s", strerror(errno));
		close(fd);
		return 0;
	}
	if (pj_submit_fd(fd, "ps", (size_t)len) != 0) {
		close(fd);
		syslog(LOG_WARNING, "test print: print queue is full");
		return 0;
	}
	syslog(LOG_INFO, "test page queued (%d bytes)", len);
	return 1;
}

static void usage(const char *p)
{
	fprintf(stderr,
	        "Usage: %s [-o status_file] [-i interval] [-H snmp_host] [-f]\n"
	        "          [-p port] [-D device] [-m mode] [-y type] [-c color]\n"
	        "          [-R 0|1] [-r res] [-P paper] [-x encoder] [-G gs] [-B 0|1]\n"
	        "          [-T workers] [-A 0|1] [-I ipp_port] [-n name] [-M model]\n"
	        "          [-W \"ips\"] [-U uuid] [-l location]\n"
	        "  -o  path to JSON status file (default /var/run/martis-print/status.json)\n"
	        "  -i  polling interval seconds (default 15)\n"
	        "  -H  SNMP host for chip-equipped printers (enables snmp backend)\n"
	        "  -f  fork into background (default: run in foreground)\n"
	        "  -p  TCP port for the raw print service, 0 disables it (default 9100)\n"
	        "  -D  printer device node (default /dev/usb/lp0)\n"
	        "  -m  pipeline mode: auto | raw | xqx (default auto)\n"
	        "  -y  printer type (what the printer speaks):\n"
	        "      auto   ask the printer: read its IEEE 1284 device ID (CMD field)\n"
	        "             and pick a type from it; falls back to xqx when the\n"
	        "             printer reports nothing usable\n"
	        "      -- host-based printers: no PDL, rasterised and encoded on the host\n"
	        "      xqx    HP XQX      LaserJet M1005/M1120/M1132/M1136, P1005-P2014, M1212nf\n"
	        "      zjs    ZjStream -z0 Minolta magicolor 2200/2300/2430, LJ 1000/1005\n"
	        "      zjs-z1 ZjStream -z1 LaserJet 1018/1020/1022/P2035/M1319\n"
	        "      zjs-z2 ZjStream -z2 LaserJet Pro P1102/P1566/P1606dn\n"
	        "      zjs-z3 ZjStream -z3 LaserJet Pro CP1025nw (colour)\n"
	        "      hp     ZjStream    Color LaserJet 1600/2600n/CP1215\n"
	        "      qpdl   QPDL -z0    Samsung CLP-300, CLX-2160/3160, Phaser 6110\n"
	        "      qpdl-z1 QPDL -z1   Samsung CLP-600\n"
	        "      qpdl-z2 QPDL -z2   Samsung CLP-310/315/325/610, CLX-3175\n"
	        "      qpdl-z3 QPDL -z3   Samsung CLP-365/620\n"
	        "      slx    SLX         Lexmark C500\n"
	        "      lava   LAVA -z0    KM magicolor 2490MF/2530DL, Phaser 6115MFP\n"
	        "      lava-z1 LAVA -z1   KM magicolor 2480MF\n"
	        "      lava-z2 LAVA -z2   KM magicolor 1600W/1680/1690/4690, Oki C110\n"
	        "      hbpl2  HBPL2       Dell 1355/C1765, Epson AcuLaser, Fuji Xerox\n"
	        "      hiperc Hiperc      Oki C301..C5800, Olivetti d-Color\n"
	        "      oak    OAK -z0     HP Color LaserJet 1500\n"
	        "      oak-z1 OAK -z1     Kyocera KM-1635/2035 (rotated 90 deg)\n"
	        "      brlaser Brother HBP: HL-2130/2140/2220/2230/2240/2260\n"
	        "             (host based, i.e. CMD:PJL,HBP - GDI engines with no\n"
	        "              page language at all). The HL-2250DN/2270DW/2280DW\n"
	        "              have real PCL6 and belong on 'pcl6' instead\n"
	        "      spl    SPL         Samsung SCX-4x21S/4200/4500 mono lasers\n"
	        "             (SpliX; the model dialect comes from -Y, see below)\n"
	        "      -- standard languages: Ghostscript writes them, no encoder\n"
	        "      pcl5   PCL5  - LaserJet III era, 300 dpi ceiling\n"
	        "      pcl5e  PCL5e - LaserJet 4 and later, 600 dpi\n"
	        "      pcl5c  PCL5c - colour PCL5 (Color LaserJet 5)\n"
	        "      pcl6   PCL XL / PCL6, monochrome\n"
	        "      pcl6c  PCL XL / PCL6, colour\n"
	        "      ps     PostScript - PS passes through, PDF is converted\n"
	        "      -- printers Ghostscript drives natively, still no encoder\n"
	        "      hl1250 Brother HL-1050/1070/1250/1270N (forced 1200x600)\n"
	        "      hl1240 Brother HL-1030/1240 (forced 600x600)\n"
	        "      legacy any other device gs knows: dot-matrix, older DeskJet/\n"
	        "             BJC inkjets, HL-720/730, Lexmark 3200; the device is\n"
	        "             named by -L and must exist in the shipped device table\n"
	        "  -c  colour engine: auto (from the type and the device ID) | 1 | 0\n"
	        "      (default auto). Host-based printers take bitcmyk when colour.\n"
	        "  -R  1 = render PS/PDF with Ghostscript, 0 = byte passthrough (default 1)\n"
	        "  -A  1 = accept unrecognised IPP documents and pass them to the printer\n"
	        "      unchanged; 0 = reject them with document-format-error (default 0).\n"
	        "      Special environments only: turns the IPP port into a second raw\n"
	        "      9100 port for arbitrary binary data. No effect when -m xqx.\n"
	        "  -W  client whitelist for -A 1: comma/space separated IPv4/IPv6 addresses\n"
	        "      or CIDR prefixes (e.g. \"192.168.1.50,192.168.1.0/24\"). Only these\n"
	        "      clients may have unknown documents passed through; empty allows\n"
	        "      nobody. Recognised formats are not restricted by this list.\n"
	        "  -B  1 = rebind usblp automatically after a scan, 0 = off (default 1)\n"
	        "  -r  raster resolution for rendering (default 600x600)\n"
	        "  -P  paper name passed to gs/encoder (default A4)\n"
	        "  -E  path to the IEEE 1284 device ID file\n"
	        "      (default /sys/class/usbmisc/lp<N>/device/ieee1284_id,\n"
	        "       derived from the -D device node)\n"
	        "  -x  path to the encoder binary, overriding the type's default\n"
	        "      (/usr/bin/<encoder>)\n"
	        "  -Y  SPL model description (PPD) for type spl: a bare file name is\n"
	        "      looked up in /usr/share/martis-print/spl, an absolute path is\n"
	        "      used as given (default scx4521f.ppd = SCX-4x21S series)\n"
	        "  -L  gs device name for type legacy, e.g. epson, cdj850, okiibm\n"
	        "      (default epson; the allowed names, their fixed raster grid and\n"
	        "       colour capability live in\n"
	        "       /usr/share/martis-print/legacy/devices.tsv)\n"
	        "  -G  path to Ghostscript (default /usr/bin/gs)\n"
	        "  -K  printable-area margin in mm off EACH side of the sheet,\n"
	        "      \"5\" = 5 mm on all four edges, \"5,8\" = 5 mm left/right\n"
	        "      and 8 mm top/bottom, 0 = use the whole sheet (default 0).\n"
	        "      -sPAPERSIZE still names the tray sheet; this shrinks the\n"
	        "      canvas gs draws into, so -dFitPage keeps every glyph inside\n"
	        "      what the engine can actually reach.\n"
	        "  -T  parallel page encoders for PS/PDF: 0 = auto (one per physical\n"
	        "      core, capped by free RAM and /tmp), 1 = single-process pipeline,\n"
	        "      2..8 = explicit count (still capped by memory)\n"
	        "  -I  TCP port for the IPP/AirPrint service, 0 disables it (default 631)\n"
	        "  -n  printer-name shown in the iOS/macOS print dialog\n"
	        "  -M  printer-make-and-model\n"
	        "  -U  printer-uuid advertised over IPP and mDNS\n"
	        "  -l  printer-location\n",
	        p);
}

int main(int argc, char **argv)
{
	const char *status_file = "/var/run/martis-print/status.json";
	int interval = 15;
	int fork_daemon = 0;
	int ipp_port = 631;
	const char *ipp_name = "Martis Print";
	const char *ipp_model = "HP LaserJet M1005";
	const char *ipp_uuid = "";
	const char *ipp_loc = "OpenWrt";
	const char *ipp_accept_ips = "";
	const char *devid_path = "";
	int usb_guard = 1;
	int opt;

	pj_config_t pjcfg = {
		.dev      = "/dev/usb/lp0",
		.port     = 9100,
		.mode     = "auto",
		.pdl      = "xqx",
		.color    = -1,
		.color_hint = -1,
		.render   = 1,
		.accept_unknown = 0,
		.res      = "600x600",
		.paper    = "A4",
		.encoder  = NULL,
		.spl_ppd  = NULL,
		.legacy_dev = NULL,
		.gs       = "/usr/bin/gs",
		.threads  = 0,
		.margin_x = 0,
		.margin_y = 0,
	};

	while ((opt = getopt(argc, argv, "o:i:H:fp:D:m:y:c:R:r:P:x:Y:G:I:n:M:U:l:B:T:E:L:K:A:W:h")) != -1) {
		switch (opt) {
		case 'o': status_file = optarg; break;
		case 'i': interval = atoi(optarg); break;
		case 'H': setenv("PRINTER_SNMP_HOST", optarg, 1); break;
		case 'f': fork_daemon = 1; break;
		case 'p': pjcfg.port = atoi(optarg); break;
		case 'D': pjcfg.dev = optarg; break;
		case 'm': pjcfg.mode = optarg; break;
		case 'y': pjcfg.pdl = optarg; break;
		case 'c':
			if (!strcmp(optarg, "auto")) {
				pjcfg.color = -1;
			} else {
				pjcfg.color = atoi(optarg) ? 1 : 0;
			}
			break;
		case 'R': pjcfg.render = atoi(optarg) ? 1 : 0; break;
		case 'A': pjcfg.accept_unknown = atoi(optarg) ? 1 : 0; break;
		case 'W': ipp_accept_ips = optarg; break;
		case 'r': pjcfg.res = optarg; break;
		case 'P': pjcfg.paper = optarg; break;
		case 'x': pjcfg.encoder = optarg; break;
		case 'Y': pjcfg.spl_ppd = optarg; break;
		case 'L': pjcfg.legacy_dev = optarg; break;
		case 'G': pjcfg.gs = optarg; break;
		case 'B': usb_guard = atoi(optarg) ? 1 : 0; break;
		case 'T': pjcfg.threads = atoi(optarg); break;
		case 'K': {
			/* "5" (both axes) or "5,8" (x,y). Millimetres off each side. */
			char *end = NULL;
			double v = strtod(optarg, &end);
			pjcfg.margin_x = v;
			pjcfg.margin_y = (end && *end == ',') ? strtod(end + 1, NULL) : v;
			break;
		}
		case 'I': ipp_port = atoi(optarg); break;
		case 'n': ipp_name = optarg; break;
		case 'M': ipp_model = optarg; break;
		case 'U': ipp_uuid = optarg; break;
		case 'l': ipp_loc = optarg; break;
		case 'E': devid_path = optarg; break;
		default:  usage(argv[0]); return 1;
		}
	}
	if (interval < 1) {
		interval = 1;
	}

	/* Locate + read the printer's own device ID before anything else, so the
	 * very first status snapshot already carries the right answer for
	 * print.type=auto (the LuCI page shows it before the user picks). */
	if (devid_path && *devid_path) {
		snprintf(g_devid_path, sizeof(g_devid_path), "%s", devid_path);
	} else if (devid_path_for(pjcfg.dev, g_devid_path,
	                          sizeof(g_devid_path)) != 0) {
		g_devid_path[0] = '\0';
	}
	refresh_devid();

	/* Say it in the log as well as in status.json: whoever debugs "it
	 * prints nothing" starts with the log, and "unknown type" is a
	 * misleading answer when the truth is "this protocol needs a
	 * conversation we cannot have". */
	if (g_devid_unsupported_type) {
		syslog(LOG_WARNING,
		        "printer reports %s: this protocol needs bidirectional USB "
		        "and is not supported by this build; jobs will not print "
		        "correctly (see Canon-CAPT-支持评估.md)",
		        g_devid_unsupported_type);
	}

	g_pdl_requested = pjcfg.pdl ? pjcfg.pdl : "xqx";
	if (!strcmp(g_pdl_requested, "auto")) {
		if (g_devid_suggest) {
			snprintf(g_pdl_resolved, sizeof(g_pdl_resolved), "%s",
			         g_devid_suggest);
		} else {
			snprintf(g_pdl_resolved, sizeof(g_pdl_resolved), "xqx");
		}
	} else {
		snprintf(g_pdl_resolved, sizeof(g_pdl_resolved), "%s",
		         g_pdl_requested);
	}
	pjcfg.pdl = g_pdl_resolved;

	/* The device ID also answers "is the engine colour?" for the families
	 * that ship both (ZjStream, PCL, PS). -1 keeps the type's own answer. */
	if (g_devid_state == 0) {
		pjcfg.color_hint = devid_colour_hint(&g_devid, NULL);
	}

	/* Remember what we advertise (status.json mirrors it for the UI). */
	snprintf(g_ipp_name, sizeof(g_ipp_name), "%s", ipp_name ? ipp_name : "");
	snprintf(g_ipp_model, sizeof(g_ipp_model), "%s", ipp_model ? ipp_model : "");
	g_ipp_port = ipp_port;

	cons_register_builtins();

	printer_status_t printers[MAX_PRINTERS];

	if (fork_daemon) {
		if (do_fork() != 0) {
			return 1;
		}
	}

	openlog("martis-print", LOG_PID, LOG_DAEMON);
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGPIPE, SIG_IGN);       /* a vanished client must not kill us */

	if (!strcmp(g_pdl_requested, "auto")) {
		if (g_devid_suggest) {
			syslog(LOG_INFO,
			       "printer type auto -> %s (device ID MFG:%s MDL:%s CMD:%s)",
			       g_pdl_resolved, g_devid.mfg, g_devid.mdl, g_devid.cmd);
		} else {
			syslog(LOG_WARNING, "printer type auto: %s; using xqx",
			       g_devid_state == -1
			       ? "no IEEE 1284 device ID (printer off or not usblp)"
			       : "device ID lists no usable page language");
		}
	}

	if (pj_init(&pjcfg) != 0) {
		syslog(LOG_WARNING, "9100 listener not started (port %d)", pjcfg.port);
	} else if (pjcfg.port > 0) {
		syslog(LOG_INFO, "9100 listener on port %d, device %s, mode %s",
		       pjcfg.port, pjcfg.dev, pjcfg.mode);
		syslog(LOG_INFO, "printer type %s, render %s at %s, %d page encoder(s)",
		       pj_pdl(), pj_render_enabled() ? "on" : "off", pj_res(),
		       pj_worker_count());
		if (pj_accept_unknown()) {
			syslog(LOG_NOTICE, "IPP accepts unknown documents from "
			       "whitelisted clients only and passes them straight "
			       "to the printer (ipp.accept_unknown=1, "
			       "accept_unknown_ips=\"%s\"%s)",
			       ipp_accept_ips ? ipp_accept_ips : "",
			       ipp_accept_ips && *ipp_accept_ips ? "" :
			       " - empty means nobody");
		}
		if (pj_spl_ppd()[0]) {
			syslog(LOG_INFO, "SPL model description %s", pj_spl_ppd());
		}
		if (pj_legacy_dev()[0]) {
			syslog(LOG_INFO, "gs device for type legacy: %s",
			       pj_legacy_dev());
		}
	}

	/* Publish an "initializing" snapshot immediately, so the UI never shows
	 * stale or blank data before the first real probe. It has to come after
	 * pj_init(): that is where the printer type and the resolution are
	 * resolved (and clamped), and a snapshot with an empty printer_type
	 * made the settings page report "unknown type" for a second. */
	write_json(status_file, printers, 0, time(NULL), "initializing", "",
	           0, "", 0, 0, "");

	ipp_config_t ippcfg = {
		.port     = ipp_port,
		.name     = ipp_name,
		.model    = ipp_model,
		.uuid     = ipp_uuid,
		.location = ipp_loc,
		.res      = pj_res(),       /* already clamped by the printer type */
		.paper    = pjcfg.paper,
		.accept_unknown_ips = ipp_accept_ips,
		.dev_state = ps_lp_state,
	};
	if (ipp_port > 0 && ipp_init(&ippcfg) != 0) {
		syslog(LOG_WARNING, "IPP listener not started (port %d)", ipp_port);
	}

	size_t cnt = 0;
	const char *state = "initializing";
	const char *err = "";

	unlink(TEST_TRIGGER);        /* drop a stale request from before a restart */

	while (g_running) {
		/* A SANE/eSCL scan unplugs usblp from the printer interface; put it
		 * back so printing keeps working without a replug. Only while no
		 * print job owns the device (a rebind would abort the transfer). */
		if (usb_guard && !pj_active()) {
			usblp_rebind(pjcfg.dev);
		}

		/* Probe the bus only while no job owns the USB node: enumerating
		 * (and opening) the printer mid-transfer would at best slow the job
		 * down and at worst make libusb report the device as busy. */
		if (!pj_active()) {
			int rc = find_printers(printers, MAX_PRINTERS);
			if (rc < 0) {
				/* Detection failure (libusb init / enumeration error):
				 * report it as an error state so the UI does not silently
				 * pretend the printer is merely disconnected. */
				state = "error";
				err = "libusb 初始化或设备枚举失败";
				cnt = 0;
			} else if (rc == 0) {
				/* Probed OK, nothing attached: printer off / unplugged. */
				state = "disconnected";
				err = "";
				cnt = 0;
			} else {
				state = "connected";
				err = "";
				cnt = (size_t)rc;
			}
		}

		/* Ask the engine directly (usblp LPGETSTATUS) while it is idle.
		 * Skipped during a job: the device is owned by the writer then,
		 * and "printing" already says everything worth saying. */
		if (!pj_active()) {
			g_lp_raw = lp_read_status(pjcfg.dev);
			const char *ls = lp_state_from(g_lp_raw);
			snprintf(g_lp_state, sizeof(g_lp_state), "%s", ls ? ls : "");
		} else {
			g_lp_raw = -1;
			g_lp_state[0] = '\0';
		}

		/* Keep the advertised capabilities in step with whatever is plugged
		 * in now (a swapped printer must show up in the UI, and the
		 * "suggested type" hint must not point at the previous model).
		 * This is a single small sysfs read, so it can run every cycle. */
		refresh_devid();

		unsigned int jtotal = 0, jfailed = 0;
		const char *jerr = "";
		pj_stats(&jtotal, &jfailed, &jerr);

		write_json(status_file, printers, cnt, time(NULL), state, err,
		           pj_active(), pj_active() ? pj_active_fmt() : "",
		           jtotal, jfailed, jerr);

		/* Sleep for one polling interval while still serving print jobs.
		 * Breaking out early on a job state change refreshes the status
		 * file promptly (e.g. "printing" appears within ~200 ms). */
		time_t until = time(NULL) + interval;
		for (;;) {
			if (!g_running) {
				break;
			}
			if (pj_poll(200)) {
				break;
			}
			ipp_poll(0);
			if (test_print_pending()) {
				break;
			}
			if (time(NULL) >= until) {
				break;
			}
		}
	}

	pj_shutdown();
	ipp_shutdown();
	closelog();
	return 0;
}
