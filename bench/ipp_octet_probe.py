#!/usr/bin/env python3
"""ipp_octet_probe.py - check application/octet-stream is advertised and safe.

    python bench/ipp_octet_probe.py HOST [PORT]

Checks, against a running daemon (device or a host-side test instance):
  1. Get-Printer-Attributes lists application/octet-stream in
     document-format-supported (last, so document-format-default stays the
     best format), and reports the whole list;
  2. Print-Job with document-format=application/octet-stream and bytes no
     magic recognises is refused with 0x040a (document-format-error) instead
     of being handed to the printer.

Exit status 0 when both hold.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                "..", "scripts", "client"))
import ipp_probe as P


def main():
    if len(sys.argv) < 2:
        sys.stderr.write(__doc__)
        return 2
    host = sys.argv[1]
    port = int(sys.argv[2]) if len(sys.argv) > 2 else 631
    uri = "ipp://%s/ipp/print" % host
    fails = 0

    status, attrs = P.get_printer_attributes(host, port)
    fmts = [a.value for a in attrs if a.name == "document-format-supported"]
    default = [a.value for a in attrs if a.name == "document-format-default"]
    if status == 0 and "application/octet-stream" in fmts:
        print("  [ OK ] document-format-supported has application/octet-stream")
    else:
        print("  [FAIL] application/octet-stream missing from %s" % fmts)
        fails += 1
    if fmts and default and default[0] == fmts[0]:
        print("  [ OK ] document-format-default = %s" % default[0])
    else:
        print("  [FAIL] default %s != first supported %s"
              % (default, fmts[:1]))
        fails += 1

    doc = b"\x01\x02\x03\x04 definitely-not-a-print-format\n"
    req = P.ipp_request(P.OP_PRINT_JOB, 9, uri, doc=doc,
                        doc_format="application/octet-stream",
                        job_name="unknown-blob")
    line, _, body = P.http_post(host, port, req, timeout=30)
    st, _, _ = P.parse_response(body)
    if st == 0x040a:
        print("  [ OK ] unknown octet-stream refused: %s" % line)
    else:
        print("  [FAIL] unknown octet-stream answered %s (want 0x040a %s)"
              % (line, hex(st)))
        fails += 1
    print("result: fail=%d" % fails)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
