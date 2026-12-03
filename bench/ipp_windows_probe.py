#!/usr/bin/env python3
"""ipp_windows_probe.py - replay the request pattern a Windows PC uses.

The Windows "IPP class driver" differs from iOS/Android in three ways that all
matter to a hand-written IPP server:

  * it keeps the TCP connection open and sends
    Get-Printer-Attributes -> Validate-Job -> Print-Job down the same socket;
  * it marks the body of the POST with "Expect: 100-continue";
  * it connects to the mDNS host name, which on a dual-stack box resolves to
    an AAAA record first.

So a server that answers exactly one request per connection, or that only
listens on IPv4, works from every phone in the room and fails from Windows.
This script reproduces that sequence (keeping the connection open) and prints
what came back, so the failure shows up here instead of in the Windows
printer wizard.

Usage:
    python ipp_windows_probe.py 192.168.1.50 photo.jpg
    python ipp_windows_probe.py fd31:d38:33ef::1 photo.jpg      # IPv6
    python ipp_windows_probe.py fe80::1%eth0 photo.jpg          # link-local

Exit status: 0 = all three requests succeeded on one connection.
"""
import os
import socket
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                "..", "scripts", "client"))
import ipp_probe as P                                          # noqa: E402


class Conn(object):
    """One persistent HTTP/1.1 connection, like the Windows port monitor."""

    def __init__(self, host, port, timeout=60):
        self.host = host
        self.port = port
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.settimeout(timeout)
        self.buf = b""

    def _fill(self):
        k = self.sock.recv(65536)
        if not k:
            raise EOFError("server closed the connection")
        self.buf += k

    def _response(self):
        while b"\r\n\r\n" not in self.buf:
            self._fill()
        head, _, self.buf = self.buf.partition(b"\r\n\r\n")
        lines = head.decode("latin1").split("\r\n")
        status = lines[0]
        hdrs = {}
        for line in lines[1:]:
            if ":" in line:
                k, v = line.split(":", 1)
                hdrs[k.strip().lower()] = v.strip()
        if len(status.split()) > 1 and status.split()[1] == "100":
            return self._response()               # interim reply, read on
        n = int(hdrs.get("content-length", "0"))
        while len(self.buf) < n:
            self._fill()
        body, self.buf = self.buf[:n], self.buf[n:]
        return status, hdrs, body

    def post(self, body, expect_continue=True):
        # No Connection header: HTTP/1.1 means "keep it open", which is what
        # the port monitor relies on.
        req = ("POST /ipp/print HTTP/1.1\r\n"
               "Host: %s\r\n"
               "Content-Type: application/ipp\r\n"
               "Content-Length: %d\r\n"
               "%s"
               "\r\n") % (self.host_hdr(),
                          len(body),
                          "Expect: 100-continue\r\n" if expect_continue else "")
        self.sock.sendall(req.encode("latin1") + body)
        return self._response()

    def host_hdr(self):
        h = "[%s]" % self.host if ":" in self.host else self.host
        return "%s:%d" % (h, self.port)

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass


def uri_for(host, port):
    h = "[%s]" % host if ":" in host else host
    return "ipp://%s:%d/ipp/print" % (h, port)


def report(name, status_line, hdrs, body):
    status, _, attrs = P.parse_response(body)
    conn = hdrs.get("connection", "(none)")
    print("  %-24s %s  ipp=0x%04x  connection=%s"
          % (name, status_line, status, conn))
    return status, attrs


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    host = sys.argv[1]
    doc_path = sys.argv[2] if len(sys.argv) > 2 else None
    port = int(os.environ.get("IPP_PORT", "631"))

    print("target %s:%d (%s)" % (host, port, uri_for(host, port)))
    conn = Conn(host, port)
    ok = True
    uri = uri_for(host, port)

    try:
        st, hd, body = conn.post(P.ipp_request(P.OP_GET_PRINTER_ATTRIBUTES, 1, uri),
                                 expect_continue=False)
        status, attrs = report("Get-Printer-Attributes", st, hd, body)
        if status != 0:
            ok = False
        names = set(a.name for a in attrs)
        for want in ("natural-language-supported", "print-quality-supported",
                     "printer-up-time", "document-format-supported"):
            print("    %-32s %s" % (want, "present" if want in names else "MISSING"))
            if want not in names:
                ok = False

        st, hd, body = conn.post(P.ipp_request(P.OP_VALIDATE_JOB, 2, uri))
        status, _ = report("Validate-Job", st, hd, body)
        ok = ok and status == 0

        if doc_path:
            with open(doc_path, "rb") as f:
                doc = f.read()
            if doc[:4] == b"%PDF":
                fmt = "application/pdf"
            elif doc[:3] == b"\xff\xd8\xff":
                fmt = "image/jpeg"
            else:
                fmt = "application/octet-stream"
            req = P.ipp_request(P.OP_PRINT_JOB, 3, uri, doc=doc,
                                doc_format=fmt,
                                job_name=os.path.basename(doc_path))
            st, hd, body = conn.post(req)
            status, attrs = report("Print-Job (%s, %d B)" % (fmt, len(doc)),
                                   st, hd, body)
            ok = ok and status == 0
            for a in attrs:
                if a.name in ("job-id", "job-state"):
                    print("    %-32s %s" % (a.name, a.value))
    except (EOFError, OSError) as e:
        print("  FAILED: %s" % e)
        ok = False
    finally:
        conn.close()

    print("RESULT %s" % ("ok" if ok else "FAILED"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
