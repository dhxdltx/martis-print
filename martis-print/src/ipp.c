/*
 * ipp.c - minimal IPP/1.1 print endpoint (AirPrint / IPP Everywhere).
 *
 * Deliberately small: one connection at a time, attributes parsed into a
 * fixed set of fields, responses built in memory. That is enough for iOS,
 * macOS, Windows and CUPS clients, which only need
 *
 *   Get-Printer-Attributes
 *   Validate-Job
 *   Print-Job
 *   Create-Job + Send-Document
 *   Get-Job-Attributes / Get-Jobs
 *
 * Document bytes go to a temp file, then into printjob's queue with an
 * explicit format, so the IPP path and the raw 9100 path share one pipeline
 * and one (serialised) writer on the USB printer node.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <syslog.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

#include "ipp.h"
#include "printjob.h"
#include "pwg.h"
#include "urf.h"

#define IPP_BODY_MAX    (64u * 1024u * 1024u)
#define IPP_HEAD_MAX    8192
#define IPP_ATTR_MAX    (256u * 1024u)
#define IPP_IO_TIMEOUT  20              /* seconds */

/* IPP operation ids */
#define OP_PRINT_JOB            0x0002
#define OP_VALIDATE_JOB         0x0004
#define OP_CREATE_JOB           0x0005
#define OP_SEND_DOCUMENT        0x0006
#define OP_CANCEL_JOB           0x0008
#define OP_GET_JOB_ATTRIBUTES   0x0009
#define OP_GET_JOBS             0x000a
#define OP_GET_PRINTER_ATTRS    0x000b
#define OP_CANCEL_CURRENT_JOB   0x0022
#define OP_CLOSE_JOB            0x0039

/* IPP status codes */
#define ST_OK                   0x0000
#define ST_BAD_REQUEST          0x0400
#define ST_NOT_FOUND            0x0406
#define ST_DOC_FORMAT           0x040a
#define ST_NOT_POSSIBLE         0x0404
#define ST_INTERNAL_ERROR       0x0500
#define ST_NOT_SUPPORTED        0x0501

static struct {
	int  listen_fd;         /* IPv4 listener                              */
	int  listen6_fd;        /* IPv6 listener (separate socket, see below)  */
	int  port;
	char name[64];
	char model[96];
	char uuid[80];
	char location[64];
	char host[64];          /* last Host: header seen, used to build URIs */
	const char *(*dev_state)(void);
	int  dpi_x, dpi_y;
	unsigned int job_seq;
	unsigned char req_maj, req_min;   /* version of the request being served */
	char req_charset[32];             /* attributes-charset to echo back     */
	char req_lang[16];                /* attributes-natural-language ...     */
	int  job_res_x, job_res_y;        /* printer-resolution of this job      */
	time_t started;
	/* Per-connection reply state. The server is single threaded, so these
	 * can live here instead of being threaded through every response
	 * builder. */
	int  keepalive;         /* reply "Connection: keep-alive"             */
	int  head_only;         /* HEAD request: headers, no body             */
} ip = { .listen_fd = -1, .listen6_fd = -1, .dpi_x = 600, .dpi_y = 600 };

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static int write_all(int fd, const void *buf, size_t n)
{
	const unsigned char *p = buf;
	while (n) {
		ssize_t k = send(fd, p, n, 0);
		if (k < 0) {
			if (errno == EINTR) {
				continue;
			}
			return -1;
		}
		if (k == 0) {
			return -1;
		}
		p += k;
		n -= (size_t)k;
	}
	return 0;
}

static int contains_ci(const char *hay, const char *needle)
{
	size_t n = strlen(needle);
	if (!n) {
		return 1;
	}
	for (const char *p = hay; *p; p++) {
		if (strncasecmp(p, needle, n) == 0) {
			return 1;
		}
	}
	return 0;
}

static void copy_trunc(char *dst, size_t cap, const char *src, size_t len)
{
	if (len >= cap) {
		len = cap - 1;
	}
	memcpy(dst, src, len);
	dst[len] = '\0';
}

/* ip.host (a bare address, no brackets) -> URI authority. IPv6 literals need
 * brackets inside a URI, IPv4 must not have them. */
static void host_lit(char *out, size_t cap)
{
	const char *h = ip.host[0] ? ip.host : "localhost";
	if (strchr(h, ':')) {
		snprintf(out, cap, "[%s]", h);
	} else {
		snprintf(out, cap, "%s", h);
	}
}

/* RFC 7231 Date:. WinHTTP tolerates a missing one, but the Windows printer
 * wizard's diagnostics read the headers, and HTTP/1.1 says a server SHOULD
 * send it -- it costs one line. */
static const char *http_date(void)
{
	static char buf[40];
	time_t t = time(NULL);
	struct tm tm;
	gmtime_r(&t, &tm);
	strftime(buf, sizeof(buf), "%a, %d %b %Y %H:%M:%S GMT", &tm);
	return buf;
}

/* ------------------------------------------------------------------ */
/* buffered reader with a timeout                                      */
/* ------------------------------------------------------------------ */

struct rd {
	int fd;
	unsigned char b[2048];
	size_t pos, n;
};

/* Live connections. The Windows port monitor keeps one socket open across
 * Get-Printer-Attributes -> Validate-Job -> Print-Job -> Get-Job-Attributes,
 * and it may pause between them for as long as the page takes to come out.
 * An idle connection therefore has to stay usable, but the server is single
 * threaded: sleeping on it inside one connection would lock every phone out.
 *
 * So connections live in this table and poll() watches all of them; the main
 * loop never blocks on a single socket. Idle ones are reaped after
 * IPP_CONN_IDLE_S so a client that vanished cannot hold a slot forever. */
#define IPP_CONN_MAX     8
#define IPP_CONN_IDLE_S  30

static struct {
	int       fd;
	struct rd r;
	time_t    last;
	struct sockaddr_storage peer;   /* client address of this connection */
} cslot[IPP_CONN_MAX];

static int rd_fill(struct rd *r)
{
	if (r->pos < r->n) {
		return 1;
	}
	struct pollfd p = { .fd = r->fd, .events = POLLIN };
	if (poll(&p, 1, IPP_IO_TIMEOUT * 1000) <= 0) {
		return -1;
	}
	ssize_t k = recv(r->fd, r->b, sizeof(r->b), 0);
	if (k <= 0) {
		return -1;
	}
	r->pos = 0;
	r->n = (size_t)k;
	return 1;
}

static int rd_read(struct rd *r, void *dst, size_t n)
{
	unsigned char *d = dst;
	while (n) {
		if (r->pos >= r->n && rd_fill(r) < 0) {
			return -1;
		}
		size_t avail = r->n - r->pos;
		size_t take = n < avail ? n : avail;
		memcpy(d, r->b + r->pos, take);
		r->pos += take;
		d += take;
		n -= take;
	}
	return 0;
}

static int rd_line(struct rd *r, char *out, size_t cap)
{
	size_t i = 0;
	for (;;) {
		if (r->pos >= r->n && rd_fill(r) < 0) {
			return -1;
		}
		char c = (char)r->b[r->pos++];
		if (c == '\n') {
			break;
		}
		if (c != '\r' && i + 1 < cap) {
			out[i++] = c;
		}
	}
	out[i] = '\0';
	return 0;
}

/* Read up to and including the blank line that ends the HTTP headers. */
static int read_head(struct rd *r, char *head, size_t cap){
	size_t n = 0;
	while (n + 1 < cap) {
		unsigned char c;
		if (rd_read(r, &c, 1) < 0) {
			return -1;
		}
		head[n++] = (char)c;
		if (n >= 4 && memcmp(head + n - 4, "\r\n\r\n", 4) == 0) {
			head[n] = '\0';
			return (int)n;
		}
	}
	return -1;
}

static int hdr_get(const char *head, const char *name, char *out, size_t cap)
{
	size_t nl = strlen(name);
	const char *p = strstr(head, "\r\n");
	if (!p) {
		return 0;
	}
	p += 2;
	while (*p && strncmp(p, "\r\n", 2) != 0) {
		const char *e = strstr(p, "\r\n");
		if (!e) {
			break;
		}
		if (strncasecmp(p, name, nl) == 0 && p[nl] == ':') {
			const char *v = p + nl + 1;
			while (v < e && (*v == ' ' || *v == '\t')) {
				v++;
			}
			copy_trunc(out, cap, v, (size_t)(e - v));
			return 1;
		}
		p = e + 2;
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* HTTP body -> temp file                                              */
/* ------------------------------------------------------------------ */

static int body_to_file(struct rd *r, const char *te, long clen, int outfd,
                        unsigned long *total)
{
	unsigned char buf[4096];

	if (te && *te && contains_ci(te, "chunked")) {
		for (;;) {
			char line[128];
			if (rd_line(r, line, sizeof(line)) < 0) {
				return -1;
			}
			unsigned long sz = strtoul(line, NULL, 16);
			if (sz == 0) {
				for (;;) {            /* trailers */
					char t[128];
					if (rd_line(r, t, sizeof(t)) < 0) {
						return -1;
					}
					if (!t[0]) {
						break;
					}
				}
				break;
			}
			if (*total + sz > IPP_BODY_MAX) {
				return -2;
			}
			unsigned long left = sz;
			while (left) {
				size_t take = left > sizeof(buf) ? sizeof(buf) : (size_t)left;
				if (rd_read(r, buf, take) < 0) {
					return -1;
				}
				if (write(outfd, buf, take) != (ssize_t)take) {
					return -1;
				}
				left -= take;
				*total += take;
			}
			unsigned char crlf[2];
			if (rd_read(r, crlf, 2) < 0) {
				return -1;
			}
		}
		return 0;
	}

	if (clen < 0) {
		return -1;
	}
	if ((unsigned long)clen > IPP_BODY_MAX) {
		return -2;
	}
	unsigned long left = (unsigned long)clen;
	while (left) {
		size_t take = left > sizeof(buf) ? sizeof(buf) : (size_t)left;
		if (rd_read(r, buf, take) < 0) {
			return -1;
		}
		if (write(outfd, buf, take) != (ssize_t)take) {
			return -1;
		}
		left -= take;
		*total += take;
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* IPP request decoding                                                */
/* ------------------------------------------------------------------ */

struct ipp_req {
	unsigned char  maj, min;
	unsigned short op;
	unsigned int   id;
	char charset[32];
	char lang[16];
	char docfmt[96];
	char jobname[128];
	char media[48];         /* job template media keyword, "" = unset   */
	char scaling[24];       /* print-scaling job attribute, "" = unset  */
	int  res_x, res_y;      /* printer-resolution job attribute, 0 = unset */
	size_t attr_end;        /* offset of the document data             */
};

static unsigned short be16(const unsigned char *p)
{
	return (unsigned short)((p[0] << 8) | p[1]);
}

static unsigned int be32(const unsigned char *p)
{
	return ((unsigned int)p[0] << 24) | ((unsigned int)p[1] << 16) |
	       ((unsigned int)p[2] << 8) | (unsigned int)p[3];
}

static int name_is(const char *n, size_t nl, const char *want)
{
	return nl == strlen(want) && memcmp(n, want, nl) == 0;
}

static int parse_ipp(const unsigned char *b, size_t n, struct ipp_req *q)
{
	if (n < 8) {
		return -1;
	}
	q->maj = b[0];
	q->min = b[1];
	q->op = be16(b + 2);
	q->id = be32(b + 4);
	q->charset[0] = q->lang[0] = q->docfmt[0] = q->jobname[0] = '\0';
	q->media[0] = q->scaling[0] = '\0';
	q->res_x = q->res_y = 0;
	q->attr_end = 0;

	size_t i = 8;
	while (i < n) {
		unsigned char tag = b[i++];
		if (tag == 0x03) {                      /* end-of-attributes */
			q->attr_end = i;
			return 0;
		}
		if (tag < 0x10) {                       /* group delimiter */
			continue;
		}
		if (i + 2 > n) {
			break;
		}
		unsigned short nl = be16(b + i);
		i += 2;
		if (i + nl > n) {
			break;
		}
		const char *name = (const char *)(b + i);
		i += nl;
		if (i + 2 > n) {
			break;
		}
		unsigned short vl = be16(b + i);
		i += 2;
		if (i + vl > n) {
			break;
		}
		const char *val = (const char *)(b + i);
		i += vl;

		if (!nl) {
			continue;                       /* additional value */
		}
		if (name_is(name, nl, "attributes-charset")) {
			copy_trunc(q->charset, sizeof(q->charset), val, vl);
		} else if (name_is(name, nl, "attributes-natural-language")) {
			copy_trunc(q->lang, sizeof(q->lang), val, vl);
		} else if (name_is(name, nl, "document-format")) {
			copy_trunc(q->docfmt, sizeof(q->docfmt), val, vl);
		} else if (name_is(name, nl, "job-name")) {
			copy_trunc(q->jobname, sizeof(q->jobname), val, vl);
		} else if (name_is(name, nl, "media")) {
			copy_trunc(q->media, sizeof(q->media), val, vl);
		} else if (name_is(name, nl, "print-scaling")) {
			copy_trunc(q->scaling, sizeof(q->scaling), val, vl);
		} else if (name_is(name, nl, "printer-resolution")) {
			/* resolution (0x32): x u32, y u32, units u8. A PWG Raster
			 * page header carries no dpi at all, so this attribute is
			 * the only place the client tells us how to scale it. */
			if (vl >= 9) {
				q->res_x = (int)be32((const unsigned char *)val);
				q->res_y = (int)be32((const unsigned char *)val + 4);
			}
		}
	}
	return -1;
}

/* ------------------------------------------------------------------ */
/* IPP response encoding                                               */
/* ------------------------------------------------------------------ */

struct obuf {
	unsigned char *p;
	size_t len, cap;
};

static void ob_need(struct obuf *b, size_t add)
{
	if (b->len + add <= b->cap) {
		return;
	}
	size_t nc = b->cap ? b->cap : 1024;
	while (nc < b->len + add) {
		nc *= 2;
	}
	unsigned char *np = realloc(b->p, nc);
	if (!np) {
		return;                                 /* OOM: truncated reply */
	}
	b->p = np;
	b->cap = nc;
}

static void ob_u8(struct obuf *b, unsigned char v)
{
	ob_need(b, 1);
	b->p[b->len++] = v;
}

static void ob_u16(struct obuf *b, unsigned short v)
{
	ob_need(b, 2);
	b->p[b->len++] = (unsigned char)(v >> 8);
	b->p[b->len++] = (unsigned char)(v & 0xff);
}

static void ob_u32(struct obuf *b, unsigned int v)
{
	ob_need(b, 4);
	b->p[b->len++] = (unsigned char)(v >> 24);
	b->p[b->len++] = (unsigned char)(v >> 16);
	b->p[b->len++] = (unsigned char)(v >> 8);
	b->p[b->len++] = (unsigned char)(v & 0xff);
}

static void ob_mem(struct obuf *b, const void *v, size_t n)
{
	if (!n) {
		return;
	}
	ob_need(b, n);
	if (b->cap < b->len + n) {
		return;
	}
	memcpy(b->p + b->len, v, n);
	b->len += n;
}

/* One attribute; name == NULL encodes an additional value of the
 * preceding attribute (zero-length name), as IPP requires. */
static void att(struct obuf *b, unsigned char tag, const char *name,
                const void *v, size_t vl)
{
	ob_u8(b, tag);
	size_t nl = name ? strlen(name) : 0;
	ob_u16(b, (unsigned short)nl);
	if (nl) {
		ob_mem(b, name, nl);
	}
	ob_u16(b, (unsigned short)vl);
	if (vl) {
		ob_mem(b, v, vl);
	}
}

static void a_str(struct obuf *b, unsigned char tag, const char *name,
                  const char *v)
{
	att(b, tag, name, v, strlen(v));
}

static void a_int(struct obuf *b, const char *name, int v)
{
	unsigned char t[4] = { (unsigned char)(v >> 24), (unsigned char)(v >> 16),
	                       (unsigned char)(v >> 8), (unsigned char)v };
	att(b, 0x21, name, t, 4);
}

static void a_enum(struct obuf *b, const char *name, int v)
{
	unsigned char t[4] = { (unsigned char)(v >> 24), (unsigned char)(v >> 16),
	                       (unsigned char)(v >> 8), (unsigned char)v };
	att(b, 0x23, name, t, 4);
}

static void a_bool(struct obuf *b, const char *name, int v)
{
	unsigned char t = v ? 1 : 0;
	att(b, 0x22, name, &t, 1);
}

static void a_res(struct obuf *b, const char *name, int x, int y)
{
	unsigned char t[9];
	t[0] = (unsigned char)(x >> 24); t[1] = (unsigned char)(x >> 16);
	t[2] = (unsigned char)(x >> 8);  t[3] = (unsigned char)x;
	t[4] = (unsigned char)(y >> 24); t[5] = (unsigned char)(y >> 16);
	t[6] = (unsigned char)(y >> 8);  t[7] = (unsigned char)y;
	t[8] = 3;                               /* units: dots per inch */
	att(b, 0x32, name, t, 9);
}

static void resp_head(struct obuf *b, unsigned short status, unsigned int id)
{
	/* Echo the request version verbatim (IPP 1.1 / 2.0). Minor version 0 is
	 * meaningful, so test the major number instead of each octet. */
	if (ip.req_maj) {
		ob_u8(b, ip.req_maj);
		ob_u8(b, ip.req_min);
	} else {
		ob_u8(b, 1);
		ob_u8(b, 1);
	}
	ob_u16(b, status);
	ob_u32(b, id);
	ob_u8(b, 0x01);                         /* operation-attributes group */
	a_str(b, 0x47, "attributes-charset",
	      ip.req_charset[0] ? ip.req_charset : "utf-8");
	a_str(b, 0x48, "attributes-natural-language",
	      ip.req_lang[0] ? ip.req_lang : "en");
}

/* Collection values (RFC 8011 §4.1.5): begCollection, a memberAttrName +
 * value pair per member, endCollection. Nested collections are encoded the
 * same way with an empty attribute name. */
/* Collection attributes.
 *
 * RFC 8010 section 3.1.6: the value-length of a begCollection is always zero.
 * The set is delimited by endCollection, and a parser walks members from tag to
 * tag -- it never skips the collection by length. (An earlier attempt to
 * backpatch a real length here made every strict client mis-parse the whole
 * response: the Mac refused to add the printer at all.) */
static void a_coll_begin(struct obuf *b, const char *name)
{
	att(b, 0x34, name, "", 0);
}

static void a_coll_key(struct obuf *b, const char *member)
{
	att(b, 0x4a, NULL, member, strlen(member));
}

static void a_coll_int(struct obuf *b, const char *member, int v)
{
	a_coll_key(b, member);
	a_int(b, NULL, v);
}

static void a_coll_end(struct obuf *b)
{
	att(b, 0x37, NULL, "", 0);
}

static void http_send(int fd, const unsigned char *body, size_t n)
{
	char h[384];
	int hl = snprintf(h, sizeof(h),
	                  "HTTP/1.1 200 OK\r\n"
	                  "Content-Type: application/ipp\r\n"
	                  "Content-Length: %zu\r\n"
	                  "Date: %s\r\n"
	                  "Server: Martis Print\r\n"
	                  "Connection: %s\r\n\r\n",
	                  n, http_date(), ip.keepalive ? "keep-alive" : "close");
	if (write_all(fd, h, (size_t)hl) == 0 && !ip.head_only) {
		write_all(fd, body, n);
	}
}

static void send_ipp(int cfd, struct obuf *b)
{
	http_send(cfd, b->p, b->len);
	free(b->p);
	b->p = NULL;
	b->len = b->cap = 0;
}

static void send_ipp_error(int cfd, unsigned int id, unsigned short status)
{
	struct obuf b = { 0 };
	resp_head(&b, status, id);
	ob_u8(&b, 0x03);
	send_ipp(cfd, &b);
}

static void http_simple(int cfd, const char *ctype, const char *body)
{
	char h[320];
	int hl = snprintf(h, sizeof(h),
	                  "HTTP/1.1 200 OK\r\n"
	                  "Content-Type: %s\r\n"
	                  "Content-Length: %zu\r\n"
	                  "Date: %s\r\n"
	                  "Server: Martis Print\r\n"
	                  "Connection: %s\r\n\r\n",
	                  ctype, strlen(body), http_date(),
	                  ip.keepalive ? "keep-alive" : "close");
	if (write_all(cfd, h, (size_t)hl) == 0 && !ip.head_only) {
		write_all(cfd, body, strlen(body));
	}
}

/* ------------------------------------------------------------------ */
/* printer attributes                                                  */
/* ------------------------------------------------------------------ */

static void printer_uri(char *out, size_t cap, const char *suffix)
{
	char hp[96];
	host_lit(hp, sizeof(hp));
	/* 631 is the IPP well-known port: omitting it keeps the URI identical to
	 * what the mDNS advertisement says. Any other port has to be spelled
	 * out or the URI points at the wrong service. */
	if (ip.port && ip.port != 631) {
		snprintf(out, cap, "ipp://%s:%d/ipp/print%s", hp, ip.port,
		         suffix ? suffix : "");
	} else {
		snprintf(out, cap, "ipp://%s/ipp/print%s", hp, suffix ? suffix : "");
	}
}

static void add_printer_attrs(struct obuf *b)
{
	char uri[192];

	ob_u8(b, 0x04);                         /* printer-attributes group */
	printer_uri(uri, sizeof(uri), NULL);
	a_str(b, 0x45, "printer-uri-supported", uri);
	a_str(b, 0x44, "uri-security-supported", "none");
	a_str(b, 0x44, "uri-authentication-supported", "none");
	a_str(b, 0x42, "printer-name", ip.name);
	a_str(b, 0x41, "printer-info", ip.model);
	a_str(b, 0x41, "printer-make-and-model", ip.model);
	a_str(b, 0x41, "printer-location", ip.location);
	a_enum(b, "printer-state", pj_active() ? 4 : 3);
	{
		const char *st = ip.dev_state ? ip.dev_state() : NULL;
		const char *reason = "none";
		if (st && strcmp(st, "out_of_paper") == 0) {
			reason = "media-empty-error";
		} else if (st && strcmp(st, "offline") == 0) {
			reason = "offline-report";
		} else if (st && strcmp(st, "jam") == 0) {
			reason = "media-jam";
		} else if (st) {
			reason = "other-error";
		}
		a_str(b, 0x44, "printer-state-reasons", reason);
	}
	a_bool(b, "printer-is-accepting-jobs", 1);
	a_int(b, "queued-job-count", pj_active() ? 1 : 0);

	/* What this pipeline can actually consume right now.
	 *
	 * can_render: Ghostscript is enabled AND the interpreter exists. Only
	 *             then can a page description (PDF / PostScript / JPEG) be
	 *             turned into a bitmap.
	 * can_raster: PWG Raster is usable. The client already rasterised the
	 *             page, so no Ghostscript is involved -- this only needs the
	 *             encoder stage, which is independent of print.render and of
	 *             whether gs is installed at all.
	 *
	 * Enumerating a format we cannot handle is worse than not enumerating
	 * it: the client gets "job accepted" and no paper ever comes out. So the
	 * list is derived from those two answers, not from the config flag.
	 *
	 * application/octet-stream is listed last in every non-empty list: per
	 * IPP it means "the Printer determines the format from the data", and
	 * fmt_from() does exactly that by magic (%PDF, %!, JPEG, RaS2,
	 * UNIRAST, P4/P5, OPC/ZIP). A blob nothing recognises is NOT handed to
	 * the printer -- that was the old failure (Windows pushing an
	 * intermediate XPS stream down the raw path into an XQX engine); it is
	 * refused and saved for inspection instead. Two opt-ins still pass
	 * unknown bytes through: print.mode=raw (the whole data path is raw)
	 * and ipp.accept_unknown=1 (off by default; for special environments
	 * where a client can only speak IPP and emits a native stream such as
	 * HP QXQ). It stays out of
	 * document-format-default (first entry) so a format-blind client keeps
	 * getting PDF / PWG Raster rather than being asked to guess.
	 *
	 * image/urf is emitted from the same branch as image/pwg-raster: both
	 * are bitmaps the client already drew, both need only the encoder. */
	int can_render = pj_render_enabled();
	/* A colour-only engine cannot use a 1bpp bitmap: it needs CMYK (see the
	 * guard in submit_doc), so advertising raster there would only invite
	 * jobs that have to be refused. */
	int can_raster = pj_encode_enabled() && !pj_type_colour_only();
	const char *fmts[9];
	int nfmt = 0;

	if (can_render) {
		fmts[nfmt++] = "application/pdf";
		fmts[nfmt++] = "application/postscript";
		fmts[nfmt++] = "image/jpeg";
	}
	if (can_raster) {
		fmts[nfmt++] = "image/pwg-raster";
		/* Apple Raster rides the same decoder stage: the client already
		 * rasterised the page, so no interpreter is involved. Without it a
		 * Mac can only print PDF, which means a device running without
		 * Ghostscript cannot print from Apple hardware at all. */
		fmts[nfmt++] = "image/urf";
	}
	if (nfmt == 0) {
		if (strcmp(pj_pdl(), "ps") == 0) {
			/* PostScript engine with rendering off: the daemon cannot
			 * convert anything, but it can hand PostScript straight to
			 * the printer. */
			fmts[nfmt++] = "application/postscript";
			fmts[nfmt++] = "application/octet-stream";
		} else {
			fmts[nfmt++] = "application/octet-stream";
			fmts[nfmt++] = "application/vnd.hp-pcl";
			fmts[nfmt++] = "application/x-qxq";
		}
	} else {
		/* "Printer determines the format" -- clients that only know this
		 * token (and those that send a PWG/URF/PDF stream without naming
		 * it) get through the magic sniffer. Unknown bytes are refused
		 * unless print.mode=raw or ipp.accept_unknown=1 (see submit_doc). */
		fmts[nfmt++] = "application/octet-stream";
	}
	for (int i = 0; i < nfmt; i++) {
		a_str(b, 0x49, i == 0 ? "document-format-supported" : NULL,
		      fmts[i]);
	}
	a_str(b, 0x49, "document-format-default", fmts[0]);

	if (can_raster) {
		/* Apple's own capability list for image/urf. Values mirror what a
		 * URF-capable inkjet advertises, so a Mac has no reason to fall
		 * back to something else. */
		a_str(b, 0x44, "urf-supported", "SRGB24");
		a_str(b, 0x44, NULL, "W8");
		a_str(b, 0x44, NULL, "CP1");
		a_str(b, 0x44, NULL, "RS300-600");
		a_str(b, 0x44, NULL, "V1.5");
	}
	if (can_raster) {
		/* IPP Everywhere / Mopria require these three whenever a raster
		 * format is advertised: they tell the client which resolution,
		 * colour type and sheet-back to produce. Windows' PWG Raster
		 * driver reads them; without them it falls back to its own
		 * defaults (typically 300 dpi / 8-bit). */
		a_res(b, "pwg-raster-document-resolution-supported",
		      ip.dpi_x, ip.dpi_y);
		a_str(b, 0x44, "pwg-raster-document-type-supported", "black_1");
		a_str(b, 0x44, NULL, "sgray_8");
		a_str(b, 0x44, NULL, "srgb_8");
		a_str(b, 0x44, "pwg-raster-document-sheet-back", "normal");
	}

	/* Colour depends on the printer language, not on the client: a PCL5c /
	 * PCL XL colour / PostScript target keeps the colours that gs renders,
	 * everything else (XQX mono, PCL5, PCL5e, PCL XL mono) is bilevel. */
	a_bool(b, "color-supported", pj_pdl_color());
	a_res(b, "printer-resolution-supported", ip.dpi_x, ip.dpi_y);
	a_res(b, "printer-resolution-default", ip.dpi_x, ip.dpi_y);

	/* Media, in both forms clients read.
	 *
	 *   media-supported       keyword list (RFC 8011)
	 *   media-size-supported  1setOf collection (IPP Everywhere / AirPrint)
	 *
	 * The second one is what Apple's print dialog builds its paper menu from.
	 * Dimensions are hundredths of a millimetre.
	 *
	 * ONLY the configured sheet is advertised. The tray holds one paper at a
	 * time (print.paper); a longer list lets clients choose the wrong one.
	 * Measured 2026-12-19: a client offered A4 first picked Letter for a
	 * 221.9x285.4 mm PDF (closest dimensions), rasterised at 5100x6600 and
	 * then fit the page into its own default 1in/1.25in margin box -- content
	 * at 75% with 25/32 mm white borders on an A4 tray. With one entry there
	 * is nothing to mis-pick.
	 *
	 * The media-*-margin-supported integers below must be present too:
	 * without them a client that does not read the media-col margins assumes
	 * built-in default margins (6.5x8.5 in printable on Letter) even though
	 * media-col-default says 0. media-col-ready repeats the collection form
	 * for clients that pick the default from the loaded media. */
	struct paper_kw { const char *name, *kw; int w, h; };
	static const struct paper_kw ptab[] = {
		{ "a3",        "iso_a3_297x420mm",         29700, 42000 },
		{ "a4",        "iso_a4_210x297mm",         21000, 29700 },
		{ "a5",        "iso_a5_148x210mm",         14800, 21000 },
		{ "a6",        "iso_a6_105x148mm",         10500, 14800 },
		{ "b4",        "iso_b4_250x353mm",         25000, 35300 },
		{ "b5",        "iso_b5_176x250mm",         17600, 25000 },
		{ "executive", "na_executive_7.25x10.5in", 18415, 26670 },
		{ "legal",     "na_legal_8.5x14in",        21590, 35560 },
		{ "letter",    "na_letter_8.5x11in",       21590, 27940 },
		{ "ledger",    "na_ledger_11x17in",        27940, 43180 },
		{ "tabloid",   "na_ledger_11x17in",        27940, 43180 },
	};
	const struct paper_kw *pe = NULL;
	for (size_t i = 0; i < sizeof(ptab) / sizeof(ptab[0]); i++) {
		if (strcasecmp(pj_paper(), ptab[i].name) == 0) {
			pe = &ptab[i];
			break;
		}
	}
	if (!pe) {
		pe = &ptab[1];                  /* A4, same fallback as page_pixels */
	}

	a_str(b, 0x44, "media-supported", pe->kw);
	a_str(b, 0x44, "media-default", pe->kw);
	a_str(b, 0x44, "media-ready", pe->kw);

	/* Zero margins: the PWG/URF path is driven by the client's page size and
	 * the hardware keeps its ~4 mm unprintable border (declared 0 here has
	 * been the convention since media-col was added). */
	a_int(b, "media-bottom-margin-supported", 0);
	a_int(b, "media-left-margin-supported", 0);
	a_int(b, "media-right-margin-supported", 0);
	a_int(b, "media-top-margin-supported", 0);

	a_coll_begin(b, "media-size-supported");
	a_coll_int(b, "x-dimension", pe->w);
	a_coll_int(b, "y-dimension", pe->h);
	a_coll_end(b);

	a_coll_begin(b, "media-size");
	a_coll_int(b, "x-dimension", pe->w);
	a_coll_int(b, "y-dimension", pe->h);
	a_coll_end(b);

	/* media-col-database: the complete list of papers this queue accepts.
	 *
	 * This is where Apple's print dialog and the system paper setting actually
	 * read from -- media-supported (keywords) and media-size-supported (plain
	 * dimensions) are not enough. Measured on macOS 15: with those two present
	 * but this absent, Pages showed no paper size at all and System Settings
	 * could not display one, while Microsoft Word still offered A4 because it
	 * ships its own list.
	 *
	 * RFC 8010 section 3.1.6: begCollection carries value-length 0 and the set
	 * is delimited by endCollection -- do not "helpfully" backpatch a length. */
	a_coll_begin(b, "media-col-database");
	a_coll_key(b, "media-size");
	a_coll_begin(b, NULL);
	a_coll_int(b, "x-dimension", pe->w);
	a_coll_int(b, "y-dimension", pe->h);
	a_coll_end(b);
	a_coll_int(b, "media-bottom-margin", 0);
	a_coll_int(b, "media-left-margin", 0);
	a_coll_int(b, "media-right-margin", 0);
	a_coll_int(b, "media-top-margin", 0);
	a_coll_key(b, "media-type");
	a_str(b, 0x44, NULL, "stationery");
	a_coll_key(b, "media-source");
	a_str(b, 0x44, NULL, "auto");
	a_coll_end(b);

	/* Collection form of the default paper: ipptool, IPP Everywhere and
	 * Mopria clients request it before anything else. */
	a_coll_begin(b, "media-col-default");
	a_coll_key(b, "media-size");
	a_coll_begin(b, NULL);
	a_coll_int(b, "x-dimension", pe->w);
	a_coll_int(b, "y-dimension", pe->h);
	a_coll_end(b);
	a_coll_int(b, "media-bottom-margin", 0);
	a_coll_int(b, "media-left-margin", 0);
	a_coll_int(b, "media-right-margin", 0);
	a_coll_int(b, "media-top-margin", 0);
	a_coll_key(b, "media-type");
	a_str(b, 0x44, NULL, "stationery");
	a_coll_key(b, "media-source");
	a_str(b, 0x44, NULL, "auto");
	a_coll_end(b);

	/* media-col-ready: what is actually in the tray right now (the same
	 * sheet, margins included). Android's parser prefers this over
	 * media-ready when choosing the default media. */
	a_coll_begin(b, "media-col-ready");
	a_coll_key(b, "media-size");
	a_coll_begin(b, NULL);
	a_coll_int(b, "x-dimension", pe->w);
	a_coll_int(b, "y-dimension", pe->h);
	a_coll_end(b);
	a_coll_int(b, "media-bottom-margin", 0);
	a_coll_int(b, "media-left-margin", 0);
	a_coll_int(b, "media-right-margin", 0);
	a_coll_int(b, "media-top-margin", 0);
	a_coll_key(b, "media-type");
	a_str(b, 0x44, NULL, "stationery");
	a_coll_key(b, "media-source");
	a_str(b, 0x44, NULL, "auto");
	a_coll_end(b);

	{
		char info[128], hp[96];
		host_lit(hp, sizeof(hp));
		snprintf(info, sizeof(info), "http://%s/", hp);
		a_str(b, 0x45, "printer-more-info", info);
	}

	a_str(b, 0x44, "sides-supported", "one-sided");
	a_str(b, 0x44, "sides-default", "one-sided");
	/* print-quality is an enum (4 = normal per RFC 8011 §5.2.12), not a
	 * keyword: Windows' IPP class driver validates the value type and drops
	 * a mis-typed attribute, which makes the dialog fall back to "unknown". */
	a_enum(b, "print-quality-supported", 4);
	a_enum(b, "print-quality-default", 4);
	a_str(b, 0x44, "print-color-mode-supported", "monochrome");
	a_str(b, 0x44, "print-color-mode-default", "monochrome");

	a_str(b, 0x44, "ipp-versions-supported", "1.1");
	a_str(b, 0x44, NULL, "2.0");
	a_str(b, 0x47, "charset-supported", "utf-8");
	a_str(b, 0x47, "charset-configured", "utf-8");
	a_str(b, 0x48, "natural-language-configured", "en");
	/* Both spellings on purpose: "natural-language-supported" is the IPP/1.1
	 * attribute Windows and CUPS look for, the "generated-" one is RFC 3995.
	 * Only sending the latter was a real incompatibility. */
	a_str(b, 0x48, "natural-language-supported", "en");
	a_str(b, 0x48, "generated-natural-language-supported", "en");
	a_bool(b, "multiple-document-jobs-supported", 0);
	a_str(b, 0x44, "compression-supported", "none");
	a_str(b, 0x44, "pdl-override-supported", "attempted");

	/* operations-supported */
	a_enum(b, "operations-supported", OP_PRINT_JOB);
	a_enum(b, NULL, OP_VALIDATE_JOB);
	a_enum(b, NULL, OP_CREATE_JOB);
	a_enum(b, NULL, OP_SEND_DOCUMENT);
	a_enum(b, NULL, OP_CANCEL_JOB);
	a_enum(b, NULL, OP_GET_JOB_ATTRIBUTES);
	a_enum(b, NULL, OP_GET_JOBS);
	a_enum(b, NULL, OP_GET_PRINTER_ATTRS);
	a_enum(b, NULL, OP_CLOSE_JOB);

	/* job-creation-attributes-supported */
	a_str(b, 0x44, "job-creation-attributes-supported", "copies");
	a_str(b, 0x44, NULL, "document-format");
	a_str(b, 0x44, NULL, "job-name");
	a_str(b, 0x44, NULL, "media");
	a_str(b, 0x44, NULL, "sides");
	a_int(b, "copies-default", 1);
	a_int(b, "copies-supported", 1);

	if (ip.uuid[0]) {
		char u[96];
		snprintf(u, sizeof(u), "urn:uuid:%s", ip.uuid);
		a_str(b, 0x45, "printer-uuid", u);
	}
	a_int(b, "printer-up-time",
	      (int)(time(NULL) - ip.started) + 1);
	a_str(b, 0x41, "printer-device-id",
	      "MFG:Hewlett-Packard;MDL:HP LaserJet M1005;CMD:ACL;CLS:PRINTER");
}

/* ------------------------------------------------------------------ */
/* job responses                                                       */
/* ------------------------------------------------------------------ */

static void add_job_attrs(struct obuf *b, unsigned int job_id, int state)
{
	char uri[192];
	ob_u8(b, 0x02);                         /* job-attributes group */
	snprintf(uri, sizeof(uri), "/jobs/%u", job_id);
	{
		char full[256];
		printer_uri(full, sizeof(full), uri);
		a_str(b, 0x45, "job-uri", full);
	}
	a_int(b, "job-id", (int)job_id);
	a_str(b, 0x42, "job-name", "martis-print job");
	a_enum(b, "job-state", state);
	a_str(b, 0x44, "job-state-reasons", "none");
}

/* Map an IPP document-format (or the first bytes) to a pipeline format. */
static const char *fmt_from(const char *mime, const unsigned char *magic,
                            size_t mlen)
{
	if (mime && *mime) {
		if (contains_ci(mime, "pdf")) {
			return "pdf";
		}
		if (contains_ci(mime, "postscript")) {
			return "ps";
		}
		if (contains_ci(mime, "jpeg") || contains_ci(mime, "jpg")) {
			return "jpeg";
		}
		if (contains_ci(mime, "pbm")) {
			return "pbm";
		}
		/* Windows-only formats. Neither can be handed to Ghostscript, but
		 * they must be told apart from "raw" so the bytes are captured
		 * instead of being pushed at the printer (see submit_doc). */
		if (contains_ci(mime, "pwg-raster")) {
			return "pwg";
		}
		/* Apple Raster: same idea, different header. Kept separate so a
		 * URF stream is reported as URF instead of a broken PWG page. */
		if (contains_ci(mime, "urf")) {
			return "urf";
		}
		if (contains_ci(mime, "xps")) {
			return "xps";
		}
	}
	/* PWG Raster / Apple Raster sync words. Clients frequently send no
	 * document-format at all (the Windows PWG Raster driver does exactly
	 * that), so the magic has to be enough on its own. */
	if (mlen >= 4 && memcmp(magic, "RaS2", 4) == 0) {
		return "pwg";
	}
	if (mlen >= 8 && memcmp(magic, "UNIRAST", 7) == 0) {
		return "urf";
	}
	if (mlen >= 4 && memcmp(magic, "%PDF", 4) == 0) {
		return "pdf";
	}
	if (mlen >= 2 && magic[0] == '%' && magic[1] == '!') {
		return "ps";
	}
	if (mlen >= 3 && magic[0] == 0xff && magic[1] == 0xd8 && magic[2] == 0xff) {
		return "jpeg";
	}
	if (mlen >= 2 && magic[0] == 'P' && (magic[1] == '4' || magic[1] == '5')) {
		return "pbm";
	}
	/* OPC package (a ZIP): XPS / OpenXPS and friends. The MIME type may be
	 * missing or wrong, the local file header never is. */
	if (mlen >= 4 && magic[0] == 'P' && magic[1] == 'K' &&
	    magic[2] == 3 && magic[3] == 4) {
		return "zip";
	}
	return "raw";
}

/* Hand one document to the print pipeline.
 * Returns ST_OK, or an IPP status code when the document cannot be accepted
 * (so the client gets a real answer instead of a generic server error). */
/* Copy a received document out of the spool file so it can be looked at
 * afterwards. The spool is unlinked as soon as the connection ends, so
 * without this an undecodable job leaves literally nothing behind -- the
 * log says "bad header" and there is no way to see what the header was.
 * Capped: /tmp is tmpfs and the whole point is to diagnose, not to archive. */
#define IPP_SAMPLE_MAX (1024 * 1024)
/* When /tmp/martis-dump exists the incoming raster of a job is kept in full
 * (up to this cap) as /tmp/martis-last.<fmt> -- see submit_doc(). tmpfs on a
 * 128 MB box cannot afford megabytes per job, so it is opt-in via a marker
 * file that a reboot removes, never a config knob. */
#define IPP_DUMP_MAX   (16 * 1024 * 1024)

static size_t save_sample_cap(int fd, off_t off, size_t len, const char *path,
                              size_t cap)
{
	char buf[4096];
	size_t saved = 0;
	int ofd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (ofd < 0) {
		return 0;
	}
	if (len > cap) {
		len = cap;
	}
	if (lseek(fd, off, SEEK_SET) >= 0) {
		size_t left = len;
		while (left) {
			size_t take = left > sizeof(buf) ? sizeof(buf) : left;
			ssize_t n = read(fd, buf, take);
			if (n <= 0) {
				break;
			}
			if (write(ofd, buf, (size_t)n) != n) {
				break;
			}
			left -= (size_t)n;
			saved += (size_t)n;
		}
	}
	close(ofd);
	return saved;
}

static size_t save_sample(int fd, off_t off, size_t len, const char *path)
{
	return save_sample_cap(fd, off, len, path, IPP_SAMPLE_MAX);
}

/* ------------------------------------------------------------------ */
/* ipp.accept_unknown_ips whitelist                                    */
/* ------------------------------------------------------------------ */
/* Only peers listed here may trigger the ipp.accept_unknown pass-through.
 * Entries are IPv4/IPv6 addresses or CIDR prefixes, separated by commas or
 * whitespace. A whitelist that is empty (or all invalid) allows nobody: the
 * point of the option is to restrict a risky feature to known clients, so
 * "not configured" must fail closed. */
#define IPP_ALLOW_MAX 32

struct ip_allow {
	int  family;                /* AF_INET or AF_INET6 */
	unsigned char addr[16];     /* network byte order, zero padded */
	int  prefix;                /* 0..32 / 0..128 */
};

static struct ip_allow ip_allow[IPP_ALLOW_MAX];
static int ip_allow_n;

/* Parse one "addr" or "addr/prefix" token. Returns 0 on success. */
static int ip_allow_parse(const char *s, size_t len, struct ip_allow *out)
{
	char buf[128];
	char *slash;
	long prefix = -1;

	if (len == 0 || len >= sizeof(buf)) {
		return -1;
	}
	memcpy(buf, s, len);
	buf[len] = '\0';
	slash = strchr(buf, '/');
	if (slash) {
		char *end = NULL;
		*slash = '\0';
		prefix = strtol(slash + 1, &end, 10);
		if (!end || *end != '\0' || end == slash + 1 || prefix < 0) {
			return -1;
		}
	}

	struct in_addr a4;
	if (inet_pton(AF_INET, buf, &a4) == 1) {
		if (prefix < 0) {
			prefix = 32;
		}
		if (prefix > 32) {
			return -1;
		}
		memset(out, 0, sizeof(*out));
		out->family = AF_INET;
		memcpy(out->addr, &a4, 4);
		out->prefix = (int)prefix;
		return 0;
	}

	struct in6_addr a6;
	if (inet_pton(AF_INET6, buf, &a6) == 1) {
		if (prefix < 0) {
			prefix = 128;
		}
		if (prefix > 128) {
			return -1;
		}
		memset(out, 0, sizeof(*out));
		out->family = AF_INET6;
		memcpy(out->addr, &a6, 16);
		out->prefix = (int)prefix;
		return 0;
	}
	return -1;
}

/* Parse the configured list into ip_allow[]. Bad tokens are logged and
 * skipped rather than taking the whole list down (one typo should not
 * silently lock out every correctly listed client). */
static void ip_allow_load(const char *list)
{
	ip_allow_n = 0;
	if (!list) {
		return;
	}
	const char *p = list;
	while (*p) {
		while (*p == ',' || *p == ' ' || *p == '\t' ||
		       *p == '\r' || *p == '\n') {
			p++;
		}
		if (!*p) {
			break;
		}
		const char *start = p;
		while (*p && *p != ',' && *p != ' ' && *p != '\t' &&
		       *p != '\r' && *p != '\n') {
			p++;
		}
		size_t len = (size_t)(p - start);
		if (ip_allow_n >= IPP_ALLOW_MAX) {
			syslog(LOG_WARNING, "IPP: accept_unknown_ips has more than "
			       "%d entries; the rest are ignored", IPP_ALLOW_MAX);
			break;
		}
		if (ip_allow_parse(start, len, &ip_allow[ip_allow_n]) == 0) {
			ip_allow_n++;
		} else {
			syslog(LOG_WARNING, "IPP: accept_unknown_ips: invalid "
			       "entry \"%.*s\" ignored", (int)len, start);
		}
	}
	if (ip_allow_n > 0) {
		syslog(LOG_INFO, "IPP: accept_unknown_ips whitelist has %d "
		       "entry(ies)", ip_allow_n);
	}
}

/* Does the peer address fall inside any whitelist entry? IPv4-mapped IPv6
 * peers are matched against IPv4 entries too, so a dual-stack IPv6 listener
 * behaves the same as the IPv4 one. */
static int ip_allow_match(const struct sockaddr_storage *ss)
{
	unsigned char peer[16];
	int family;

	if (!ss) {
		return 0;
	}
	if (ss->ss_family == AF_INET) {
		const struct sockaddr_in *s = (const struct sockaddr_in *)ss;
		memset(peer, 0, sizeof(peer));
		memcpy(peer, &s->sin_addr, 4);
		family = AF_INET;
	} else if (ss->ss_family == AF_INET6) {
		const struct sockaddr_in6 *s = (const struct sockaddr_in6 *)ss;
		if (IN6_IS_ADDR_V4MAPPED(&s->sin6_addr)) {
			memset(peer, 0, sizeof(peer));
			memcpy(peer, &s->sin6_addr.s6_addr[12], 4);
			family = AF_INET;
		} else {
			memcpy(peer, &s->sin6_addr, 16);
			family = AF_INET6;
		}
	} else {
		return 0;
	}

	for (int i = 0; i < ip_allow_n; i++) {
		if (ip_allow[i].family != family) {
			continue;
		}
		int bits = ip_allow[i].prefix;
		int full = bits / 8;
		int rem = bits % 8;
		if (full && memcmp(peer, ip_allow[i].addr, (size_t)full) != 0) {
			continue;
		}
		if (rem) {
			unsigned char mask = (unsigned char)(0xff << (8 - rem));
			if ((peer[full] & mask) !=
			    (ip_allow[i].addr[full] & mask)) {
				continue;
			}
		}
		return 1;
	}
	return 0;
}

/* Numeric peer address for log lines ("?" if it cannot be formatted). */
static void peer_str(const struct sockaddr_storage *ss, char *out, size_t cap)
{
	out[0] = '\0';
	if (!ss) {
		snprintf(out, cap, "?");
		return;
	}
	if (ss->ss_family == AF_INET) {
		const struct sockaddr_in *s = (const struct sockaddr_in *)ss;
		if (inet_ntop(AF_INET, &s->sin_addr, out, (socklen_t)cap)) {
			return;
		}
	} else if (ss->ss_family == AF_INET6) {
		const struct sockaddr_in6 *s = (const struct sockaddr_in6 *)ss;
		if (inet_ntop(AF_INET6, &s->sin6_addr, out, (socklen_t)cap)) {
			return;
		}
	}
	snprintf(out, cap, "?");
}

static int submit_doc(int fd, off_t off, size_t doclen, const char *mime,
                      const struct sockaddr_storage *peer)
{
	unsigned char magic[8] = { 0 };
	size_t mlen = 0;

	if (doclen == 0) {
		return ST_BAD_REQUEST;
	}
	if (lseek(fd, off, SEEK_SET) < 0) {
		return ST_INTERNAL_ERROR;
	}
	ssize_t k = read(fd, magic, sizeof(magic));
	mlen = k > 0 ? (size_t)k : 0;

	/* Rewind: the pipeline reads this fd from the very first document byte.
	 * Without this the child starts 8 bytes in, gs never sees the %PDF header
	 * and burns CPU scanning for a document it will never find. */
	if (lseek(fd, off, SEEK_SET) < 0) {
		return ST_INTERNAL_ERROR;
	}

	const char *fmt = fmt_from(mime, magic, mlen);

	/* The client named no format we know (usually application/octet-stream
	 * with a payload no magic matched). Handing unknown bytes to the
	 * printer is how an XPS/PWG intermediate stream used to come out as a
	 * garbled page and an engine error: keep a copy for inspection and
	 * answer document-format-error. Only two opt-ins still pass them
	 * through: print.mode=raw, where the printer itself speaks whatever
	 * arrives, and ipp.accept_unknown=1 (off by default) for a special
	 * environment such as a legacy client that can only use IPP and sends
	 * the printer's native stream -- HP's Windows XP driver emitting QXQ
	 * is the motivating case. That flag is ignored in mode xqx: xqx feeds
	 * every job to Ghostscript, which is meaningless for unknown bytes.
	 * accept_unknown additionally requires the peer to be in
	 * ipp.accept_unknown_ips; an empty list allows nobody (fail closed). */
	if (strcmp(fmt, "raw") == 0 && strcmp(pj_mode(), "raw") != 0) {
		int allow = 0;
		const char *why = "";
		char pstr[64] = "";

		if (pj_accept_unknown()) {
			peer_str(peer, pstr, sizeof(pstr));
			if (strcmp(pj_mode(), "xqx") == 0) {
				why = " (ipp.accept_unknown has no effect in "
				      "print.mode=xqx)";
			} else if (ip_allow_match(peer)) {
				allow = 1;
			} else if (ip_allow_n == 0) {
				why = " (ipp.accept_unknown_ips is empty: no "
				      "client is allowed)";
			} else {
				why = " (client IP is not in "
				      "ipp.accept_unknown_ips)";
			}
		}

		if (allow) {
			syslog(LOG_WARNING, "IPP: unrecognised document of %zu bytes "
			       "(mime \"%s\", first bytes %02x %02x %02x %02x) "
			       "from %s passed straight to the printer "
			       "(ipp.accept_unknown=1)", doclen,
			       mime && *mime ? mime : "?",
			       magic[0], magic[1], magic[2], magic[3], pstr);
		} else {
			char bad[64];
			char from[80] = "";
			snprintf(bad, sizeof(bad), "/tmp/martis-unknown.bin");
			size_t saved = save_sample(fd, off, doclen, bad);
			if (pstr[0]) {
				snprintf(from, sizeof(from), " from %s", pstr);
			}
			syslog(LOG_WARNING, "IPP: unrecognised document of %zu bytes "
			       "(mime \"%s\", first bytes %02x %02x %02x %02x)%s; "
			       "saved %zu bytes to %s%s", doclen,
			       mime && *mime ? mime : "?",
			       magic[0], magic[1], magic[2], magic[3],
			       from, saved, bad, why);
			return ST_DOC_FORMAT;
		}
	}

	/* A colour-only engine (Color LaserJet 1600 class: pdl_tab.color == 1)
	 * needs 8 bpc CMYK without a header, exactly what bitcmyk produces on
	 * the Ghostscript path. No raster decoder here has a CMYK stage yet --
	 * they all emit 1bpp monochrome -- so such a job would either die in
	 * the encoder (it is not passed -c) or print a black-only page. Refuse
	 * it with a reason instead of taking it and producing nothing useful.
	 * The format is also not advertised in that case; this guard is for
	 * clients that cached the capabilities of another device. */
	if ((strcmp(fmt, "pwg") == 0 || strcmp(fmt, "urf") == 0) &&
	    pj_type_colour_only()) {
		syslog(LOG_WARNING, "IPP: %s refused: printer type %s is a "
		       "colour-only engine and the raster path has no CMYK stage "
		       "(enable Ghostscript rendering, or send PDF/PS)",
		       fmt, pj_pdl());
		return ST_DOC_FORMAT;
	}

	/* Raster input: the client has already drawn the page, so all that is
	 * left is unpacking it into the bitmap the encoder takes.
	 *
	 * Two flavours, same pipeline:
	 *   pwg  PWG Raster -- what Windows' IPP class driver sends
	 *   urf  Apple Raster -- what macOS / iOS send over AirPrint
	 *
	 * Neither touches Ghostscript, which is why both keep working with
	 * print.render=0 and on a device with no gs installed at all -- the
	 * 16 MB flash case, where gs cannot fit. Having both is what makes
	 * "driverless" true for every client family without an interpreter. */
	int is_urf = strcmp(fmt, "urf") == 0;
	if (strcmp(fmt, "pwg") == 0 || is_urf) {
		const char *what = is_urf ? "Apple Raster" : "PWG Raster";

		if (!pj_pdl_hostbased()) {
			syslog(LOG_WARNING, "IPP: %s needs a host-based printer, "
			       "this one speaks %s", what, pj_pdl());
			return ST_DOC_FORMAT;
		}
		/* Both need the encoder stage. Without it the decoded bitmap
		 * would be passed through untouched and the printer would get
		 * garbage. */
		if (!pj_encode_enabled()) {
			syslog(LOG_WARNING, "IPP: %s refused: no encoder stage "
			       "(print.mode=raw, or the %s binary is not "
			       "installed)", what, pj_pdl());
			return ST_DOC_FORMAT;
		}
		/* Both page headers carry their own rate -- PWG Raster in
		 * HWResolution, URF in its dpi field -- and each decoder
		 * scales an integer-divisor rate (e.g. 300 -> 600 dpi) or
		 * refuses a mismatch itself. The printer-resolution job
		 * attribute is only a hint: if the client states a rate that
		 * cannot be scaled to the encoder grid, refuse early. */
		int rx = ip.job_res_x > 0 ? ip.job_res_x : ip.dpi_x;
		int ry = ip.job_res_y > 0 ? ip.job_res_y : ip.dpi_y;
		if (!is_urf && (rx != ip.dpi_x || ry != ip.dpi_y)) {
			if (rx <= 0 || ry <= 0 || rx > ip.dpi_x ||
			    ry > ip.dpi_y || ip.dpi_x % rx != 0 ||
			    ip.dpi_y % ry != 0) {
				syslog(LOG_WARNING, "IPP: PWG Raster at %dx%d dpi "
				       "cannot be scaled to the device's %dx%d dpi "
				       "-- refused", rx, ry, ip.dpi_x, ip.dpi_y);
				return ST_DOC_FORMAT;
			}
		}
		char tmpl[] = "/tmp/martis-raster-XXXXXX";
		int pfd = mkstemp(tmpl);
		if (pfd < 0) {
			return ST_INTERNAL_ERROR;
		}
		unlink(tmpl);
		if (lseek(fd, off, SEEK_SET) < 0) {
			close(pfd);
			return ST_INTERNAL_ERROR;
		}
		int pages = is_urf ? urf_to_pbm(fd, pfd, ip.dpi_x)
		                   : pwg_to_pbm(fd, pfd, ip.dpi_x);
		if (pages <= 0) {
			/* Keep a copy: a log line alone cannot say what the
			 * client actually sent, and the spool file is unlinked
			 * as soon as this request is done. */
			char bad[48];
			snprintf(bad, sizeof(bad), "/tmp/martis-bad.%s", fmt);
			size_t saved = save_sample(fd, off, doclen, bad);
			syslog(LOG_WARNING, "IPP: %s not decodable; saved %zu of "
			       "%zu bytes to %s", what, saved, doclen, bad);
			close(pfd);
			return ST_DOC_FORMAT;
		}
		off_t psz = lseek(pfd, 0, SEEK_END);
		if (psz <= 0 || lseek(pfd, 0, SEEK_SET) < 0) {
			close(pfd);
			return ST_INTERNAL_ERROR;
		}
		/* Opt-in capture for diagnosing a real client's raster (see
		 * IPP_DUMP_MAX): a printer-side complaint like "content is tiny"
		 * cannot be answered from the log line alone. */
		if (access("/tmp/martis-dump", F_OK) == 0) {
			char keep[64];
			snprintf(keep, sizeof(keep), "/tmp/martis-last.%s", fmt);
			size_t s = save_sample_cap(fd, off, doclen, keep,
			                           IPP_DUMP_MAX);
			syslog(LOG_NOTICE, "IPP: kept incoming %s sample: %zu of "
			       "%zu bytes -> %s", what, s, doclen, keep);
		}
		if (pj_submit_fd(pfd, "pbm", (size_t)psz) != 0) {
			close(pfd);
			return ST_INTERNAL_ERROR;
		}
		syslog(LOG_INFO, "IPP: job %u accepted, %s %d page(s), %zu bytes "
		       "-> %ld bytes PBM", ip.job_seq, what, pages, doclen,
		       (long)psz);
		return ST_OK;
	}

	/* Everything else that is not printable: an XPS package (Windows
	 * occasionally sends one) or a bare zip. Keep it on disk instead of
	 * pushing it at the printer -- an XPS package fed to an XQX engine
	 * prints garbage or throws a hardware error and leaves nothing to work
	 * from, while a saved sample is exactly the input a decoder would need.
	 * The client gets a real answer (document-format-not-supported) rather
	 * than a job that silently produces nothing. */
	if (strcmp(fmt, "xps") == 0 || strcmp(fmt, "zip") == 0) {
		char path[96];
		snprintf(path, sizeof(path), "/tmp/martis-%s-%u.xps", fmt,
		         (unsigned)time(NULL));
		size_t saved = save_sample(fd, off, doclen, path);
		syslog(LOG_WARNING,
		       "IPP: %s document, %zu bytes (mime \"%s\") is not printable "
		       "yet; saved %zu bytes to %s",
		       fmt, doclen, mime && *mime ? mime : "?", saved, path);
		return ST_DOC_FORMAT;
	}

	/* Nothing renderable: rendering is switched off, or Ghostscript is not
	 * installed. Say so explicitly -- a "job accepted" that can never
	 * produce paper is the worst possible answer. */
	if ((strcmp(fmt, "pdf") == 0 || strcmp(fmt, "ps") == 0 ||
	     strcmp(fmt, "jpeg") == 0) && !pj_render_enabled()) {
		syslog(LOG_NOTICE, "IPP: rejected %s document: Ghostscript rendering "
		       "is off or gs is missing", fmt);
		return ST_DOC_FORMAT;
	}
	/* A bare bitmap needs the encoder stage only, which does not involve
	 * Ghostscript: allowed with gs absent, refused when the data path is a
	 * passthrough (there the encoder is skipped and `cat` would hand the
	 * PBM straight to the printer). */
	if (strcmp(fmt, "pbm") == 0 && !pj_encode_enabled()) {
		syslog(LOG_NOTICE, "IPP: rejected pbm document: no encoder stage");
		return ST_DOC_FORMAT;
	}

	/* printjob takes ownership of fd on success. doclen lets the pipeline
	 * stop at the end of the document instead of the end of the spool file
	 * -- an image/jpeg job is wrapped in a one-page PDF around exactly
	 * these bytes. */
	if (pj_submit_fd(fd, fmt, doclen) != 0) {
		return ST_INTERNAL_ERROR;
	}
	syslog(LOG_INFO, "IPP: job %u accepted, format %s, %zu bytes",
	       ip.job_seq, fmt, doclen);
	return ST_OK;
}

/* ------------------------------------------------------------------ */
/* connection handling                                                 */
/* ------------------------------------------------------------------ */

/* Say something when a client opens the port but does not speak plain HTTP.
 *
 * The Windows "add device" path can produce a WSD-style port, and its probe
 * may be TLS (ipps://) or a SOAP envelope; those used to die inside
 * read_head() without a single log line, so "the client says it cannot print
 * and the server log is empty" was impossible to diagnose. A normal HTTP
 * verb stays quiet, an empty connection and anything else is logged. */
static void log_first_bytes(int fd)
{
	unsigned char b[8] = { 0 };
	ssize_t n = recv(fd, b, sizeof(b), MSG_PEEK);
	if (n <= 0) {
		syslog(LOG_WARNING, "IPP: client connected but sent nothing");
		return;
	}
	if (b[0] == 0x16 && n >= 3 && b[1] == 0x03) {
		syslog(LOG_WARNING, "IPP: TLS ClientHello on the plain-HTTP port "
		       "(the client wants ipps://)");
		return;
	}
	if (memcmp(b, "POST", 4) == 0 || memcmp(b, "GET ", 4) == 0 ||
	    memcmp(b, "HEAD", 4) == 0 || memcmp(b, "PUT ", 4) == 0 ||
	    memcmp(b, "DELE", 4) == 0 || memcmp(b, "OPTI", 4) == 0) {
		return;                         /* ordinary HTTP */
	}
	syslog(LOG_WARNING, "IPP: unexpected first bytes "
	       "%02x %02x %02x %02x %02x %02x %02x %02x",
	       b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
}

/* Serve one HTTP request. The reader is owned by the caller so that bytes
 * which arrived after this request (pipelined, or the next one on a
 * persistent connection) are not thrown away.
 * Returns 1 when the connection may carry another request, 0 to close it. */
static int handle_conn(int cfd, struct rd *r,
                       const struct sockaddr_storage *peer)
{
	char head[IPP_HEAD_MAX];
	char method[8] = { 0 }, path[160] = { 0 }, ver[16] = { 0 };
	char te[64] = { 0 }, cls[32] = { 0 }, expect[64] = { 0 }, host[80] = { 0 };
	char conn[64] = { 0 }, ua[80] = { 0 };

	ip.keepalive = 0;
	ip.head_only = 0;

	log_first_bytes(cfd);
	if (read_head(r, head, sizeof(head)) < 0) {
		return 0;
	}
	if (sscanf(head, "%7s %159s %15s", method, path, ver) != 3) {
		return 0;
	}

	/* HTTP/1.1 keeps the connection open unless asked to close; HTTP/1.0 is
	 * the other way round. Getting this wrong is what makes a client that
	 * batches requests (the Windows port monitor does) see a reset in the
	 * middle of a session. */
	hdr_get(head, "Connection", conn, sizeof(conn));
	if (strcmp(ver, "HTTP/1.0") == 0) {
		ip.keepalive = conn[0] && contains_ci(conn, "keep-alive");
	} else {
		ip.keepalive = !(conn[0] && contains_ci(conn, "close"));
	}
	ip.head_only = (strcasecmp(method, "HEAD") == 0);

	hdr_get(head, "User-Agent", ua, sizeof(ua));
	hdr_get(head, "Host", host, sizeof(host));
	if (host[0]) {
		/* Strip the port, and the brackets of an IPv6 literal: every URI
		 * built later goes through host_lit(), which puts them back. */
		char h[80];
		const char *end = strchr(host, ']');
		if (host[0] == '[' && end) {
			copy_trunc(h, sizeof(h), host + 1, (size_t)(end - host - 1));
		} else {
			snprintf(h, sizeof(h), "%s", host);
			char *colon = strchr(h, ':');
			if (colon) {
				*colon = '\0';
			}
		}
		snprintf(ip.host, sizeof(ip.host), "%s", h);
	}

	if (strcasecmp(method, "POST") != 0) {
		http_simple(cfd, "text/html",
		            "<html><head><title>Martis Print</title></head>"
		            "<body><h1>Martis Print</h1>"
		            "<p>IPP endpoint: <code>/ipp/print</code> (port 631)<br>"
		            "Raw printing: port 9100</p></body></html>");
		return ip.keepalive;
	}

	hdr_get(head, "Expect", expect, sizeof(expect));
	if (expect[0] && contains_ci(expect, "100-continue")) {
		if (write_all(cfd, "HTTP/1.1 100 Continue\r\n\r\n", 25) != 0) {
			return 0;
		}
	}
	hdr_get(head, "Transfer-Encoding", te, sizeof(te));
	hdr_get(head, "Content-Length", cls, sizeof(cls));

	long clen = cls[0] ? strtol(cls, NULL, 10) : 0;
	char tmpl[] = "/tmp/martis-print-ipp-XXXXXX";
	int fd = mkstemp(tmpl);
	if (fd < 0) {
		send_ipp_error(cfd, 0, ST_INTERNAL_ERROR);
		ip.keepalive = 0;
		return 0;
	}
	unlink(tmpl);

	unsigned long total = 0;
	int brc = body_to_file(r, te, clen, fd, &total);
	if (brc != 0 || total == 0) {
		syslog(LOG_WARNING, "IPP: bad body (rc=%d, %lu bytes, "
		       "content-length=%ld)", brc, total, clen);
		close(fd);
		send_ipp_error(cfd, 0, ST_BAD_REQUEST);
		ip.keepalive = 0;
		return 0;
	}

	size_t want = total < IPP_ATTR_MAX ? (size_t)total : IPP_ATTR_MAX;
	unsigned char *buf = malloc(want);
	if (!buf) {
		close(fd);
		send_ipp_error(cfd, 0, ST_INTERNAL_ERROR);
		ip.keepalive = 0;
		return 0;
	}
	if (lseek(fd, 0, SEEK_SET) < 0 || read(fd, buf, want) != (ssize_t)want) {
		free(buf);
		close(fd);
		send_ipp_error(cfd, 0, ST_INTERNAL_ERROR);
		ip.keepalive = 0;
		return 0;
	}

	struct ipp_req q;
	if (parse_ipp(buf, want, &q) < 0) {
		syslog(LOG_WARNING, "IPP: unparsable request, %zu bytes, "
		       "first bytes %02x %02x %02x %02x",
		       want, want > 0 ? buf[0] : 0, want > 1 ? buf[1] : 0,
		       want > 2 ? buf[2] : 0, want > 3 ? buf[3] : 0);
		free(buf);
		close(fd);
		send_ipp_error(cfd, 0, ST_BAD_REQUEST);
		ip.keepalive = 0;
		return 0;
	}

	unsigned int id = q.id;
	/* Reply with the client's own IPP version: ipptool and iOS both treat a
	 * mismatched version in the response as a protocol error. Same for the
	 * language attributes -- Windows checks that they are echoed. */
	ip.req_maj = q.maj;
	ip.req_min = q.min;
	snprintf(ip.req_charset, sizeof(ip.req_charset), "%s", q.charset);
	snprintf(ip.req_lang, sizeof(ip.req_lang), "%s", q.lang);
	ip.job_res_x = q.res_x;
	ip.job_res_y = q.res_y;
	size_t doclen = total > q.attr_end ? (size_t)(total - q.attr_end) : 0;
	/* One line per request. Without it a client that fails before printing
	 * leaves no trace at all: the spooler just says "error" and the device
	 * log is empty. */
	/* media/print-scaling/UA make a client-side layout complaint readable
	 * from the log alone: a page rasterised for the wrong sheet shows up as
	 * media=na_letter... here while the tray print.paper says A4. */
	syslog(LOG_INFO, "IPP: %s %s op=0x%04x body=%lu doc=%zu fmt=%s "
	       "media=%s scaling=%s ua=\"%s\"",
	       method, path, q.op, total, doclen,
	       q.docfmt[0] ? q.docfmt : "(none)",
	       q.media[0] ? q.media : "(none)",
	       q.scaling[0] ? q.scaling : "(none)", ua);
	struct obuf b = { 0 };

	switch (q.op) {
	case OP_GET_PRINTER_ATTRS:
		resp_head(&b, ST_OK, id);
		add_printer_attrs(&b);
		ob_u8(&b, 0x03);
		send_ipp(cfd, &b);
		break;

	case OP_VALIDATE_JOB:
		resp_head(&b, ST_OK, id);
		ob_u8(&b, 0x03);
		send_ipp(cfd, &b);
		break;

	case OP_PRINT_JOB:
		ip.job_seq++;
		{
			int st = submit_doc(fd, (off_t)q.attr_end, doclen, q.docfmt,
			                    peer);
			if (st != ST_OK) {
				free(buf);
				close(fd);
				send_ipp_error(cfd, id, st);
				ip.keepalive = 0;
				return 0;
			}
		}
		resp_head(&b, ST_OK, id);
		add_job_attrs(&b, ip.job_seq, pj_active() ? 5 : 3);
		ob_u8(&b, 0x03);
		send_ipp(cfd, &b);
		fd = -1;
		break;

	case OP_CREATE_JOB:
		ip.job_seq++;
		resp_head(&b, ST_OK, id);
		add_job_attrs(&b, ip.job_seq, 3);
		ob_u8(&b, 0x03);
		send_ipp(cfd, &b);
		break;

	case OP_SEND_DOCUMENT:
		if (doclen == 0) {                      /* Close-Job style */
			resp_head(&b, ST_OK, id);
			add_job_attrs(&b, ip.job_seq ? ip.job_seq : 1, 9);
			ob_u8(&b, 0x03);
			send_ipp(cfd, &b);
			break;
		}
		{
			int st = submit_doc(fd, (off_t)q.attr_end, doclen, q.docfmt,
			                    peer);
			if (st != ST_OK) {
				free(buf);
				close(fd);
				send_ipp_error(cfd, id, st);
				ip.keepalive = 0;
				return 0;
			}
		}
		resp_head(&b, ST_OK, id);
		add_job_attrs(&b, ip.job_seq, pj_active() ? 5 : 3);
		ob_u8(&b, 0x03);
		send_ipp(cfd, &b);
		fd = -1;
		break;

	case OP_GET_JOB_ATTRIBUTES:
		resp_head(&b, ST_OK, id);
		add_job_attrs(&b, ip.job_seq ? ip.job_seq : 1,
		              pj_active() ? 5 : 9);
		ob_u8(&b, 0x03);
		send_ipp(cfd, &b);
		break;

	case OP_GET_JOBS:
		resp_head(&b, ST_OK, id);
		if (ip.job_seq) {
			add_job_attrs(&b, ip.job_seq, pj_active() ? 5 : 9);
		}
		ob_u8(&b, 0x03);
		send_ipp(cfd, &b);
		break;

	case OP_CANCEL_JOB:
	case OP_CANCEL_CURRENT_JOB:
		resp_head(&b, ST_NOT_POSSIBLE, id);
		ob_u8(&b, 0x03);
		send_ipp(cfd, &b);
		break;

	case OP_CLOSE_JOB:
		resp_head(&b, ST_OK, id);
		ob_u8(&b, 0x03);
		send_ipp(cfd, &b);
		break;

	default:
		resp_head(&b, ST_NOT_SUPPORTED, id);
		ob_u8(&b, 0x03);
		send_ipp(cfd, &b);
		break;
	}

	free(buf);
	if (fd >= 0) {
		close(fd);
	}
	(void)path;
	return ip.keepalive;
}

/* ------------------------------------------------------------------ */
/* public API                                                          */
/* ------------------------------------------------------------------ */

int ipp_init(const ipp_config_t *cfg)
{
	if (!cfg) {
		return -1;
	}
	for (int i = 0; i < IPP_CONN_MAX; i++) {
		cslot[i].fd = -1;
	}
	ip.port = cfg->port;
	snprintf(ip.name, sizeof(ip.name), "%s",
	         cfg->name && *cfg->name ? cfg->name : "Martis Print");
	snprintf(ip.model, sizeof(ip.model), "%s",
	         cfg->model && *cfg->model ? cfg->model : "HP LaserJet M1005");
	snprintf(ip.uuid, sizeof(ip.uuid), "%s", cfg->uuid ? cfg->uuid : "");
	snprintf(ip.location, sizeof(ip.location), "%s",
	         cfg->location ? cfg->location : "OpenWrt");
	ip.dev_state = cfg->dev_state;
	ip.started = time(NULL);
	ip.job_seq = 0;
	ip_allow_load(cfg->accept_unknown_ips);

	if (cfg->res && *cfg->res) {
		int x = 0, y = 0;
		if (sscanf(cfg->res, "%dx%d", &x, &y) == 2 && x > 0 && y > 0) {
			ip.dpi_x = x;
			ip.dpi_y = y;
		}
	}
	if (ip.port <= 0) {
		return 0;
	}

	/* One listener per family. The mDNS name Windows resolves carries an
	 * AAAA record (every OpenWrt box has a ULA and a link-local address), and
	 * the Windows port monitor dials IPv6 first without falling back to the A
	 * record, which is exactly "the printer is discovered but cannot be
	 * reached". iOS and Android retried over IPv4 and never showed it. */
	ip.listen_fd = pj_socket_listen(AF_INET, ip.port, 16);
	ip.listen6_fd = pj_socket_listen(AF_INET6, ip.port, 16);
	if (ip.listen_fd < 0 && ip.listen6_fd < 0) {
		syslog(LOG_WARNING, "IPP: bind :%d failed: %s", ip.port,
		       strerror(errno));
		ip.port = 0;
		return -1;
	}
	syslog(LOG_INFO, "IPP: listening on :%d (IPv4%s, printer \"%s\")",
	       ip.port, ip.listen6_fd >= 0 ? "+IPv6" : " only", ip.name);
	return 0;
}

int ipp_poll(int timeout_ms)
{
	struct pollfd p[2 + IPP_CONN_MAX];
	int map[2 + IPP_CONN_MAX];       /* -1 = listener, else cslot index */
	int np = 0;

	if (ip.listen_fd >= 0) {
		p[np].fd = ip.listen_fd;
		p[np].events = POLLIN;
		p[np].revents = 0;
		map[np++] = -1;
	}
	if (ip.listen6_fd >= 0) {
		p[np].fd = ip.listen6_fd;
		p[np].events = POLLIN;
		p[np].revents = 0;
		map[np++] = -1;
	}
	for (int i = 0; i < IPP_CONN_MAX; i++) {
		if (cslot[i].fd >= 0) {
			p[np].fd = cslot[i].fd;
			p[np].events = POLLIN;
			p[np].revents = 0;
			map[np++] = i;
		}
	}
	if (np == 0) {
		if (timeout_ms > 0) {
			usleep((useconds_t)timeout_ms * 1000);
		}
		return 0;
	}

	int handled = 0;
	if (poll(p, (nfds_t)np, timeout_ms) > 0) {
		for (int i = 0; i < np; i++) {
			if (!(p[i].revents & (POLLIN | POLLHUP | POLLERR))) {
				continue;
			}
			if (map[i] < 0) {
				struct sockaddr_storage ss;
				socklen_t sl = sizeof(ss);
				int cfd = accept(p[i].fd, (struct sockaddr *)&ss,
				                 &sl);
				if (cfd < 0) {
					continue;
				}
				char peer[64];
				if (getnameinfo((struct sockaddr *)&ss, sl, peer,
				                sizeof(peer), NULL, 0,
				                NI_NUMERICHOST) != 0) {
					snprintf(peer, sizeof(peer), "?");
				}
				syslog(LOG_INFO, "IPP: connection from %s", peer);
				int slot = -1;
				for (int k = 0; k < IPP_CONN_MAX; k++) {
					if (cslot[k].fd < 0) {
						slot = k;
						break;
					}
				}
				if (slot < 0) {         /* all slots busy */
					close(cfd);
					continue;
				}
				struct timeval tv = { IPP_IO_TIMEOUT, 0 };
				setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv,
				           sizeof(tv));
				setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv,
				           sizeof(tv));
				cslot[slot].fd = cfd;
				cslot[slot].r = (struct rd){ .fd = cfd, .pos = 0,
				                             .n = 0 };
				cslot[slot].peer = ss;
				cslot[slot].last = time(NULL);
				handled = 1;
				continue;
			}

			int k = map[i];
			if (!handle_conn(cslot[k].fd, &cslot[k].r,
			                 &cslot[k].peer) ||
			    !ip.keepalive) {
				close(cslot[k].fd);
				cslot[k].fd = -1;
			} else {
				cslot[k].last = time(NULL);
			}
			handled = 1;
		}
	}

	time_t now = time(NULL);
	for (int i = 0; i < IPP_CONN_MAX; i++) {
		if (cslot[i].fd >= 0 && now - cslot[i].last >= IPP_CONN_IDLE_S) {
			close(cslot[i].fd);
			cslot[i].fd = -1;
		}
	}
	return handled;
}

void ipp_shutdown(void)
{
	if (ip.listen_fd >= 0) {
		close(ip.listen_fd);
		ip.listen_fd = -1;
	}
	if (ip.listen6_fd >= 0) {
		close(ip.listen6_fd);
		ip.listen6_fd = -1;
	}
	for (int i = 0; i < IPP_CONN_MAX; i++) {
		if (cslot[i].fd >= 0) {
			close(cslot[i].fd);
			cslot[i].fd = -1;
		}
	}
}
