import struct
import sys

sys.path.insert(0, r"C:/Users/Martis/WorkBuddy/2026-10-25-18-18-59/scripts/client")
import ipp_probe as P

HOST = sys.argv[1] if len(sys.argv) > 1 else "192.168.1.51"
DOC = sys.argv[2] if len(sys.argv) > 2 else "e2e.pwg"
URI = "ipp://%s:631/ipp/print" % HOST


def req(rid, doc=b"", fmt=None, res=None):
    head = bytes([2, 0]) + struct.pack(">HI", P.OP_PRINT_JOB, rid)
    a = bytes([P.TAG_OPERATION])
    a += P._attr(P.TAG_CHARSET, "attributes-charset", "utf-8")
    a += P._attr(P.TAG_LANGUAGE, "attributes-natural-language", "en")
    a += P._attr(P.TAG_URI, "printer-uri", URI)
    a += P._attr(P.TAG_NAME, "requesting-user-name", "res-test")
    if fmt:
        a += P._attr(P.TAG_MIME, "document-format", fmt)
    if res:
        a += P._attr(P.TAG_RESOLUTION, "printer-resolution",
                     struct.pack(">IIB", res, res, 3))
    return head + a + bytes([P.TAG_END]) + doc


def submit(name, doc, fmt=None, res=None):
    body = req(9, doc, fmt, res)
    line, hdrs, payload = P.http_post(HOST, 631, body, timeout=180)
    st, _, _ = P.parse_response(payload)
    print("%-40s %s ipp=0x%04x" % (name, line, st))
    return st


doc = open(DOC, "rb").read()
print("doc %s: %d bytes, magic %s" % (DOC, len(doc), doc[:4]))
submit("no document-format, no resolution", doc)
submit("document-format + 600x600", doc, "image/pwg-raster", 600)
submit("document-format + 300x300", doc, "image/pwg-raster", 300)
