#!/usr/bin/env python3
"""Dump the media attributes of an IPP printer as a tag tree.

Motivation: `media-supported` (a keyword list) is not what Apple's print dialog
builds its paper menu from -- it wants `media-size-supported`, a 1setOf
collection. Emitting a malformed collection is worse than emitting none (the
client silently drops it and falls back to Letter), so the structure has to be
verifiable without a Mac in the loop.

    python ipp_media_check.py 192.168.1.50

Exit status: 0 when every media-size-supporting collection has an integer
x-dimension and y-dimension, 1 otherwise.
"""

import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "scripts", "client"))
import ipp_probe as P                      # noqa: E402

TAG_NAMES = {
    0x21: "integer", 0x22: "boolean", 0x23: "enum", 0x34: "beginCollection",
    0x37: "endCollection", 0x4A: "memberAttrName", 0x44: "keyword",
    0x42: "nameWithLanguage", 0x48: "naturalLanguage", 0x45: "uri",
}

MEDIA_ATTRS = {
    "media-supported", "media-default", "media-ready", "media-size",
    "media-size-supported", "media-col-default", "media-col-database",
    "media-col-ready", "media-bottom-margin-supported",
    "media-left-margin-supported", "media-right-margin-supported",
    "media-top-margin-supported",
}


def parse_attrs(buf):
    """Yield (tag, name, value_bytes) tuples from an attribute group."""
    pos = 0
    out = []
    while pos < len(buf):
        tag = buf[pos]
        if tag == 0x03:                    # end-of-attributes
            break
        if tag <= 0x05:                    # group delimiter: one byte, no body
            pos += 1
            continue
        if pos + 3 > len(buf):
            break
        nlen = struct.unpack_from(">H", buf, pos + 1)[0]
        pos += 3
        name = buf[pos:pos + nlen].decode("utf-8", "replace")
        pos += nlen
        if pos + 2 > len(buf):
            break
        vlen = struct.unpack_from(">H", buf, pos)[0]
        pos += 2
        val = buf[pos:pos + vlen]
        pos += vlen
        out.append((tag, name, val))
    return out


def walk(val, depth=0, problems=None, seen=None):
    """Print a collection value as a tree and collect structural problems."""
    if problems is None:
        problems = []
    if seen is None:
        seen = []                          # member names of the current level
    pos = 0
    while pos < len(val):
        tag = val[pos]
        if pos + 3 > len(val):
            problems.append("truncated tag header at %d" % pos)
            return problems
        nlen = struct.unpack_from(">H", val, pos + 1)[0]
        pos += 3
        name = val[pos:pos + nlen].decode("utf-8", "replace")
        pos += nlen
        if pos + 2 > len(val):
            problems.append("truncated length at %d" % pos)
            return problems
        vlen = struct.unpack_from(">H", val, pos)[0]
        pos += 2
        v = val[pos:pos + vlen]
        pos += vlen

        pad = "  " * depth
        if tag == 0x34:
            print("%s+ collection %s" % (pad, name or "(anonymous)"))
            sub = walk(v, depth + 1, problems)
            if "x-dimension" not in sub or "y-dimension" not in sub:
                problems.append("collection %r lacks x/y-dimension (has %s)"
                                % (name or "?", sorted(sub)))
        elif tag == 0x37:
            print("%s- endCollection" % pad)
        elif tag == 0x4A:
            print("%s  member %s" % (pad, v.decode("utf-8", "replace")))
            seen.append(v.decode("utf-8", "replace"))
        elif tag == 0x21:
            print("%s  integer %s = %d" % (pad, name, struct.unpack(">i", v)[0]
                                           if len(v) == 4 else -1))
        else:
            txt = v.decode("utf-8", "replace")
            print("%s  %-16s %s" % (pad, TAG_NAMES.get(tag, hex(tag)), txt))
    return seen


def main(argv):
    if len(argv) < 2:
        print("usage: ipp_media_check.py HOST [PORT]", file=sys.stderr)
        return 2
    host = argv[1]
    port = int(argv[2]) if len(argv) > 2 else 631

    body = P.ipp_request(P.OP_GET_PRINTER_ATTRIBUTES, 1,
                         "ipp://%s/ipp/print" % host)
    line, hdrs, payload = P.http_post(host, port, body, timeout=20)
    status, rid, _ = P.parse_response(payload)
    print("%s  ipp=0x%04x" % (line, status))

    # attributes start after the 8-byte IPP header
    attrs = parse_attrs(payload[8:])
    problems = []
    found = set()

    last = None
    for tag, name, val in attrs:
        # Repeated values of a 1setOf carry an empty name; attribute them to
        # the previous named attribute or the listing silently shows one entry.
        if name:
            last = name
        cur = name or last
        if cur in MEDIA_ATTRS:
            found.add(cur)
            print("\n%s  (%s)" % (cur, TAG_NAMES.get(tag, hex(tag))))
            if tag == 0x34:
                walk(val, 1, problems)
            else:
                print("  %s" % val.decode("utf-8", "replace"))

    print("\nmedia attributes present: %s" % ", ".join(sorted(found)))
    if "media-size-supported" not in found:
        problems.append("media-size-supported missing -- Apple clients will "
                        "fall back to Letter")
    if problems:
        print("\nPROBLEMS:")
        for p in problems:
            print("  - %s" % p)
        return 1
    print("structure OK")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
