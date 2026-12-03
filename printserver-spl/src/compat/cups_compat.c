/*
 * cups_compat.c -- the slice of libcups that SpliX actually uses.
 *
 * Rationale: linking the real libcups drags in ~700 KB plus libpng to get
 * two readers that between them touch 13 functions.  This file implements
 * those 13, following CUPS 2.2's documented behaviour (verified against a
 * real libcups build with bench/ppdprobe.c):
 *
 *   - a PPD line "*Word1 Word2: value" is stored as name="Word1",
 *     spec="Word2" -- the first word is the *name*, not the spec;
 *   - a "*Default<Option>: <choice>" line marks that choice;
 *   - ppdPageSize() reports points and takes the margins from
 *     "*ImageableArea <name>: l b r t";
 *   - CUPS raster integers are written in **host byte order**, not network
 *     order, whatever the documentation says: cupsRasterWriteHeader2() on
 *     x86_64 emits the sync word as 33 53 61 52 (measured, not assumed).
 *     libcups copes on the read side by also accepting the byte-swapped
 *     sync; both our targets (x86_64, mipsel_24kc) are little-endian, so
 *     the reader below only implements the little-endian layout that
 *     pbm2raster produces.  A genuine big-endian raster would be rejected
 *     rather than silently mis-parsed.
 *   - the v1 page header is 420 bytes (64*4 string bytes, then 41 unsigned
 *     ints) and is a prefix of the 1796-byte version 2 header.
 *
 * Deliberately unsupported: destinations, IPP, HTTP, filters, compression
 * modes other than "none".  Nothing in this project needs them, and the
 * only writer of these streams is pbm2raster, which writes "none".
 *
 * Licence: GPL-2.0-or-later, like the rest of the martis-print tree.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <errno.h>

#include <cups/cups.h>
#include <cups/ppd.h>
#include <cups/raster.h>

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static char *xstrndup(const char *s, size_t n)
{
    char *r = malloc(n + 1);
    if (!r)
        return NULL;
    memcpy(r, s, n);
    r[n] = 0;
    return r;
}

static char *xstrdup(const char *s)
{
    return xstrndup(s ? s : "", s ? strlen(s) : 0);
}

/* Trim leading and trailing whitespace in place, return the new start. */
static char *trim(char *s)
{
    char *e;
    while (*s && isspace((unsigned char)*s))
        s++;
    e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1]))
        *--e = 0;
    return s;
}

/* ------------------------------------------------------------------ */
/* options string                                                      */
/* ------------------------------------------------------------------ */

int cupsParseOptions(const char *arg, int num_options, cups_option_t **options)
{
    const char *p = arg;
    /*
     * When num_options is 0 the caller's array is ignored, exactly as in
     * CUPS.  This matters: SpliX declares "cups_option_t *options;"
     * without initialising it and then calls cupsParseOptions(opt, 0,
     * &options), so reading *options here would mean realloc()ing a
     * stack garbage pointer.
     */
    cups_option_t *opt = num_options ? *options : NULL;
    int n = num_options;

    if (!options)
        return num_options;
    if (!arg) {
        if (!num_options)
            *options = NULL;
        return num_options;
    }

    while (*p) {
        const char *name, *value;
        int namelen, valuelen;
        cups_option_t *grown;

        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;

        name = p;
        while (*p && *p != '=' && *p != ' ' && *p != '\t')
            p++;
        namelen = p - name;
        if (namelen == 0) {           /* stray '=' or '"' */
            p++;
            continue;
        }

        value = "";
        valuelen = 0;
        if (*p == '=') {
            p++;
            if (*p == '"') {
                const char *close;
                p++;
                value = p;
                close = strchr(p, '"');
                if (close) {
                    valuelen = close - value;
                    p = close + 1;
                } else {
                    valuelen = strlen(value);
                    p = value + valuelen;
                }
            } else {
                value = p;
                while (*p && *p != ' ' && *p != '\t')
                    p++;
                valuelen = p - value;
            }
        }

        grown = realloc(opt, (n + 1) * sizeof(cups_option_t));
        if (!grown)
            return n;
        opt = grown;
        opt[n].name = xstrndup(name, namelen);
        opt[n].value = xstrndup(value, valuelen);
        n++;
    }

    *options = opt;
    return n;
}

void cupsFreeOptions(int num_options, cups_option_t *options)
{
    int i;
    if (!options)
        return;
    for (i = 0; i < num_options; i++) {
        free(options[i].name);
        free(options[i].value);
    }
    free(options);
}

/* ------------------------------------------------------------------ */
/* PPD                                                                 */
/* ------------------------------------------------------------------ */

#define ATTR_GROW 64

struct ppd_file_s
{
    ppd_attr_t *attrs;
    int nattrs, cattrs;

    ppd_choice_t *choices;
    int nchoices, cchoices;

    /* "*Default<Keyword>: <value>" pairs, keyword without the prefix. */
    char **defkey;
    char **defval;
    int ndef, cdef;

    ppd_size_t scratch;           /* handed out by ppdPageSize() */
};

static ppd_attr_t *ppd_add_attr(ppd_file_t *p)
{
    if (p->nattrs == p->cattrs) {
        int cap = p->cattrs ? p->cattrs * 2 : ATTR_GROW;
        ppd_attr_t *na = realloc(p->attrs, cap * sizeof(*na));
        if (!na)
            return NULL;
        p->attrs = na;
        p->cattrs = cap;
    }
    memset(&p->attrs[p->nattrs], 0, sizeof(ppd_attr_t));
    return &p->attrs[p->nattrs++];
}

static ppd_choice_t *ppd_add_choice(ppd_file_t *p, const char *keyword,
                                    const char *choice, const char *text,
                                    const char *code)
{
    ppd_choice_t *c;

    if (p->nchoices == p->cchoices) {
        int cap = p->cchoices ? p->cchoices * 2 : ATTR_GROW;
        ppd_choice_t *nc = realloc(p->choices, cap * sizeof(*nc));
        if (!nc)
            return NULL;
        p->choices = nc;
        p->cchoices = cap;
    }
    c = &p->choices[p->nchoices++];
    memset(c, 0, sizeof(*c));
    snprintf(c->keyword, sizeof(c->keyword), "%s", keyword);
    snprintf(c->choice, sizeof(c->choice), "%s", choice);
    snprintf(c->text, sizeof(c->text), "%s", text ? text : choice);
    snprintf(c->code, sizeof(c->code), "%s", code ? code : "");
    return c;
}

static void ppd_add_default(ppd_file_t *p, const char *keyword,
                            const char *value)
{
    if (p->ndef == p->cdef) {
        int cap = p->cdef ? p->cdef * 2 : ATTR_GROW;
        char **nk = realloc(p->defkey, cap * sizeof(char *));
        char **nv;
        if (!nk)
            return;
        p->defkey = nk;
        nv = realloc(p->defval, cap * sizeof(char *));
        if (!nv)
            return;
        p->defval = nv;
        p->cdef = cap;
    }
    p->defkey[p->ndef] = xstrdup(keyword);
    p->defval[p->ndef] = xstrdup(value);
    p->ndef++;
}

/*
 * Parse one "*..." line.  Everything outside such lines is ordinary
 * PostScript (the *OpenGroup UI text blobs) and is skipped.
 */
static void ppd_parse_line(ppd_file_t *p, char *line)
{
    char *word1, *word2, *colon, *value, *spec_end;
    char *save;
    ppd_attr_t *attr;

    line = trim(line);
    if (line[0] != '*')
        return;
    if (line[1] == '%')          /* "*% comment" */
        return;

    word1 = line + 1;
    word2 = NULL;

    /* First word runs to whitespace or ':'. */
    spec_end = word1;
    while (*spec_end && !isspace((unsigned char)*spec_end) && *spec_end != ':')
        spec_end++;

    if (*spec_end == ':') {
        colon = spec_end;
        *colon = 0;
    } else {
        char *w2;
        *spec_end = 0;
        w2 = spec_end + 1;
        while (*w2 == ' ' || *w2 == '\t')
            w2++;
        colon = w2;
        while (*colon && *colon != ':')
            colon++;
        if (!*colon)
            return;
        *colon = 0;
        word2 = trim(w2);
    }

    /* Value: everything after the colon, minus one layer of quotes. */
    value = colon + 1;
    while (*value == ' ' || *value == '\t')
        value++;
    value = trim(value);
    if (*value == '"') {
        size_t len = strlen(value);
        value++;
        if (len >= 2 && value[len - 2] == '"')
            value[len - 2] = 0;
        else if (value[len - 1] == '"')
            value[len - 1] = 0;
    }

    /* "*DefaultPageSize: Letter" marks the default for PageSize. */
    if ((!word2 || !*word2) && !strncmp(word1, "Default", 7) && word1[7])
        ppd_add_default(p, word1 + 7, value);

    /*
     * "*Option Choice/Text: code" is a choice, not an attribute.  CUPS
     * keeps those in a separate list, which is why
     * ppdFindAttr(ppd, "PageSize", NULL) returns NULL even though the PPD
     * is full of "*PageSize ..." lines -- SpliX depends on that (it wants
     * ppdFindMarkedChoice("PageSize") to give it "Letter", not a
     * PostScript fragment).  Verified with bench/ppdprobe2.c.
     */
    if (word2 && *word2 && strchr(word2, '/')) {
        char choice[PPD_MAX_NAME];
        const char *slash = strchr(word2, '/');
        size_t n = slash - word2;
        if (n >= sizeof(choice))
            n = sizeof(choice) - 1;
        memcpy(choice, word2, n);
        choice[n] = 0;
        ppd_add_choice(p, word1, choice, slash + 1, value);
        return;
    }

    attr = ppd_add_attr(p);
    if (!attr)
        return;
    snprintf(attr->name, sizeof(attr->name), "%s", word1);
    snprintf(attr->spec, sizeof(attr->spec), "%s", word2 ? word2 : "");
    snprintf(attr->value, sizeof(attr->value), "%s", value);
    (void)save;
}

ppd_file_t *ppdOpenFile(const char *filename)
{
    FILE *fp;
    ppd_file_t *p;
    char buf[8192];
    int i, j;

    if (!filename)
        return NULL;
    fp = fopen(filename, "r");
    if (!fp)
        return NULL;

    p = calloc(1, sizeof(*p));
    if (!p) {
        fclose(fp);
        return NULL;
    }

    while (fgets(buf, sizeof(buf), fp)) {
        char *nl = strpbrk(buf, "\r\n");
        if (nl)
            *nl = 0;
        ppd_parse_line(p, buf);
    }
    fclose(fp);

    /* Apply the defaults now; cupsMarkOptions() may override them later. */
    for (i = 0; i < p->nchoices; i++) {
        p->choices[i].marked = 0;
        for (j = 0; j < p->ndef; j++) {
            if (strcmp(p->defkey[j], p->choices[i].keyword))
                continue;
            if (strcmp(p->defval[j], p->choices[i].choice))
                continue;
            p->choices[i].marked = 1;
            break;
        }
    }

    return p;
}

void ppdClose(ppd_file_t *ppd)
{
    int i;
    if (!ppd)
        return;
    for (i = 0; i < ppd->ndef; i++) {
        free(ppd->defkey[i]);
        free(ppd->defval[i]);
    }
    free(ppd->defkey);
    free(ppd->defval);
    free(ppd->attrs);
    free(ppd->choices);
    free(ppd);
}

void ppdMarkDefaults(ppd_file_t *ppd)
{
    int i, j;

    if (!ppd)
        return;
    for (i = 0; i < ppd->nchoices; i++) {
        ppd->choices[i].marked = 0;
        for (j = 0; j < ppd->ndef; j++) {
            if (strcmp(ppd->defkey[j], ppd->choices[i].keyword))
                continue;
            if (strcmp(ppd->defval[j], ppd->choices[i].choice))
                continue;
            ppd->choices[i].marked = 1;
            break;
        }
    }
}

void cupsMarkOptions(ppd_file_t *ppd, int num_options, cups_option_t *options)
{
    int i, k;

    if (!ppd || !options)
        return;
    for (k = 0; k < num_options; k++) {
        for (i = 0; i < ppd->nchoices; i++) {
            if (strcasecmp(ppd->choices[i].keyword, options[k].name))
                continue;
            ppd->choices[i].marked =
                !strcasecmp(ppd->choices[i].choice, options[k].value);
        }
    }
}

ppd_attr_t *ppdFindAttr(ppd_file_t *ppd, const char *name, const char *spec)
{
    int i;
    if (!ppd)
        return NULL;
    for (i = 0; i < ppd->nattrs; i++) {
        if (name && strcasecmp(ppd->attrs[i].name, name))
            continue;
        if (spec && strcasecmp(ppd->attrs[i].spec, spec))
            continue;
        return &ppd->attrs[i];
    }
    return NULL;
}

ppd_choice_t *ppdFindMarkedChoice(ppd_file_t *ppd, const char *keyword)
{
    int i;
    if (!ppd || !keyword)
        return NULL;
    for (i = 0; i < ppd->nchoices; i++)
        if (ppd->choices[i].marked &&
            !strcasecmp(ppd->choices[i].keyword, keyword))
            return &ppd->choices[i];
    return NULL;
}

/* Extract the two floats of "/PageSize[a b]" from a setpagedevice dict. */
static int parse_ps_pair(const char *code, const char *key, float *a, float *b)
{
    const char *p;
    char tmpl[64];

    if (!code || !key)
        return 0;
    snprintf(tmpl, sizeof(tmpl), "/%s[", key);
    p = strstr(code, tmpl);
    if (!p) {
        /* also accept "/PageSize [ a b ]" and "/PageSize[ a b ]" */
        snprintf(tmpl, sizeof(tmpl), "/%s [", key);
        p = strstr(code, tmpl);
        if (!p)
            return 0;
    }
    p += strlen(tmpl);
    if (sscanf(p, "%f %f", a, b) != 2)
        return 0;
    return 1;
}

ppd_size_t *ppdPageSize(ppd_file_t *ppd, const char *name)
{
    char want[PPD_MAX_NAME] = "";
    ppd_choice_t *marked;
    int i;
    int have = 0;

    if (!ppd)
        return NULL;

    if (!name || !*name) {
        marked = ppdFindMarkedChoice(ppd, "PageSize");
        if (!marked)
            return NULL;
        snprintf(want, sizeof(want), "%s", marked->choice);
    } else {
        snprintf(want, sizeof(want), "%s", name);
    }

    /* "*PageSize A4/A4: "<</PageSize[595 842]/ImagingBBox null>>"" */
    for (i = 0; i < ppd->nchoices && !have; i++) {
        if (strcasecmp(ppd->choices[i].keyword, "PageSize"))
            continue;
        if (strcasecmp(ppd->choices[i].choice, want))
            continue;
        have = parse_ps_pair(ppd->choices[i].code, "PageSize",
                             &ppd->scratch.width, &ppd->scratch.length);
    }

    /* Older PPDs use "*PaperDimension A4/A4: "595 842"". */
    for (i = 0; i < ppd->nchoices && !have; i++) {
        if (strcasecmp(ppd->choices[i].keyword, "PaperDimension"))
            continue;
        if (strcasecmp(ppd->choices[i].choice, want))
            continue;
        have = sscanf(ppd->choices[i].code, "%f %f",
                      &ppd->scratch.width, &ppd->scratch.length) == 2;
    }

    if (!have)
        return NULL;

    snprintf(ppd->scratch.name, sizeof(ppd->scratch.name), "%s", want);

    /* Margins: "*ImageableArea A4/A4: "l b r t"" */
    ppd->scratch.left = 0;
    ppd->scratch.bottom = 0;
    ppd->scratch.right = ppd->scratch.width;
    ppd->scratch.top = ppd->scratch.length;

    for (i = 0; i < ppd->nchoices; i++) {
        float l, b, r, t;
        if (strcasecmp(ppd->choices[i].keyword, "ImageableArea"))
            continue;
        if (strcasecmp(ppd->choices[i].choice, want))
            continue;
        if (sscanf(ppd->choices[i].code, "%f %f %f %f", &l, &b, &r, &t) == 4) {
            ppd->scratch.left = l;
            ppd->scratch.bottom = b;
            ppd->scratch.right = r;
            ppd->scratch.top = t;
        }
        break;
    }

    return &ppd->scratch;
}

/* ------------------------------------------------------------------ */
/* CUPS raster, read side                                              */
/* ------------------------------------------------------------------ */

struct cups_raster_s
{
    int fd;
    unsigned page_left;   /* pixel bytes still unread on this page */
};

static unsigned le32(const unsigned char *b)
{
    return (unsigned)b[0] | ((unsigned)b[1] << 8) |
           ((unsigned)b[2] << 16) | ((unsigned)b[3] << 24);
}

static int read_all(int fd, unsigned char *buf, size_t len)
{
    size_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, buf + got, len - got);
        if (n <= 0)
            return (int)got;
        got += n;
    }
    return (int)got;
}

cups_raster_t *cupsRasterOpen(int fd, int mode)
{
    cups_raster_t *r;

    if (mode != CUPS_RASTER_READ)
        return NULL;
    r = calloc(1, sizeof(*r));
    if (!r)
        return NULL;
    r->fd = fd;
    return r;
}

void cupsRasterClose(cups_raster_t *r)
{
    free(r);
}

unsigned cupsRasterReadHeader(cups_raster_t *r, cups_page_header_t *h)
{
    /*
     * On the wire a page is: 4-byte sync ("RaS3"), then the 1796-byte
     * version 2 header, then cupsBytesPerLine * cupsHeight bytes of
     * pixels.  There is no length field, and every integer is
     * little-endian.  The caller's struct is the 420-byte version 1
     * header, which is a prefix of the version 2 one, so it is just a
     * memcpy of the first 420 bytes plus a little-endian fix-up.
     */
    unsigned char sync[4];
    unsigned char raw[1796];
    unsigned *words;
    unsigned magic;
    int i;

    if (!r || !h)
        return 0;

    if (read_all(r->fd, sync, 4) != 4)
        return 0;
    magic = le32(sync);
    if (magic != 0x52615333u && magic != 0x52615332u && magic != 0x52615331u)
        return 0;

    if (read_all(r->fd, raw, sizeof(raw)) != (int)sizeof(raw))
        return 0;

    memset(h, 0, sizeof(*h));
    memcpy(h, raw, sizeof(*h));

    words = (unsigned *)((char *)h + 256);
    for (i = 0; i < 41; i++)
        words[i] = le32(raw + 256 + i * 4);

    /* Uncompressed page: the reader can tell exactly where it ends. */
    r->page_left = h->cupsHeight * h->cupsBytesPerLine;
    return 1;
}

unsigned cupsRasterReadPixels(cups_raster_t *r, unsigned char *buf, unsigned len)
{
    int got;

    if (!r || !buf || !len)
        return 0;
    if (len > r->page_left)
        len = r->page_left;
    if (!len)
        return 0;

    got = read_all(r->fd, buf, len);
    if (got <= 0)
        return 0;
    r->page_left -= (unsigned)got;
    return (unsigned)got;
}
