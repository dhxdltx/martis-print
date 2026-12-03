#!/usr/bin/env python3
"""Create an instrumented copy of foo2xqx.c that reports stage timings.

Only used to find out where the per-page encode time actually goes on the
target hardware; never shipped.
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

# helper right after the last #include line
last_inc = 0
for m in re.finditer(r'^#include[^\n]*\n', s, re.M):
    last_inc = m.end()
s = s[:last_inc] + helper + s[last_inc:]

# 1) time cmyk_planes + per-plane encode
s = s.replace("""    cmyk_planes(plane, raw, w, h);
    for (i = 0; i < 4; ++i)
    {""", """    double _t0 = prof_now();
    cmyk_planes(plane, raw, w, h);
    fprintf(stderr, "PROF unpack=%.3f\\n", prof_now() - _t0);
    for (i = 0; i < 4; ++i)
    {
        double _tp = prof_now();""", 1)

s = s.replace("""	jbg_enc_out(&se[i]);
	jbg_enc_free(&se[i]);
    }

    if (Color2Mono)
	write_page(&chain[Color2Mono-1], NULL, NULL, NULL, ofp);
    else if (AnyColor)""", """	jbg_enc_out(&se[i]);
	jbg_enc_free(&se[i]);
	fprintf(stderr, "PROF enc%d=%.3f\\n", i, prof_now() - _tp);
    }

    {
	double _tw = prof_now();
	if (Color2Mono)
	    write_page(&chain[Color2Mono-1], NULL, NULL, NULL, ofp);
	else if (AnyColor)""", 1)

s = s.replace("""    else
	write_page(&chain[3], NULL, NULL, NULL, ofp);

    for (i = 0; i < 4; ++i)
	free(plane[i]);
    return 0;
}""", """	else
	    write_page(&chain[3], NULL, NULL, NULL, ofp);
	fprintf(stderr, "PROF write=%.3f anycolor=%d\\n", prof_now() - _tw, AnyColor);
    }

    for (i = 0; i < 4; ++i)
	free(plane[i]);
    return 0;
}""", 1)

# 2) time the raw page read/clip
s = s.replace("""	rc = read_and_clip_image(buf, rawBpl, rightBpl, 2, bpl, h, bpl, ifp);
	if (rc == EOF)
	    goto done;""", """	{ double _tr = prof_now();
	rc = read_and_clip_image(buf, rawBpl, rightBpl, 2, bpl, h, bpl, ifp);
	fprintf(stderr, "PROF read=%.3f\\n", prof_now() - _tr);
	}
	if (rc == EOF)
	    goto done;""", 1)

open(dst, "w", encoding="utf-8", errors="surrogateescape").write(s)
print("patched ->", dst)
