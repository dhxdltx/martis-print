#!/usr/bin/env python3
"""
ipp_probe.py - minimal reference IPP client for Martis Print.

Two purposes:
  1. A debugging probe for client developers: query a printer's attributes,
     submit a PDF, dump the wire bytes.
  2. A readable reference implementation of the IPP subset the server
     actually implements (Get-Printer-Attributes / Print-Job / Get-Job-Attributes).

No third-party dependencies; Python 3.6+.

Examples
--------
  python3 ipp_probe.py 192.168.1.50
  python3 ipp_probe.py 192.168.1.50 --print report.pdf
  python3 ipp_probe.py 192.168.1.50 --print report.pdf --hexdump
  python3 ipp_probe.py 192.168.1.50 --raw report.pdf        # 9100 JetDirect
  python3 ipp_probe.py 192.168.1.50 --get-jobs

Exit codes: 0 ok, 1 transport error, 2 IPP status != ok.
"""

import argparse
import os
import socket
import struct
import sys

# --- IPP value tags we care about -------------------------------------------
TAG_OPERATION = 0x01
TAG_JOB = 0x02
TAG_END = 0x03
TAG_PRINTER = 0x04
TAG_UNSUPPORTED = 0x10
TAG_INTEGER = 0x21
TAG_BOOLEAN = 0x22
TAG_ENUM = 0x23
TAG_OCTET = 0x30
TAG_DATETIME = 0x31
TAG_RESOLUTION = 0x32
TAG_RANGE = 0x33
TAG_BEG_COLLECTION = 0x34
TAG_TEXT_LANG = 0x35
TAG_NAME_LANG = 0x36
TAG_END_COLLECTION = 0x37
TAG_TEXT = 0x41
TAG_NAME = 0x42
TAG_KEYWORD = 0x44
TAG_URI = 0x45
TAG_CHARSET = 0x47
TAG_LANGUAGE = 0x48
TAG_MIME = 0x49
TAG_MEMBER_NAME = 0x4A

OP_PRINT_JOB = 0x0002
OP_VALIDATE_JOB = 0x0004
OP_GET_JOB_ATTRIBUTES = 0x0009
OP_GET_JOBS = 0x000A
OP_GET_PRINTER_ATTRIBUTES = 0x000B

STATUS_NAMES = {
    0x0000: "successful-ok",
    0x0400: "client-error-bad-request",
    0x0404: "client-error-not-possible",
    0x0406: "client-error-not-found",
    0x040A: "client-error-document-format-error",
    0x0500: "server-error-internal-error",
    0x0501: "server-error-operation-not-supported",
}

JOB_STATES = {3: "pending", 4: "pending-held", 5: "processing", 9: "completed"}


# --- encoding ---------------------------------------------------------------
def _attr(tag, name, value):
    n = name.encode()
    v = value.encode() if isinstance(value, str) else value
    return bytes([tag]) + struct.pack(">H", len(n)) + n + struct.pack(">H", len(v)) + v


def ipp_request(op, request_id=1, printer_uri="", doc=b"", doc_format=None,
                user="ipp_probe", job_name=None, version=(2, 0)):
    """Build an IPP request body. `doc` goes right after end-of-attributes."""
    head = bytes([version[0], version[1]]) + struct.pack(">HI", op, request_id)
    attrs = bytes([TAG_OPERATION])
    attrs += _attr(TAG_CHARSET, "attributes-charset", "utf-8")
    attrs += _attr(TAG_LANGUAGE, "attributes-natural-language", "en")
    attrs += _attr(TAG_URI, "printer-uri", printer_uri)
    if user:
        attrs += _attr(TAG_NAME, "requesting-user-name", user)
    if job_name:
        attrs += _attr(TAG_NAME, "job-name", job_name)
    if doc_format:
        attrs += _attr(TAG_MIME, "document-format", doc_format)
    return head + attrs + bytes([TAG_END]) + doc


def http_post(host, port, body, path="/ipp/print", timeout=30):
    """POST one IPP body and return (http_status_line, headers, body)."""
    req = (("POST %s HTTP/1.1\r\n"
            "Host: %s:%d\r\n"
            "Content-Type: application/ipp\r\n"
            "Content-Length: %d\r\n"
            "Connection: close\r\n"
            "\r\n") % (path, host, port, len(body))).encode() + body
    with socket.create_connection((host, port), timeout=timeout) as s:
        s.settimeout(timeout)
        s.sendall(req)
        chunks = []
        while True:
            k = s.recv(65536)
            if not k:
                break
            chunks.append(k)
    raw = b"".join(chunks)
    head, _, payload = raw.partition(b"\r\n\r\n")
    lines = head.decode("latin1").split("\r\n")
    headers = {}
    for line in lines[1:]:
        if ":" in line:
            k, v = line.split(":", 1)
            headers[k.strip().lower()] = v.strip()
    return lines[0] if lines else "", headers, payload


# --- decoding ---------------------------------------------------------------
class Attr(object):
    __slots__ = ("group", "tag", "name", "value")

    def __init__(self, group, tag, name, value):
        self.group, self.tag, self.name, self.value = group, tag, name, value

    def __repr__(self):
        return "Attr(%r, 0x%02x, %r)" % (self.group, self.tag, self.value)


def _scalar(tag, val):
    if tag == TAG_INTEGER:
        return struct.unpack(">i", val)[0]
    if tag == TAG_BOOLEAN:
        return val != b"\x00"
    if tag == TAG_ENUM:
        return struct.unpack(">i", val)[0]
    if tag == TAG_RESOLUTION and len(val) >= 9:
        x, y = struct.unpack(">ii", val[:8])
        return "%dx%d dpi" % (x, y)
    if tag == TAG_RANGE and len(val) >= 8:
        lo, hi = struct.unpack(">ii", val[:8])
        return "%d..%d" % (lo, hi)
    if tag == TAG_DATETIME:
        return val.hex()
    if tag in (TAG_OCTET,):
        return "<%d bytes>" % len(val)
    return val.decode("utf-8", "replace")


def parse_response(body):
    """Return (status, request_id, [Attr]) from an IPP response body."""
    if len(body) < 8:
        raise ValueError("short IPP response (%d bytes)" % len(body))
    status, rid = struct.unpack(">HI", body[2:8])
    out = []
    group = None
    i = 8
    pending_name = None      # for successive values of the same attribute
    while i < len(body):
        tag = body[i]
        i += 1
        if tag == TAG_END:
            break
        if tag < 0x10:
            group = tag
            pending_name = None
            continue
        if i + 2 > len(body):
            break
        nlen = struct.unpack(">H", body[i:i + 2])[0]
        i += 2
        name = body[i:i + nlen].decode("utf-8", "replace")
        i += nlen
        if i + 2 > len(body):
            break
        vlen = struct.unpack(">H", body[i:i + 2])[0]
        i += 2
        val = body[i:i + vlen]
        i += vlen
        if name:
            pending_name = name
        elif pending_name:
            name = pending_name     # "additional value" record
        if tag == TAG_MEMBER_NAME:
            out.append(Attr(group, tag, name, val.decode("utf-8", "replace")))
            continue
        if tag == TAG_BEG_COLLECTION:
            out.append(Attr(group, tag, name, "{"))
            continue
        if tag == TAG_END_COLLECTION:
            out.append(Attr(group, tag, name, "}"))
            continue
        out.append(Attr(group, tag, name, _scalar(tag, val)))
    return status, rid, out


# --- operations -------------------------------------------------------------
def get_printer_attributes(host, port, dump_hex=False, timeout=30):
    uri = "ipp://%s/ipp/print" % host
    req = ipp_request(OP_GET_PRINTER_ATTRIBUTES, 1, uri)
    if dump_hex:
        print("--- request (%d bytes) ---" % len(req))
        for off in range(0, len(req), 16):
            print("  " + " ".join("%02x" % b for b in req[off:off + 16]))
    line, headers, body = http_post(host, port, req, timeout=timeout)
    status, rid, attrs = parse_response(body)
    print("HTTP  %s" % line)
    for k in ("content-type", "content-length"):
        if k in headers:
            print("      %s: %s" % (k, headers[k]))
    print("IPP   status=0x%04x (%s) request-id=%d"
          % (status, STATUS_NAMES.get(status, "?"), rid))
    print("--- attributes ---")
    for a in attrs:
        if a.tag == TAG_BEG_COLLECTION:
            print("  {")
        elif a.tag == TAG_END_COLLECTION:
            print("  }")
        elif a.tag == TAG_MEMBER_NAME:
            print("    .%s =" % a.value, end=" ")
        else:
            print("  %-36s %s" % (a.name, a.value))
    return status, attrs


def print_job(host, port, path, timeout=300):
    with open(path, "rb") as f:
        doc = f.read()
    if not doc:
        print("empty file", file=sys.stderr)
        return 2
    if doc[:4] == b"%PDF":
        mime = "application/pdf"
    elif doc[:2] == b"%!":
        mime = "application/postscript"
    else:
        mime = "application/octet-stream"
        print("warning: not PDF/PS; server may pass it through verbatim",
              file=sys.stderr)
    uri = "ipp://%s/ipp/print" % host
    req = ipp_request(OP_PRINT_JOB, 1, uri, doc=doc, doc_format=mime,
                      job_name=os.path.basename(path))
    line, headers, body = http_post(host, port, req, timeout=timeout)
    status, rid, attrs = parse_response(body)
    job = {}
    for a in attrs:
        if a.tag in (TAG_INTEGER, TAG_ENUM) and a.name in ("job-id", "job-state"):
            job[a.name] = a.value
    print("HTTP  %s" % line)
    print("IPP   status=0x%04x (%s)" % (status, STATUS_NAMES.get(status, "?")))
    if status == 0:
        print("job   id=%s state=%s (%s)" % (
            job.get("job-id", "?"), job.get("job-state", "?"),
            JOB_STATES.get(job.get("job-state"), "")))
        print("note  'accepted' is not 'printed': see 客户端开发指南.md §9-6")
    return 0 if status == 0 else 2


def get_jobs(host, port):
    uri = "ipp://%s/ipp/print" % host
    req = ipp_request(OP_GET_JOBS, 1, uri)
    _, _, body = http_post(host, port, req)
    status, _, attrs = parse_response(body)
    print("IPP   status=0x%04x (%s)" % (status, STATUS_NAMES.get(status, "?")))
    for a in attrs:
        if a.group == TAG_JOB:
            print("  %-20s %s" % (a.name or "(cont.)", a.value))
    return 0 if status == 0 else 2


def raw_9100(host, path, port=9100, timeout=300):
    with open(path, "rb") as f:
        doc = f.read()
    with socket.create_connection((host, port), timeout=timeout) as s:
        s.sendall(doc)
        try:
            s.shutdown(socket.SHUT_WR)
        except OSError:
            pass
        # The server never writes anything back; this just waits for close.
        while s.recv(4096):
            pass
    print("sent %d bytes to %s:%d (no response is expected)" % (len(doc), host, port))
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("host")
    ap.add_argument("--port", type=int, default=631)
    ap.add_argument("--print", dest="print_file", metavar="FILE",
                    help="submit FILE as a Print-Job")
    ap.add_argument("--get-jobs", action="store_true")
    ap.add_argument("--raw", metavar="FILE",
                    help="send FILE to port 9100 (JetDirect) instead of IPP")
    ap.add_argument("--hexdump", action="store_true",
                    help="dump the Get-Printer-Attributes request bytes")
    args = ap.parse_args()

    try:
        if args.raw:
            return raw_9100(args.host, args.raw)
        if args.print_file:
            return print_job(args.host, args.port, args.print_file)
        if args.get_jobs:
            return get_jobs(args.host, args.port)
        status, _ = get_printer_attributes(args.host, args.port, args.hexdump)
        return 0 if status == 0 else 2
    except (OSError, ValueError) as e:
        print("error: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
