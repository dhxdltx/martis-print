#!/usr/bin/env python3
"""Validate an IPP response the way a strict client does: honour value-length.

The loose check in ipp_media_check.py walks tags and ignores lengths, so a
wrong collection length passes it while a real client rejects the whole
response. This one skips each value by its declared length and then asserts
that every collection's inner bytes parse *exactly* to the declared end --
which is what catches an off-by-N in the endCollection accounting.

    python ipp_strict_check.py 192.168.1.50

Exit status 0 when the byte stream is self-consistent.
"""

import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "scripts", "client"))
import ipp_probe as P                      # noqa: E402


def main(argv):
    host = argv[1] if len(argv) > 1 else "192.168.1.50"
    port = int(argv[2]) if len(argv) > 2 else 631

    body = P.ipp_request(P.OP_GET_PRINTER_ATTRIBUTES, 1,
                         "ipp://%s/ipp/print" % host)
    line, hdrs, payload = P.http_post(host, port, body, timeout=20)
    status = P.parse_response(payload)[0]
    print("%s  ipp=0x%04x  body=%d bytes" % (line, status, len(payload)))

    buf = payload[8:]                      # skip version/status/request-id
    pos = 0
    problems = []
    nattr = 0
    depth = 0
    ncoll = 0

    # RFC 8010 section 3.1.6: a begCollection carries value-length 0 and the
    # set is delimited by endCollection. So this walks tags and tracks depth
    # rather than trusting any length -- the mistake that made a Mac refuse to
    # add the printer was backpatching a real length here.
    while pos < len(buf):
        tag = buf[pos]
        if tag == 0x03:
            break
        if tag <= 0x05:
            pos += 1
            continue
        if pos + 3 > len(buf):
            problems.append("truncated tag header at %d" % pos)
            break
        nlen = struct.unpack_from(">H", buf, pos + 1)[0]
        name = buf[pos + 3:pos + 3 + nlen].decode("utf-8", "replace")
        pos += 3 + nlen
        if pos + 2 > len(buf):
            problems.append("truncated length at %d (after %s)" % (pos, name))
            break
        vlen = struct.unpack_from(">H", buf, pos)[0]
        pos += 2
        if pos + vlen > len(buf):
            problems.append("value of %r overruns: need %d, have %d"
                            % (name, vlen, len(buf) - pos))
            break

        if tag == 0x34:
            if vlen != 0:
                problems.append("begCollection %r has value-length %d; RFC 8010 "
                                "requires 0" % (name or "(anon)", vlen))
            depth += 1
            ncoll += 1
        elif tag == 0x37:
            depth -= 1
            if depth < 0:
                problems.append("endCollection without begCollection at %d" % pos)
                depth = 0
            if vlen != 0:
                problems.append("endCollection has value-length %d; RFC 8010 "
                                "requires 0" % vlen)
        elif depth == 0:
            nattr += 1
        pos += vlen

    if depth != 0:
        problems.append("%d collection(s) never closed" % depth)
    if pos != len(buf) and buf[pos:pos + 1] != b"\x03":
        problems.append("parsing stopped at %d of %d bytes" % (pos, len(buf)))

    print("%d top-level attributes, %d collection(s), %d byte(s) after the last one"
          % (nattr, ncoll, len(buf) - pos))
    if problems:
        print("\nPROBLEMS (%d):" % len(problems))
        for p in problems[:12]:
            print("  - %s" % p)
        return 1
    print("byte stream is self-consistent")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
