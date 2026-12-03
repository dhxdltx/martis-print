#!/bin/sh
# jpeg_e2e.sh - prove that a JPEG submitted over IPP really prints the page.
#
# The failure this guards against is the silent one ("job accepted, no paper"),
# so the check is not the IPP status: the daemon is pointed at a capture file
# and the bytes it hands to the printer are compared with the same content
# rendered by hand (gen_jpeg_pdf.py -> gs -> encoder). The only tolerated
# difference is the JobAttr timestamp.
#
#   ./jpeg_e2e.sh <host> photo.jpg [portrait.jpg ...]
#
# Needs ssh root@<host> with the daemon installed and python3 locally.
# The device/uci option is switched to a temp file and restored on exit.
set -e

HOST=$1
[ -n "$HOST" ] || { sed -n '2,14p' "$0"; exit 2; }
shift
[ $# -ge 1 ] || { echo "no jpeg given" >&2; exit 2; }

HERE=$(cd "$(dirname "$0")" && pwd)
export HERE
CAP=/tmp/jpeg_e2e_cap.prn
WORK=$(mktemp -d)
PROBE=$HERE/../scripts/client/ipp_probe.py
DEV=$(ssh root@"$HOST" 'uci get martis-print.print.device')
PAPER=$(ssh root@"$HOST" 'uci get martis-print.print.paper' | tr 'A-Z' 'a-z')
MARGIN=$(ssh root@"$HOST" 'uci get martis-print.print.margin 2>/dev/null || echo 0')
RES=$(ssh root@"$HOST" 'uci get martis-print.print.resolution')
TYPE=$(ssh root@"$HOST" 'uci get martis-print.print.type')
# type=auto is resolved by the daemon from the USB device ID; the reference
# pipeline has to use what is actually running, not the requested value.
EFF=$(ssh root@"$HOST" 'grep -o "\"printer_type\": \"[a-z0-9-]*\"" /var/run/martis-print/status.json | cut -d\" -f4')
[ -n "$EFF" ] && TYPE=$EFF

# The type decides whether there is a raster encoder stage at all.
case "$TYPE" in
    xqx)     ENC=foo2xqx ;;
    zjs*)    ENC=foo2zjs ;;
    hp)      ENC=foo2hp ;;
    qpdl*)   ENC=foo2qpdl ;;
    slx)     ENC=foo2slx ;;
    lava*)   ENC=foo2lava ;;
    hbpl2)   ENC=foo2hbpl2 ;;
    hiperc)  ENC=foo2hiperc ;;
    oak*)    ENC=foo2oak ;;
    spl)     ENC= ;;
    *)       ENC= ;;        # PCL / PCL XL / PostScript: gs writes the page
esac

restore() {
    ssh root@"$HOST" "uci set martis-print.print.device=$DEV; uci commit martis-print; \
        /etc/init.d/martis-print restart >/dev/null 2>&1; rm -f $CAP"
    # Left in place: the work dir lives under the OS temp dir. Deleting it
    # from here trips the "embedded drive prefix" guard on Windows.
    echo "restored device=$DEV  (captures in $WORK)"
}
trap restore EXIT INT TERM

PWPH=$(python3 -c "import sys; sys.path.insert(0,'$HERE'); import gen_jpeg_pdf as g; \
p=g.PAPER['$PAPER']; m=float('$MARGIN' or 0); \
print('%.4f %.4f' % (p[0]-2*m*72/25.4, p[1]-2*m*72/25.4))")
PW=$(echo "$PWPH" | cut -d' ' -f1)
PH=$(echo "$PWPH" | cut -d' ' -f2)
echo "host=$HOST type=$TYPE res=$RES paper=$PAPER margin=$MARGIN encoder=${ENC:-none}"
echo "printable area: $PW x $PH pt"

ssh root@"$HOST" "uci set martis-print.print.device=$CAP; uci commit martis-print; \
    /etc/init.d/martis-print restart >/dev/null 2>&1; : > $CAP"

fail=0
for jpg in "$@"; do
    echo "--- $(basename "$jpg")"
    before=$(ssh root@"$HOST" 'grep -o "\"total\": [0-9]*" /var/run/martis-print/status.json')
    ssh root@"$HOST" ": > $CAP"

    python3 "$HERE/gen_jpeg_pdf.py" "$jpg" /tmp/jpeg_ref.pdf >/dev/null
    scp -q "$jpg" /tmp/jpeg_ref.pdf root@"$HOST":/tmp/

    python3 "$PROBE" "$HOST" --print "$jpg" >/tmp/jpeg_ipp.txt 2>&1 || true
    status=$(grep -o 'status=0x[0-9a-f]*' /tmp/jpeg_ipp.txt || echo status=none)

    i=0
    while [ $i -lt 90 ]; do
        sleep 2
        i=$((i + 1))
        active=$(ssh root@"$HOST" 'grep -o "\"active\": [a-z]*" /var/run/martis-print/status.json')
        total=$(ssh root@"$HOST" 'grep -o "\"total\": [0-9]*" /var/run/martis-print/status.json')
        case "$active" in
            *false*) [ "$total" != "$before" ] && break ;;
        esac
    done
    failed=$(ssh root@"$HOST" 'grep -o "\"failed\": [0-9]*" /var/run/martis-print/status.json')

    ssh root@"$HOST" "cd /tmp && gs -q -dBATCH -dNOPAUSE -sDEVICE=pbmraw -r$RES \
        -sPAPERSIZE=$PAPER -dFIXEDMEDIA -dDEVICEWIDTHPOINTS=$PW \
        -dDEVICEHEIGHTPOINTS=$PH -dFitPage -sOutputFile=- jpeg_ref.pdf \
        ${ENC:+| $ENC -r$RES} > /tmp/jpeg_ref.prn"

    # Fetch the two files with `ssh cat` rather than scp: on Windows the scp
    # destination path is translated and the file silently lands elsewhere.
    ssh root@"$HOST" "cat $CAP" > "$WORK/cap.bin"
    ssh root@"$HOST" "cat /tmp/jpeg_ref.prn" > "$WORK/ref.bin"
    if CAPF=$WORK/cap.bin REFF=$WORK/ref.bin STATUS=$status python3 - <<'PY'
import os, re, sys
a = open(os.environ["CAPF"], "rb").read()
b = open(os.environ["REFF"], "rb").read()
mask = lambda s: re.sub(rb'JobAttr4=\d+', b'JobAttr4=X', s)
ok = len(a) > 0 and mask(a) == mask(b)
print("  %s %s  cap=%d ref=%d" % (os.environ["STATUS"],
      "PAYLOAD IDENTICAL" if ok else "MISMATCH", len(a), len(b)))
sys.exit(0 if ok else 1)
PY
    then :; else fail=1; fi
    echo "  $failed"
done

[ $fail -eq 0 ] && echo "ALL IDENTICAL"
exit $fail
