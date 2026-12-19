/*
 * pjpipe.c - page-parallel render/encode pipeline for PS/PDF print jobs.
 *
 * Why this exists
 * ---------------
 * The classic pipeline is a shell one-liner:
 *
 *      gs ... -sOutputFile=- file.pdf | foo2xqx -r600x600 > /dev/usb/lp0
 *
 * Both stages are single threaded, and because foo2xqx buffers a whole page
 * before it starts encoding, the two stages barely overlap. Measured on an
 * MT7621 (2 cores / 4 threads, 880 MHz) for a plain A4 text page at 600 dpi:
 *
 *      gs            1.0 s startup + 0.2..0.5 s per page
 *      foo2xqx       1.6 s per page (JBIG arithmetic coding, the hot spot)
 *      pipeline      3.3 s per page -> almost no overlap
 *
 * So the encoder is the stage worth splitting, and it splits cleanly *per
 * page*: the pages of one document are independent as long as the assembler
 * hands them to the printer in order and wraps them into one job frame.
 *
 * Design
 * ------
 *   - Ghostscript keeps running as a single process. Its ~1 s startup costs
 *     more than the 0.2..0.5 s it needs per page, so splitting it into page
 *     ranges would be a net loss (measured, not assumed).
 *   - The splitter thread cuts the PBM stream at page boundaries (P4
 *     headers), spools one page into an anonymous temp file and starts
 *     `foo2xqx -F` on it. At most one page is held in memory at a time, and
 *     the encoder reads a plain file, never a pipe that could fill up.
 *   - Up to `workers` encoders run at once (one per physical core, clamped by
 *     free RAM). Each writes its page fragment into an anonymous temp file,
 *     so a crash cannot leak files into /tmp.
 *   - The calling thread is the assembler: it writes the job frame, then the
 *     fragments in page order, and reaps children. Back pressure comes from
 *     two bounds - `workers` (CPU) and `window` (pages in flight) - so a slow
 *     printer throttles gs instead of filling tmpfs.
 *   - No fork happens while a mutex is held: a page encoder is released with
 *     a one-byte barrier *after* its pid has been published, so the assembler
 *     can always map a dying child back to its page.
 *
 * Every failure path reports a message the UI can show; if any of it fails
 * the caller falls back to the legacy single-process pipeline.
 */

#include "pjpipe.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PP_IOBUF       (64 * 1024)
/* Hard ceiling. Raised from 2 to 8 so the same binary scales from a 2-core
 * MT7621 to an 8-core ARM/x86 box; the effective count is always clamped by
 * the memory the device really has (see pjpipe_workers). */
#define PP_MAX_WORKERS 8
/* One encoder: the whole page PBM in memory (A4 at 600 dpi = 4.35 MB,
 * measured peak RSS 5.3 MB) plus its own JBIG working set. The page size
 * depends on the configured resolution, so it is computed, not guessed. */
#define PP_MEM_FIXED      (4L * 1024 * 1024)
/* Bytes that must stay free for gs (measured ~4 MB, allow more for image
 * heavy documents), the daemon and the rest of the system. */
#define PP_MEM_RESERVE    (32L * 1024 * 1024)
#define PP_POLL_US        10000
/* Sanity bound for one raster page: A4 at 1200 dpi is ~17 MB, everything
 * bigger means the PBM header was garbage and we must not spool for it. */
#define PP_PAGE_MAX    (48L * 1024 * 1024)

enum { PP_SPOOL = 1, PP_ENC, PP_DONE, PP_EMITTED, PP_FAILED };

struct pp_page {
	int   fd;               /* anonymous file with the encoded fragment */
	pid_t pid;              /* encoder process (0 = not started yet)    */
	int   state;
};

struct pp {
	const pjpipe_cfg_t *cfg;

	pthread_mutex_t mtx;
	pthread_cond_t  cv;
	pthread_t       thr;
	int             thr_on;

	struct pp_page *page;   /* 1-based, page[i] belongs to page number i */
	int  cap;
	int  nsplit;            /* pages handed to an encoder                */
	int  emitted;           /* pages already written to the printer      */
	int  encoding;          /* encoder children alive right now          */
	int  split_done;        /* splitter reached the end of the stream    */
	int  abort;
	pid_t gs_pid;
	int   pipe_rd;          /* gs stdout; -1 once the splitter closed it */
	char  err[192];
};

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static void set_err(struct pp *pp, const char *msg)
{
	if (!pp->err[0]) {
		snprintf(pp->err, sizeof(pp->err), "%s", msg);
	}
}

static void set_err2(struct pp *pp, const char *msg, int code)
{
	if (!pp->err[0]) {
		snprintf(pp->err, sizeof(pp->err), "%s（%d）", msg, code);
	}
}

static void set_cloexec(int fd)
{
	int fl = fcntl(fd, F_GETFD);
	if (fl >= 0) {
		fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
	}
}

/* An unlinked temp file: only referenced by fd, so it disappears with the
 * process even if the watchdog kills us. */
static int anon_file(void)
{
	char path[] = "/tmp/pjpage-XXXXXX";
	int fd = mkstemp(path);
	if (fd < 0) {
		return -1;
	}
	unlink(path);
	set_cloexec(fd);
	return fd;
}

static int write_all(int fd, const char *buf, size_t len)
{
	while (len > 0) {
		ssize_t n = write(fd, buf, len);
		if (n < 0) {
			if (errno == EINTR) {
				continue;
			}
			return -1;
		}
		buf += n;
		len -= (size_t)n;
	}
	return 0;
}

/* Copy a whole (already complete) fragment file to the printer. */
static int copy_file_to(int fd, int out)
{
	char buf[PP_IOBUF];
	if (lseek(fd, 0, SEEK_SET) < 0) {
		return -1;
	}
	for (;;) {
		ssize_t n = read(fd, buf, sizeof(buf));
		if (n < 0) {
			if (errno == EINTR) {
				continue;
			}
			return -1;
		}
		if (n == 0) {
			return 0;
		}
		if (write_all(out, buf, (size_t)n) != 0) {
			return -1;
		}
	}
}

/* ------------------------------------------------------------------ */
/* PBM stream parsing                                                  */
/* ------------------------------------------------------------------ */

static int pbm_int(FILE *in)
{
	int c, v = 0, n = 0;

	for (;;) {
		c = getc(in);
		if (c == EOF) {
			return -1;
		}
		if (c == '#') {
			while ((c = getc(in)) != EOF && c != '\n') {
				;
			}
			continue;
		}
		if (isspace(c)) {
			continue;
		}
		break;
	}
	while (c >= '0' && c <= '9') {
		if (++n > 9) {
			return -1;
		}
		v = v * 10 + (c - '0');
		c = getc(in);
	}
	if (n == 0) {
		return -1;
	}
	if (c != EOF) {
		ungetc(c, in);
	}
	return v;
}

/*
 * Parse the header of the next page: "P4", optional "#" comments, width,
 * height, one whitespace byte. gs emits exactly this for -sDEVICE=pbmraw,
 * including a copyright comment line.
 *
 * Returns 1 on success, 0 on clean EOF, -1 on malformed input.
 */
static int pbm_page_header(FILE *in, int *w, int *h)
{
	int c = getc(in);
	if (c == EOF) {
		return 0;
	}
	if (c != 'P') {
		return -1;
	}
	if (getc(in) != '4') {
		return -1;              /* pbmraw is always P4 */
	}
	int wi = pbm_int(in);
	int hi = pbm_int(in);
	if (wi <= 0 || hi <= 0) {
		return -1;
	}
	if (getc(in) == EOF) {
		return -1;              /* the separator byte is mandatory */
	}
	*w = wi;
	*h = hi;
	return 1;
}

/* ------------------------------------------------------------------ */
/* child processes                                                     */
/* ------------------------------------------------------------------ */

/* Same as child_fds(), but for the job source rather than a page fragment.
 *
 * A page fragment is a private temp file that must be rewound to 0.  The job
 * source is not: the IPP endpoint spools the document behind its own envelope
 * (8-byte header + attribute groups + end-of-attributes tag), so the first
 * document byte sits at src_off.  Rewinding to 0 there makes gs read the IPP
 * envelope as PostScript, which produces no PBM at all and surfaces as
 * "渲染输出不是有效的 PBM 数据" -- a raw 9100 job is unaffected because a
 * socket cannot seek (ESPIPE) and always starts at 0. */
static void child_src(int in_fd, off_t src_off, int out_fd)
{
	if (in_fd >= 0) {
		if (src_off > 0) {
			lseek(in_fd, src_off, SEEK_SET);
		}
		dup2(in_fd, 0);
	}
	if (out_fd >= 0) {
		dup2(out_fd, 1);
	}
	int nul = open("/dev/null", O_WRONLY);
	if (nul >= 0) {
		dup2(nul, 2);
	}
}

/* Redirect the three standard descriptors. Anything else the child inherited
 * is marked close-on-exec, so a decoder never holds a page pipe, a socket or
 * another page's temp file open (a leaked write end means "never EOF"). */
static void child_fds(int in_fd, int out_fd)
{
	if (in_fd >= 0) {
		lseek(in_fd, 0, SEEK_SET);
		dup2(in_fd, 0);
	}
	if (out_fd >= 0) {
		dup2(out_fd, 1);
	}
	int nul = open("/dev/null", O_WRONLY);
	if (nul >= 0) {
		dup2(nul, 2);
	}
}

static void res_arg(char *out, size_t len, const char *res)
{
	snprintf(out, len, "-r%s", (res && *res) ? res : "600x600");
}

/* One encoder for one page. -F: page fragment only, no job frame. */
static pid_t spawn_encoder(const pjpipe_cfg_t *cfg, int in_fd, int out_fd)
{
	pid_t pid = fork();
	if (pid != 0) {
		return pid;
	}
	char res[32], pap[16];
	res_arg(res, sizeof(res), cfg->res);
	snprintf(pap, sizeof(pap), "-p%d", cfg->paper_code);
	child_fds(in_fd, out_fd);
	execl(cfg->encoder, "foo2xqx", "-F", res, pap, (char *)NULL);
	_exit(127);
}

/* Job frame: -K begin / -K end writes just that part and exits. */
static pid_t spawn_frame(const pjpipe_cfg_t *cfg, int end, int out_fd)
{
	pid_t pid = fork();
	if (pid != 0) {
		return pid;
	}
	char res[32], pap[16];
	res_arg(res, sizeof(res), cfg->res);
	snprintf(pap, sizeof(pap), "-p%d", cfg->paper_code);
	child_fds(-1, out_fd);
	execl(cfg->encoder, "foo2xqx", "-K", end ? "end" : "begin", res, pap,
	      (char *)NULL);
	_exit(127);
}

static pid_t spawn_gs(const pjpipe_cfg_t *cfg, int *pipe_rd)
{
	int fds[2];
	if (pipe(fds) != 0) {
		return -1;
	}
	set_cloexec(fds[0]);
	set_cloexec(fds[1]);

	pid_t pid = fork();
	if (pid != 0) {
		close(fds[1]);
		*pipe_rd = fds[0];
		return pid;
	}

	char res[32], paper[32], lc[16];
	res_arg(res, sizeof(res), cfg->res);
	size_t i = 0;
	const char *p = (cfg->paper && *cfg->paper) ? cfg->paper : "A4";
	for (; p[i] && i + 1 < sizeof(lc); i++) {
		lc[i] = (p[i] >= 'A' && p[i] <= 'Z') ? (char)(p[i] + 32) : p[i];
	}
	lc[i] = '\0';
	snprintf(paper, sizeof(paper), "-sPAPERSIZE=%s", lc);

	/* Device geometry: only present when the sheet is bigger than the
	 * printable area. -sPAPERSIZE still names the tray's sheet, so gs knows
	 * what it is loading; the DEVICE pair shrinks the canvas to what the
	 * engine can put toner on, and -dFitPage then scales the page into it.
	 * Without the pair the page is fitted to the sheet edge, which is what
	 * made an A2 page lose the strip on one short side. */
	char dw[40] = "", dh[40] = "";
	if (cfg->dev_w && *cfg->dev_w) {
		snprintf(dw, sizeof(dw), "-dDEVICEWIDTHPOINTS=%s", cfg->dev_w);
	}
	if (cfg->dev_h && *cfg->dev_h) {
		snprintf(dh, sizeof(dh), "-dDEVICEHEIGHTPOINTS=%s", cfg->dev_h);
	}

	child_src(cfg->src_fd, cfg->src_off, fds[1]);
	/* Ghostscript must never spill temp files onto the small flash
	 * partition; TMPDIR is inherited from the daemon as well, this is just
	 * belt and braces. */
	setenv("TMPDIR", "/tmp", 1);
	/* -dFitPage: -sPAPERSIZE + -dFIXEDMEDIA pins the sheet but says nothing
	 * about the page. A page whose MediaBox differs from the sheet used to be
	 * drawn 1:1 from the origin and clipped at the edge -- an A4-landscape
	 * page (842x595) on an A4 sheet kept its left 595pt, i.e. a phone print
	 * of a landscape document came out as "the left half, upright".
	 * -dFitPage scales the page into the sheet and rotates it when that fits
	 * better, which is what a desktop driver does; it is byte-identical to a
	 * plain render when the page already matches the sheet (gs 10.05.1, A4
	 * portrait in -> same PBM md5), so it cannot shift existing 1:1 jobs.
	 * It must be -dFitPage, not -dPDFFitPage: the latter only exists in the
	 * PDF interpreter and PostScript input stayed clipped. */
	/* execv rather than execl: the device geometry is optional, and execl
	 * cannot skip an argument without terminating the list. */
	char *argv[16];
	int n = 0;
	argv[n++] = "gs";
	argv[n++] = "-q";
	argv[n++] = "-dBATCH";
	argv[n++] = "-dNOPAUSE";
	argv[n++] = "-sDEVICE=pbmraw";
	argv[n++] = res;
	argv[n++] = paper;
	if (dw[0]) {
		argv[n++] = dw;
	}
	if (dh[0]) {
		argv[n++] = dh;
	}
	argv[n++] = "-dFIXEDMEDIA";
	argv[n++] = "-dFitPage";
	argv[n++] = "-sOutputFile=-";
	argv[n++] = "-";
	argv[n] = NULL;
	execvp(cfg->gs, argv);
	_exit(127);
}

/* Write one job frame half to the printer and wait for it (short). */
static int run_frame(struct pp *pp, int end)
{
	pid_t pid = spawn_frame(pp->cfg, end, pp->cfg->dev_fd);
	if (pid < 0) {
		return -1;
	}
	int st = 0;
	while (waitpid(pid, &st, 0) < 0) {
		if (errno != EINTR) {
			return -1;
		}
	}
	return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* splitter thread                                                     */
/* ------------------------------------------------------------------ */

/* Grow the page table so that index `idx` is addressable. Called locked. */
static int page_reserve(struct pp *pp, int idx)
{
	if (idx < pp->cap) {
		return 0;
	}
	int cap = pp->cap ? pp->cap : 16;
	while (cap <= idx) {
		cap *= 2;
	}
	struct pp_page *n = realloc(pp->page, (size_t)cap * sizeof(*n));
	if (!n) {
		return -1;
	}
	memset(n + pp->cap, 0, (size_t)(cap - pp->cap) * sizeof(*n));
	pp->page = n;
	pp->cap  = cap;
	return 0;
}

/* Wait until another page may be started (CPU or window bound). Locked. */
static int wait_slot(struct pp *pp)
{
	int workers = pp->cfg->workers;
	int window  = pp->cfg->window;

	while (!pp->abort) {
		if (pp->encoding < workers && (pp->nsplit - pp->emitted) < window) {
			return 0;
		}
		pthread_cond_wait(&pp->cv, &pp->mtx);
	}
	return -1;
}

/* Spool one page (rebuilt P4 header + raster) into `fd`. */
static int spool_page(FILE *in, int fd, int w, int h, long bytes, char *buf)
{
	char hdr[64];
	int hl = snprintf(hdr, sizeof(hdr), "P4\n%d %d\n", w, h);
	if (hl <= 0 || hl >= (int)sizeof(hdr)) {
		return -1;
	}
	if (write_all(fd, hdr, (size_t)hl) != 0) {
		return -1;
	}
	while (bytes > 0) {
		size_t want = (bytes > PP_IOBUF) ? PP_IOBUF : (size_t)bytes;
		if (fread(buf, 1, want, in) != want) {
			return -2;      /* truncated raster page (gs died) */
		}
		if (write_all(fd, buf, want) != 0) {
			return -1;
		}
		bytes -= (long)want;
	}
	return 0;
}

static void splitter_abort(struct pp *pp, const char *msg)
{
	pthread_mutex_lock(&pp->mtx);
	if (!pp->abort) {
		set_err(pp, msg);
		pp->abort = 1;
	}
	pthread_cond_broadcast(&pp->cv);
	pthread_mutex_unlock(&pp->mtx);
}

static void *splitter_main(void *arg)
{
	struct pp *pp = arg;
	char *buf = malloc(PP_IOBUF);
	FILE *in = NULL;

	if (!buf) {
		splitter_abort(pp, "内存不足：无法分配分页缓冲区");
		return NULL;
	}
	in = fdopen(pp->pipe_rd, "r");
	if (!in) {
		splitter_abort(pp, "无法读取渲染进程的输出");
		free(buf);
		return NULL;
	}

	for (;;) {
		int w = 0, h = 0;
		int rc = pbm_page_header(in, &w, &h);
		if (rc == 0) {
			break;                  /* normal end of stream */
		}
		if (rc < 0) {
			splitter_abort(pp, "渲染输出不是有效的 PBM 数据");
			break;
		}

		long bytes = (long)((w + 7) / 8) * (long)h;
		if (bytes <= 0 || bytes > PP_PAGE_MAX) {
			splitter_abort(pp, "渲染输出的页面尺寸异常（像素过多或为 0）");
			break;
		}

		/* One slot per page: bounds CPU (encoders) and tmpfs (window). */
		pthread_mutex_lock(&pp->mtx);
		int stop = (wait_slot(pp) != 0) ||
		           (page_reserve(pp, pp->nsplit + 1) != 0);
		if (stop && !pp->abort) {
			set_err(pp, "内存不足：无法记录待编码的页面");
			pp->abort = 1;
		}
		int idx = 0;
		if (!stop) {
			idx = ++pp->nsplit;
			pp->page[idx].fd    = -1;
			pp->page[idx].pid   = 0;
			pp->page[idx].state = PP_SPOOL;
		}
		pthread_mutex_unlock(&pp->mtx);
		if (stop) {
			break;
		}

		/* Spool the page. gs keeps streaming into the pipe meanwhile,
		 * so this is also what keeps the renderer moving. */
		int page_fd = anon_file();
		if (page_fd < 0) {
			splitter_abort(pp, "无法创建页面临时文件");
			break;
		}
		int spr = spool_page(in, page_fd, w, h, bytes, buf);
		if (spr != 0) {
			close(page_fd);
			splitter_abort(pp, spr == -2
			               ? "渲染输出被截断（Ghostscript 提前退出）"
			               : "写入页面临时文件失败（/tmp 空间不足？）");
			break;
		}

		int frag = anon_file();
		int barrier[2];
		if (frag < 0 || pipe(barrier) != 0) {
			if (frag >= 0) {
				close(frag);
			}
			close(page_fd);
			splitter_abort(pp, "无法创建编码临时文件或管道");
			break;
		}
		set_cloexec(barrier[0]);
		set_cloexec(barrier[1]);

		/* The encoder is released only after its pid is published, so a
		 * child can never be reaped before the assembler knows which page
		 * it belonged to. */
		pid_t pid = fork();
		if (pid == 0) {
			char c;
			close(barrier[1]);
			(void)!read(barrier[0], &c, 1);   /* released by the parent */
			close(barrier[0]);
			child_fds(page_fd, frag);
			char res[32], pap[16];
			res_arg(res, sizeof(res), pp->cfg->res);
			snprintf(pap, sizeof(pap), "-p%d", pp->cfg->paper_code);
			execl(pp->cfg->encoder, "foo2xqx", "-F", res, pap, (char *)NULL);
			_exit(127);
		}
		if (pid < 0) {
			close(barrier[0]);
			close(barrier[1]);
			close(frag);
			close(page_fd);
			splitter_abort(pp, "无法创建编码进程（fork 失败）");
			break;
		}
		close(barrier[0]);

		pthread_mutex_lock(&pp->mtx);
		pp->page[idx].pid   = pid;
		pp->page[idx].fd    = frag;
		pp->page[idx].state = PP_ENC;
		pp->encoding++;
		int stop_now = pp->abort;
		pthread_cond_broadcast(&pp->cv);
		pthread_mutex_unlock(&pp->mtx);

		char go = 'x';
		ssize_t wr = write(barrier[1], &go, 1);
		(void)wr;
		close(barrier[1]);
		close(page_fd);

		if (stop_now) {
			break;
		}
	}

	fclose(in);

	pthread_mutex_lock(&pp->mtx);
	pp->pipe_rd    = -1;
	pp->split_done = 1;
	pthread_cond_broadcast(&pp->cv);
	pthread_mutex_unlock(&pp->mtx);

	free(buf);
	return NULL;
}

/* ------------------------------------------------------------------ */
/* reaping (assembler thread only)                                     */
/* ------------------------------------------------------------------ */

static void reap_children(struct pp *pp)
{
	int st;
	pid_t p;

	while ((p = waitpid(-1, &st, WNOHANG)) > 0) {
		if (p == pp->gs_pid) {
			pp->gs_pid = -1;
			if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
				/* A bad/corrupt document usually shows up here.
				 * Already rendered pages are still printable, so
				 * do not abort: finish the job, report the error. */
				if (WIFEXITED(st)) {
					set_err2(pp, "Ghostscript 渲染失败，退出码", WEXITSTATUS(st));
				} else {
					set_err(pp, "Ghostscript 渲染进程异常终止");
				}
			}
			pthread_cond_broadcast(&pp->cv);
			continue;
		}

		for (int i = 1; i <= pp->nsplit; i++) {
			if (pp->page[i].pid != p) {
				continue;
			}
			pp->page[i].pid = 0;
			if (WIFEXITED(st) && WEXITSTATUS(st) == 0) {
				pp->page[i].state = PP_DONE;
			} else {
				pp->page[i].state = PP_FAILED;
				if (WIFEXITED(st) && WEXITSTATUS(st) == 127) {
					set_err(pp, "缺少 foo2xqx，无法编码页面");
				} else if (WIFEXITED(st)) {
					set_err2(pp, "页面编码失败，退出码", WEXITSTATUS(st));
				} else {
					set_err(pp, "页面编码进程异常终止");
				}
			}
			if (pp->encoding > 0) {
				pp->encoding--;
			}
			pthread_cond_broadcast(&pp->cv);
			break;
		}
	}
}

/* Kill whatever is still running, then make sure nothing is left behind. */
static void stop_children(struct pp *pp)
{
	pthread_mutex_lock(&pp->mtx);
	pp->abort = 1;
	pthread_cond_broadcast(&pp->cv);
	pid_t gs = pp->gs_pid;
	pp->gs_pid = -1;
	int n = pp->nsplit;
	pid_t enc[64];
	int ne = 0;
	for (int i = 1; i <= n && ne < (int)(sizeof(enc) / sizeof(enc[0])); i++) {
		if (pp->page[i].pid > 0 && pp->page[i].state == PP_ENC) {
			enc[ne++] = pp->page[i].pid;
		}
	}
	pthread_mutex_unlock(&pp->mtx);

	if (gs > 0) {
		kill(gs, SIGKILL);
	}
	for (int i = 0; i < ne; i++) {
		kill(enc[i], SIGKILL);
	}

	/* Drain every child so the caller never inherits a zombie. Bounded:
	 * anything we did not kill above has already exited on its own. */
	for (int i = 0; i < 300; i++) {
		pid_t p = waitpid(-1, NULL, WNOHANG);
		if (p > 0) {
			continue;
		}
		if (p < 0) {
			break;          /* ECHILD: nothing left */
		}
		usleep(10000);
	}
}

/* ------------------------------------------------------------------ */
/* public entry point                                                  */
/* ------------------------------------------------------------------ */

int pjpipe_run(const pjpipe_cfg_t *cfg_in, char *err, size_t errlen)
{
	struct pp pp;
	pjpipe_cfg_t cfg;

	if (!cfg_in || !cfg_in->gs || !cfg_in->encoder ||
	    cfg_in->src_fd < 0 || cfg_in->dev_fd < 0) {
		snprintf(err, errlen, "并行流水线参数无效");
		return -1;
	}
	cfg = *cfg_in;
	if (cfg.workers < 1) {
		snprintf(err, errlen, "并行流水线需要至少 1 个编码进程");
		return -1;
	}
	if (cfg.workers > PP_MAX_WORKERS) {
		cfg.workers = PP_MAX_WORKERS;
	}
	if (cfg.window <= 0) {
		cfg.window = cfg.workers + 2;
	}
	if (cfg.window < cfg.workers) {
		cfg.window = cfg.workers;
	}

	memset(&pp, 0, sizeof(pp));
	pp.cfg     = &cfg;
	pp.pipe_rd = -1;
	pp.gs_pid  = -1;
	pthread_mutex_init(&pp.mtx, NULL);
	pthread_cond_init(&pp.cv, NULL);

	/* The daemon ignores SIGPIPE; make sure we do too, a vanished printer
	 * must become a write error and not a signal death. */
	signal(SIGPIPE, SIG_IGN);

	/* The job source is read by gs only; keep it out of every child. */
	set_cloexec(cfg.src_fd);

	if (run_frame(&pp, 0) != 0) {
		snprintf(err, errlen, "无法写入 XQX 作业头（检查 foo2xqx）");
		goto fail;
	}

	pp.gs_pid = spawn_gs(&cfg, &pp.pipe_rd);
	if (pp.gs_pid < 0) {
		snprintf(err, errlen, "无法启动 Ghostscript");
		goto fail;
	}
	if (pthread_create(&pp.thr, NULL, splitter_main, &pp) != 0) {
		snprintf(err, errlen, "无法创建分页线程");
		goto fail;
	}
	pp.thr_on = 1;

	int failed = 0;
	int next = 1;
	for (;;) {
		pthread_mutex_lock(&pp.mtx);
		int ready = 0;
		for (;;) {
			reap_children(&pp);
			if (pp.abort) {
				break;
			}
			if (next <= pp.nsplit) {
				int st = pp.page[next].state;
				if (st == PP_DONE) {
					ready = 1;
					break;
				}
				if (st == PP_FAILED) {
					pp.abort = 1;
					break;
				}
			} else if (pp.split_done) {
				break;          /* nothing left to print */
			}
			/* Woken as soon as an encoder or gs changes state; the
			 * timeout only guards against a lost wakeup. */
			struct timespec ts;
			clock_gettime(CLOCK_REALTIME, &ts);
			ts.tv_nsec += (long)PP_POLL_US * 1000;
			if (ts.tv_nsec >= 1000000000L) {
				ts.tv_sec++;
				ts.tv_nsec -= 1000000000L;
			}
			pthread_cond_timedwait(&pp.cv, &pp.mtx, &ts);
		}

		if (pp.abort) {
			pthread_mutex_unlock(&pp.mtx);
			failed = 1;
			break;
		}
		if (!ready) {
			pthread_mutex_unlock(&pp.mtx);
			break;                  /* all pages printed */
		}
		int fd = pp.page[next].fd;
		pthread_mutex_unlock(&pp.mtx);

		/* Blocks while the printer (or USB link) is busy: this is the
		 * back pressure that keeps the workers from running away. */
		int rc = copy_file_to(fd, cfg.dev_fd);

		pthread_mutex_lock(&pp.mtx);
		if (fd >= 0) {
			close(fd);
			pp.page[next].fd = -1;
		}
		if (rc != 0) {
			set_err(&pp, "写入打印设备失败（USB 断开或纸张耗尽？）");
			pp.abort = 1;
		} else {
			pp.page[next].state = PP_EMITTED;
			pp.emitted++;
		}
		pthread_cond_broadcast(&pp.cv);
		pthread_mutex_unlock(&pp.mtx);

		if (rc != 0) {
			failed = 1;
			break;
		}
		next++;
	}

	stop_children(&pp);
	if (pp.thr_on) {
		pthread_join(pp.thr, NULL);
		pp.thr_on = 0;
	}

	/* Always close the job, even when it failed: an unterminated job leaves
	 * the printer waiting for more data and blocks the next job. */
	(void)run_frame(&pp, 1);

	pthread_mutex_lock(&pp.mtx);
	if (pp.page) {
		for (int i = 1; i <= pp.nsplit; i++) {
			if (pp.page[i].fd >= 0) {
				close(pp.page[i].fd);
			}
		}
		free(pp.page);
		pp.page = NULL;
	}
	/* Ghostscript may have complained after handing us every page it had
	 * (a truncated or damaged document): the paper is out, but the client
	 * still has to learn that the document was not printed completely. */
	if (!failed && pp.err[0]) {
		failed = 1;
	}
	snprintf(err, errlen, "%s", pp.err[0] ? pp.err : "并行流水线失败");
	int ret = failed ? -1 : 0;
	pthread_mutex_unlock(&pp.mtx);

	pthread_mutex_destroy(&pp.mtx);
	pthread_cond_destroy(&pp.cv);
	return ret;

fail:
	if (pp.thr_on) {
		stop_children(&pp);
		pthread_join(pp.thr, NULL);
	}
	if (pp.pipe_rd >= 0) {
		close(pp.pipe_rd);
	}
	if (pp.gs_pid > 0) {
		kill(pp.gs_pid, SIGKILL);
		waitpid(pp.gs_pid, NULL, 0);
	}
	pthread_mutex_destroy(&pp.mtx);
	pthread_cond_destroy(&pp.cv);
	return -1;
}

/* ------------------------------------------------------------------ */
/* core detection                                                      */
/* ------------------------------------------------------------------ */

int pjpipe_cores(void)
{
	FILE *f = fopen("/proc/cpuinfo", "r");
	int cores = 0;

	if (f) {
		/* SMT siblings share a (package, core) pair: MT7621 reports two
		 * cores with two VPEs each, so counting "processor:" would give 4
		 * and oversubscribe the encoder (measured: no gain, 2x slower
		 * per page). Count distinct physical cores instead. */
		int pkg = 0, core = -1;
		char line[256];
		int seen[32][2];
		int nseen = 0;

		while (fgets(line, sizeof(line), f)) {
			if (sscanf(line, "physical id : %d", &pkg) == 1) {
				continue;
			}
			if (sscanf(line, "core : %d", &core) == 1 ||
			    sscanf(line, "core id : %d", &core) == 1) {
				int dup = 0;
				for (int i = 0; i < nseen; i++) {
					if (seen[i][0] == pkg && seen[i][1] == core) {
						dup = 1;
						break;
					}
				}
				if (!dup && nseen < 32) {
					seen[nseen][0] = pkg;
					seen[nseen][1] = core;
					nseen++;
				}
			}
		}
		fclose(f);
		cores = nseen;
	}

	if (cores < 1) {
		long n = sysconf(_SC_NPROCESSORS_ONLN);
		cores = (n > 0 && n < 64) ? (int)n : 1;
	}
	if (cores < 1) {
		cores = 1;
	}
	if (cores > PP_MAX_WORKERS) {
		cores = PP_MAX_WORKERS;
	}
	return cores;
}

/* Free memory in bytes, or -1 when /proc/meminfo is unreadable. */
static long mem_available(void)
{
	FILE *f = fopen("/proc/meminfo", "r");
	char key[32];
	long kb;
	char unit[16];

	if (!f) {
		return -1;
	}
	while (fscanf(f, "%31s %ld %15s", key, &kb, unit) == 3) {
		if (strcmp(key, "MemAvailable:") == 0) {
			fclose(f);
			return kb * 1024L;
		}
	}
	fclose(f);
	return -1;
}

/* Bytes of raster for one A4 page at the configured resolution. */
static long page_bytes(const char *res)
{
	long dx = 600, dy = 600;

	if (res && *res) {
		char *end = NULL;
		long a = strtol(res, &end, 10);
		long b = (end && (*end == 'x' || *end == 'X'))
		         ? strtol(end + 1, NULL, 10) : a;
		if (a > 0 && a <= 4800) {
			dx = a;
		}
		if (b > 0 && b <= 4800) {
			dy = b;
		}
	}
	/* A4 is 8.27 x 11.69 inch; one bit per pixel, padded to whole bytes. */
	long w = (long)(8.27 * (double)dx) / 8 + 1;
	long h = (long)(11.69 * (double)dy);
	return w * h;
}

/*
 * What `w` encoders with `w + 2` pages in flight really cost.
 *
 * Two copies of every in-flight page exist: the spool file the splitter
 * filled (a file on /tmp, which is tmpfs on OpenWrt - so it is RAM, not
 * disk) and the raster the encoder holds while it packs it. Measured on an
 * MT7621 at 600 dpi: 4.15 MB each, plus ~4 MB of code and JBIG working set
 * per encoder. Ignoring the spool copy used to make the estimate ~2.4x too
 * optimistic, which is harmless on a 2-core box but would over-commit an
 * 8-core one.
 */
static long pipeline_footprint(int w, const char *res)
{
	long page = page_bytes(res);
	return (long)w * (page + PP_MEM_FIXED) + (long)(w + 2) * page;
}

/* Free bytes on /tmp (the spool media), or -1 when it cannot be read. */
static long tmp_free(void)
{
	struct statvfs vfs;
	if (statvfs("/tmp", &vfs) != 0) {
		return -1;
	}
	return (long)vfs.f_bavail * (long)vfs.f_frsize;
}

int pjpipe_workers(int want, const char *res)
{
	int cores = pjpipe_cores();
	int top = (want > 0) ? want : cores;

	if (top > PP_MAX_WORKERS) {
		top = PP_MAX_WORKERS;
	}
	if (top < 1) {
		top = 1;
	}

	/* Highest count that fits both the free RAM and the free space of the
	 * spool filesystem; step down rather than compute a ratio, because the
	 * window grows with the worker count. */
	long avail = mem_available();
	long budget = (avail > 0) ? avail - PP_MEM_RESERVE : -1;
	long tfree = tmp_free();
	long page = page_bytes(res);

	for (int w = top; w > 1; w--) {
		if (budget > 0 && pipeline_footprint(w, res) > budget) {
			continue;
		}
		if (tfree > 0 && (long)(w + 2) * page + PP_MEM_FIXED > tfree) {
			continue;
		}
		return w;
	}
	return 1;
}
