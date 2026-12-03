#!/usr/bin/env python3
"""Instrument the PBM path (the one the printer actually uses).

gs emits pbmraw -> foo2xqx pbm_pages() -> pbm_page() -> jbig encode.
Reports read / encode / write split so we know where to spend parallelism.
"""
import re
import sys

src, dst = sys.argv[1], sys.argv[2]
s = open(src, encoding="utf-8", errors="surrogateescape").read()

helper = r"""
#include <time.h>
static double prof_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}
"""
last_inc = 0
for m in re.finditer(r'^#include[^\n]*\n', s, re.M):
    last_inc = m.end()
s = s[:last_inc] + helper + s[last_inc:]

# --- pbm_pages: time the read and the page encode -------------------------
old = """	rc = read_and_clip_image(buf, rawBpl, rightBpl, 8, bpl, h, bpl16, ifp);
	if (rc == EOF)
	    error(1, "Premature EOF(pbm) on input stream\\n");"""
new = """	{ double _tr = prof_now();
	rc = read_and_clip_image(buf, rawBpl, rightBpl, 8, bpl, h, bpl16, ifp);
	fprintf(stderr, "PROF read=%.3f\\n", prof_now() - _tr); }
	if (rc == EOF)
	    error(1, "Premature EOF(pbm) on input stream\\n");"""
assert old in s
s = s.replace(old, new, 1)

old2 = """	else
	    pbm_page(buf, w, h, ofp);

	free(buf);"""
new2 = """	else {
	    double _te = prof_now();
	    pbm_page(buf, w, h, ofp);
	    fprintf(stderr, "PROF page=%.3f (%dx%d)\\n", prof_now() - _te, w, h);
	}

	free(buf);"""
assert old2 in s
s = s.replace(old2, new2, 1)

# --- pbm_page: split jbig encode from write_page --------------------------
old3 = """    jbg_enc_init(&se, w, h, 1, bitmaps, output_jbig, &chain);
    jbg_enc_options(&se, JbgOptions[0], JbgOptions[1],
\t\t\tJbgOptions[2], JbgOptions[3], JbgOptions[4]);
    jbg_enc_out(&se);
    jbg_enc_free(&se);

    write_page(&chain, NULL, NULL, NULL, ofp);

    return 0;
}"""
new3 = """    { double _tj = prof_now();
    jbg_enc_init(&se, w, h, 1, bitmaps, output_jbig, &chain);
    jbg_enc_options(&se, JbgOptions[0], JbgOptions[1],
		    JbgOptions[2], JbgOptions[3], JbgOptions[4]);
    jbg_enc_out(&se);
    jbg_enc_free(&se);
    fprintf(stderr, "PROF jbig=%.3f bytes=%ld\\n", prof_now() - _tj,
	    chain ? (long)chain->len : -1L); }

    { double _tw = prof_now();
    write_page(&chain, NULL, NULL, NULL, ofp);
    fprintf(stderr, "PROF wpage=%.3f\\n", prof_now() - _tw); }

    return 0;
}"""
assert old3 in s
s = s.replace(old3, new3, 1)

open(dst, "w", encoding="utf-8", errors="surrogateescape").write(s)
print("patched ->", dst)
