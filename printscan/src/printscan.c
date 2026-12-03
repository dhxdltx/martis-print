/*
 * printscan - one-shot SANE scan to a BMP file, for the LuCI "test scan"
 * button and for scripted checks.
 *
 * Why a dedicated binary instead of scanimage:
 *   - OpenWrt's minimal libsane ships no scanimage(1) and no PNM/BMP tools;
 *   - the scan must stay entirely in RAM (tmpfs) and produce a format the
 *     browser can display without any extra codec;
 *   - a SANE scan resets the USB device and takes the printer interface away
 *     from usblp, so the tool has to put usblp back afterwards, otherwise
 *     printing silently dies until the next replug.
 *
 * Output: BMP (8-bit grayscale or 24-bit RGB), written to -o (default
 * /tmp/scans/scan.bmp). Progress/results are published as JSON in -S
 * (default /tmp/scans/state.json) so the web UI can poll a single file.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <sane/sane.h>

#define MAX_PIXELS_BYTES (48u * 1024u * 1024u)   /* 48 MB ceiling (tmpfs) */
#define SCAN_LOCK        "/var/run/martis-print/scan.lock"
#define BIND_PATH        "/sys/bus/usb/drivers/usblp/bind"

static const char *g_state_path = "/tmp/scans/state.json";

/* Create every parent directory of `path` (best effort). A missing
 * /tmp/scans would otherwise make both the state file and the BMP write fail
 * silently, and the UI would sit at "idle" with no explanation. */
static void mkdir_parents(const char *path)
{
	char buf[256];
	size_t n = strlen(path);
	if (n >= sizeof(buf)) {
		return;
	}
	memcpy(buf, path, n + 1);
	for (char *p = buf + 1; *p; p++) {
		if (*p == '/') {
			*p = '\0';
			mkdir(buf, 0755);
			*p = '/';
		}
	}
}

/* ------------------------------------------------------------------ */
/* state file (JSON, polled by the UI)                                 */
/* ------------------------------------------------------------------ */

/* hplip ships several scanner back-ends as proprietary x86-only binaries
 * (bb_marvell.so for the LaserJet M1005/M1120 family, bb_soap*.so, ...).
 * When the plugin matching this device is missing, libsane-hpaio gives up and
 * the caller only ever sees "Error during device I/O", which reads like a
 * cable fault and sends people chasing the wrong problem.  Notice the empty
 * plugin directory and say what is actually wrong. */
static const char *scan_backend_hint(void)
{
	static const char *dir = "/usr/share/hplip/scan/plugins";
	static char hint[256];
	struct dirent *e;
	DIR *d;
	int found = 0;

	d = opendir(dir);
	if (!d) {
		snprintf(hint, sizeof(hint),
		         "；hplip 扫描插件目录缺失（%s），当前 SANE 后端无法扫描", dir);
		return hint;
	}
	while ((e = readdir(d)) != NULL) {
		size_t l = strlen(e->d_name);
		if (l > 3 && strncmp(e->d_name, "bb_", 3) == 0 &&
		    strcmp(e->d_name + l - 3, ".so") == 0) {
			found = 1;
			break;
		}
	}
	closedir(d);
	if (found)
		return NULL;

	snprintf(hint, sizeof(hint),
	         "；原因：hplip 扫描插件缺失（%s 下没有任何 bb_*.so，"
	         "这类插件 HP 只提供 x86 二进制）", dir);
	return hint;
}

static void state_write(const char *status, const char *device,
                        const char *message, int width, int height,
                        int dpi, const char *out, long bytes, long ms)
{
	FILE *f = fopen(g_state_path, "w");
	if (!f) {
		return;
	}
	fprintf(f, "{\n");
	fprintf(f, "  \"status\": \"%s\",\n", status);
	fprintf(f, "  \"device\": \"%s\",\n", device ? device : "");
	fprintf(f, "  \"message\": \"%s\",\n", message ? message : "");
	fprintf(f, "  \"width\": %d,\n", width);
	fprintf(f, "  \"height\": %d,\n", height);
	fprintf(f, "  \"dpi\": %d,\n", dpi);
	fprintf(f, "  \"file\": \"%s\",\n", out ? out : "");
	fprintf(f, "  \"bytes\": %ld,\n", bytes);
	fprintf(f, "  \"elapsed_ms\": %ld,\n", ms);
	fprintf(f, "  \"updated\": %ld\n", (long)time(NULL));
	fprintf(f, "}\n");
	fclose(f);
}

/* Quote a string for the message field (client-visible errors only). */
static const char *short_msg(const char *s)
{
	return s ? s : "";
}

/* ------------------------------------------------------------------ */
/* usblp guard                                                         */
/* ------------------------------------------------------------------ */

/*
 * Rebind usblp to the first printer-class interface that has no driver.
 * Needed because hpmud (inside hpaio) resets the device, which detaches
 * usblp and removes /dev/usb/lp0 -> printing would stay broken.
 */
static int usblp_rebind(const char *dev)
{
	if (dev && access(dev, F_OK) == 0) {
		return 0;
	}
	DIR *d = opendir("/sys/bus/usb/devices");
	if (!d) {
		return -1;
	}
	char bindme[64] = "";
	struct dirent *e;
	while ((e = readdir(d)) != NULL) {
		if (!strchr(e->d_name, ':')) {
			continue;
		}
		char p[256], cls[8] = "";
		snprintf(p, sizeof(p), "/sys/bus/usb/devices/%s/bInterfaceClass", e->d_name);
		FILE *f = fopen(p, "r");
		if (f) {
			if (fgets(cls, sizeof(cls), f)) {
				char *nl = strchr(cls, '\n');
				if (nl) {
					*nl = '\0';
				}
			}
			fclose(f);
		}
		if (strcmp(cls, "07") != 0) {
			continue;
		}
		snprintf(p, sizeof(p), "/sys/bus/usb/devices/%s/driver", e->d_name);
		struct stat st;
		if (stat(p, &st) == 0) {
			continue;
		}
		snprintf(bindme, sizeof(bindme), "%s", e->d_name);
		break;
	}
	closedir(d);

	if (!bindme[0]) {
		return -1;
	}
	FILE *b = fopen(BIND_PATH, "w");
	if (!b) {
		return -1;
	}
	fprintf(b, "%s", bindme);
	fclose(b);
	for (int i = 0; i < 40; i++) {
		if (dev && access(dev, F_OK) == 0) {
			return 0;
		}
		usleep(50000);
	}
	return -1;
}

/* ------------------------------------------------------------------ */
/* BMP writer                                                          */
/* ------------------------------------------------------------------ */

static void put_le16(FILE *f, unsigned v)
{
	fputc(v & 0xff, f);
	fputc((v >> 8) & 0xff, f);
}

static void put_le32(FILE *f, unsigned long v)
{
	fputc(v & 0xff, f);
	fputc((v >> 8) & 0xff, f);
	fputc((v >> 16) & 0xff, f);
	fputc((v >> 24) & 0xff, f);
}

/* Write a BMP. bpp is 8 (gray, palette) or 24 (RGB). */
static int bmp_write(const char *path, const unsigned char *px,
                     unsigned width, unsigned height, int bpp)
{
	unsigned stride_src = (bpp == 8) ? width : width * 3;
	unsigned stride = ((bpp == 8 ? width : width * 3) + 3) & ~3u;
	unsigned long pixel_bytes = (unsigned long)stride * height;
	unsigned long off = 14 + 40 + (bpp == 8 ? 1024 : 0);

	FILE *f = fopen(path, "wb");
	if (!f) {
		return -1;
	}
	/* BITMAPFILEHEADER */
	fputc('B', f);
	fputc('M', f);
	put_le32(f, off + pixel_bytes);
	put_le32(f, 0);
	put_le32(f, off);
	/* BITMAPINFOHEADER */
	put_le32(f, 40);
	put_le32(f, width);
	put_le32(f, height);
	put_le16(f, 1);
	put_le16(f, bpp);
	put_le32(f, 0);                 /* BI_RGB */
	put_le32(f, pixel_bytes);
	put_le32(f, 2835);              /* ~72 dpi */
	put_le32(f, 2835);
	put_le32(f, bpp == 8 ? 256 : 0);
	put_le32(f, bpp == 8 ? 256 : 0);

	if (bpp == 8) {
		for (int i = 0; i < 256; i++) {
			fputc(i, f); fputc(i, f); fputc(i, f); fputc(0, f);
		}
	}

	unsigned char pad[3] = { 0, 0, 0 };
	/* BMP rows are stored bottom-up. */
	for (int y = (int)height - 1; y >= 0; y--) {
		const unsigned char *row = px + (unsigned long)y * stride_src;
		if (bpp == 24) {
			for (unsigned x = 0; x < width; x++) {
				fputc(row[x * 3 + 2], f);   /* B */
				fputc(row[x * 3 + 1], f);   /* G */
				fputc(row[x * 3 + 0], f);   /* R */
			}
		} else {
			fwrite(row, 1, width, f);
		}
		unsigned used = (bpp == 24) ? width * 3 : width;
		if (stride > used) {
			fwrite(pad, 1, stride - used, f);
		}
	}
	int err = ferror(f);
	fclose(f);
	return err ? -1 : 0;
}

/* ------------------------------------------------------------------ */
/* SANE helpers                                                        */
/* ------------------------------------------------------------------ */

static void set_int_opt(SANE_Handle h, const char *name, SANE_Int value)
{
	const SANE_Option_Descriptor *d;
	int i;
	for (i = 0; (d = sane_get_option_descriptor(h, i)) != NULL; i++) {
		if (!d->name || strcmp(d->name, name) != 0) {
			continue;
		}
		if (!SANE_OPTION_IS_ACTIVE(d->cap) || !SANE_OPTION_IS_SETTABLE(d->cap)) {
			return;
		}
		if (d->type != SANE_TYPE_INT && d->type != SANE_TYPE_FIXED) {
			return;
		}
		SANE_Int v = value;
		SANE_Status s = sane_control_option(h, i, SANE_ACTION_SET_VALUE, &v, NULL);
		if (s != SANE_STATUS_GOOD) {
			fprintf(stderr, "printscan: %s=%d rejected (%s)\n",
			        name, value, sane_strstatus(s));
		}
		return;
	}
}

static void set_str_opt(SANE_Handle h, const char *name, const char *value)
{
	const SANE_Option_Descriptor *d;
	int i;
	for (i = 0; (d = sane_get_option_descriptor(h, i)) != NULL; i++) {
		if (!d->name || strcmp(d->name, name) != 0) {
			continue;
		}
		if (!SANE_OPTION_IS_ACTIVE(d->cap) || !SANE_OPTION_IS_SETTABLE(d->cap)) {
			return;
		}
		if (d->type != SANE_TYPE_STRING) {
			return;
		}
		char buf[64];
		snprintf(buf, sizeof(buf), "%s", value);
		if (d->size > 0 && (size_t)d->size < strlen(buf) + 1) {
			return;
		}
		sane_control_option(h, i, SANE_ACTION_SET_VALUE, buf, NULL);
		return;
	}
}

/* Pick an explicit device (-d) or the first one SANE reports. */
int main(int argc, char **argv)
{
	const char *out_path = "/tmp/scans/scan.bmp";
	const char *want_dev = "";
	const char *mode = "gray";
	const char *source = "";
	const char *lock_dev = "/dev/usb/lp0";
	int dpi = 200;
	int timeout = 120;
	int opt;

	while ((opt = getopt(argc, argv, "o:d:r:m:s:t:S:B:h")) != -1) {
		switch (opt) {
		case 'o': out_path = optarg; break;
		case 'd': want_dev = optarg; break;
		case 'r': dpi = atoi(optarg); break;
		case 'm': mode = optarg; break;
		case 's': source = optarg; break;
		case 't': timeout = atoi(optarg); break;
		case 'S': g_state_path = optarg; break;
		case 'B': lock_dev = optarg; break;
		default:
			fprintf(stderr,
			        "Usage: %s [-o out.bmp] [-d sane_device] [-r dpi]\n"
			        "          [-m gray|color] [-s source] [-t seconds]\n"
			        "          [-S state.json] [-B printer_node]\n", argv[0]);
			return 2;
		}
	}
	if (dpi < 75)  dpi = 75;
	if (dpi > 600) dpi = 600;
	if (timeout < 10) timeout = 10;

	long t0 = (long)time(NULL);

	/* Both artefacts live in tmpfs; make sure the directories exist. */
	mkdir_parents(out_path);
	mkdir_parents(g_state_path);

	/* Block the martis-print's usblp watchdog while we own the device. */
	mkdir("/var/run/martis-print", 0755);
	FILE *lk = fopen(SCAN_LOCK, "w");
	if (lk) {
		fprintf(lk, "%d\n", (int)getpid());
		fclose(lk);
	}

	state_write("running", "", "正在枚举扫描设备…", 0, 0, dpi, "", 0, 0);

	SANE_Status st = sane_init(NULL, NULL);
	if (st != SANE_STATUS_GOOD) {
		state_write("error", "", "SANE 初始化失败", 0, 0, dpi, "", 0, 0);
		fprintf(stderr, "printscan: sane_init: %s\n", sane_strstatus(st));
		unlink(SCAN_LOCK);
		return 1;
	}

	SANE_Device const **devs = NULL;
	st = sane_get_devices(&devs, SANE_FALSE);
	if (st != SANE_STATUS_GOOD) {
		char m[160];
		snprintf(m, sizeof(m), "枚举扫描设备失败：%s", sane_strstatus(st));
		state_write("error", "", m, 0, 0, dpi, "", 0, 0);
		sane_exit();
		unlink(SCAN_LOCK);
		return 1;
	}

	/* Open the first device that actually works, not simply devs[0].
	 * hpaio keeps advertising this M1005 even though it can never open it on
	 * MIPS (its Marvell scan plugin only ships for x86/ARM), and hpaio can be
	 * listed before the hpljm1005 entry that does work. Walking the list means
	 * whichever backend can really drive the hardware wins, and no /etc/sane.d
	 * surgery is needed to silence the broken one. */
	SANE_Handle h = NULL;
	const char *name = NULL;
	const char *want = (want_dev && *want_dev) ? want_dev : NULL;
	SANE_Status last = SANE_STATUS_GOOD;
	int tried = 0;

	for (int i = 0; devs[i]; i++) {
		if (want && strcmp(devs[i]->name, want) != 0) {
			continue;
		}
		tried++;
		st = sane_open(devs[i]->name, &h);
		if (st == SANE_STATUS_GOOD) {
			name = devs[i]->name;
			break;
		}
		h = NULL;
		last = st;
		fprintf(stderr, "printscan: skip %s: %s\n", devs[i]->name,
		        sane_strstatus(st));
		/* a failed open on this hardware may have reset the USB device */
		usblp_rebind(lock_dev);
	}

	if (!name) {
		if (!tried) {
			state_write("error", want_dev,
			            "未找到可用的扫描设备（SANE 后端可能未安装或设备被打印占用）",
			            0, 0, dpi, "", 0, 0);
		} else {
			char m[512];
			const char *hint = scan_backend_hint();
			snprintf(m, sizeof(m), "打开扫描设备失败：%s%s",
			         sane_strstatus(last), hint ? hint : "");
			state_write("error", want_dev, m, 0, 0, dpi, "", 0, 0);
			fprintf(stderr, "printscan: sane_open: %s%s\n",
			        sane_strstatus(last), hint ? hint : "");
		}
		sane_exit();
		unlink(SCAN_LOCK);
		return 1;
	}

	set_int_opt(h, "resolution", dpi);
	if (source && *source) {
		set_str_opt(h, "source", source);
	}
	/* "Color"/"Gray" is the SANE mode vocabulary used by hpaio and most
	 * flatbed backends; ignored silently when the device has no such option. */
	set_str_opt(h, "mode", (strcmp(mode, "color") == 0) ? "Color" : "Gray");

	SANE_Parameters parm;
	memset(&parm, 0, sizeof(parm));
	st = sane_get_parameters(h, &parm);
	if (st != SANE_STATUS_GOOD) {
		char m[200];
		snprintf(m, sizeof(m), "读取扫描参数失败：%s", sane_strstatus(st));
		state_write("error", name, m, 0, 0, dpi, "", 0, 0);
		sane_cancel(h);
		sane_close(h);
		sane_exit();
		usblp_rebind(lock_dev);
		unlink(SCAN_LOCK);
		return 1;
	}

	if (parm.format != SANE_FRAME_GRAY && parm.format != SANE_FRAME_RGB) {
		state_write("error", name,
		            "设备返回了不支持的帧格式（仅支持 8 位灰度 / RGB）",
		            0, 0, dpi, "", 0, 0);
		sane_cancel(h);
		sane_close(h);
		sane_exit();
		usblp_rebind(lock_dev);
		unlink(SCAN_LOCK);
		return 1;
	}
	if (parm.depth != 8) {
		state_write("error", name,
		            "设备返回的位深不是 8 位，无法直接转换为 BMP",
		            0, 0, dpi, "", 0, 0);
		sane_cancel(h);
		sane_close(h);
		sane_exit();
		usblp_rebind(lock_dev);
		unlink(SCAN_LOCK);
		return 1;
	}

	unsigned bpl = parm.bytes_per_line;
	if (bpl == 0) {
		bpl = parm.pixels_per_line * (parm.format == SANE_FRAME_RGB ? 3 : 1);
	}

	unsigned char *img = malloc(MAX_PIXELS_BYTES);
	if (!img) {
		state_write("error", name, "内存不足（tmpfs 无法容纳扫描缓冲）",
		            0, 0, dpi, "", 0, 0);
		sane_cancel(h);
		sane_close(h);
		sane_exit();
		usblp_rebind(lock_dev);
		unlink(SCAN_LOCK);
		return 1;
	}

	state_write("running", name, "正在扫描…", 0, 0, dpi, "", 0, 0);

	st = sane_start(h);
	if (st != SANE_STATUS_GOOD) {
		char m[200];
		snprintf(m, sizeof(m), "启动扫描失败：%s", sane_strstatus(st));
		state_write("error", name, m, 0, 0, dpi, "", 0, 0);
		free(img);
		sane_cancel(h);
		sane_close(h);
		sane_exit();
		usblp_rebind(lock_dev);
		unlink(SCAN_LOCK);
		return 1;
	}

	/* SANE only promises real frame geometry once the scan has started.
	 * hpljm1005 is a case in point: it learns the line width from the first
	 * data packet, so asking before sane_start() reports bytes_per_line == 0
	 * (and pixels_per_line == 0), which used to make a perfectly good scan
	 * look like "the device returned no image data". */
	st = sane_get_parameters(h, &parm);
	if (st == SANE_STATUS_GOOD) {
		bpl = parm.bytes_per_line;
		if (bpl == 0) {
			bpl = parm.pixels_per_line *
			      (parm.format == SANE_FRAME_RGB ? 3 : 1);
		}
	}

	size_t used = 0;
	int overflow = 0;
	long deadline = t0 + timeout;
	for (;;) {
		if (time(NULL) > deadline) {
			overflow = 1;
			break;
		}
		SANE_Byte buf[8192];
		SANE_Int got = 0;
		st = sane_read(h, buf, sizeof(buf), &got);
		if (st == SANE_STATUS_GOOD) {
			if (used + (size_t)got > MAX_PIXELS_BYTES) {
				overflow = 1;
				break;
			}
			memcpy(img + used, buf, (size_t)got);
			used += (size_t)got;
		} else if (st == SANE_STATUS_EOF) {
			break;
		} else {
			char m[200];
			snprintf(m, sizeof(m), "读取扫描数据失败：%s", sane_strstatus(st));
			state_write("error", name, m, 0, 0, dpi, "", 0, 0);
			free(img);
			sane_cancel(h);
			sane_close(h);
			sane_exit();
			usblp_rebind(lock_dev);
			unlink(SCAN_LOCK);
			return 1;
		}
	}

	sane_cancel(h);
	sane_close(h);
	sane_exit();

	/* Hand the printer interface back to usblp: hpmud's USB reset dropped it,
	 * and without this a scan would kill printing. */
	usblp_rebind(lock_dev);
	unlink(SCAN_LOCK);

	if (overflow) {
		state_write("error", name,
		            "扫描数据超过内存上限或超时（请降低分辨率）",
		            0, 0, dpi, "", (long)used, (long)(time(NULL) - t0) * 1000);
		free(img);
		return 1;
	}
	if (used == 0 || bpl == 0) {
		state_write("error", name, "设备没有返回任何图像数据",
		            0, 0, dpi, "", 0, (long)(time(NULL) - t0) * 1000);
		free(img);
		return 1;
	}

	unsigned height = (unsigned)(used / bpl);
	unsigned width = parm.pixels_per_line;
	int bpp = (parm.format == SANE_FRAME_RGB) ? 24 : 8;

	if (bmp_write(out_path, img, width, height, bpp) != 0) {
		state_write("error", name, "写入 BMP 失败（/tmp 空间不足？）",
		            (int)width, (int)height, dpi, out_path, 0,
		            (long)(time(NULL) - t0) * 1000);
		free(img);
		return 1;
	}
	free(img);

	struct stat sb;
	long bytes = (stat(out_path, &sb) == 0) ? (long)sb.st_size : 0;
	long ms = (long)(time(NULL) - t0) * 1000;
	state_write("done", name, "扫描完成", (int)width, (int)height, dpi,
	            out_path, bytes, ms);
	fprintf(stderr, "printscan: OK %ux%u %ddpi %ld bytes in %ld ms\n",
	        width, height, dpi, bytes, ms);
	(void)short_msg;
	return 0;
}
