#!/bin/bash
# End-to-end check for the PWG Raster path.
#
# For each sample: submit it over IPP as image/pwg-raster, capture the bytes the
# daemon writes to the printer, and compare them with what the *same* decoded
# page produces when handed to the encoder directly. The daemon is expected to
# be configured with device=/tmp/cap.prn (no printer attached); the script
# refuses to run otherwise, because writing to a real printer would waste paper
# and prove less.
#
#   ./pwg_e2e.sh 192.168.1.51 /tmp/jt t8 t24 tp3
#
# Each sample NAME needs NAME.pwg and NAME.pbm next to each other; NAME.pbm is
# the page as pixels, produced by gen_pwg.py without going through the decoder.
set -u

HOST=${1:?usage: pwg_e2e.sh HOST DIR NAME...}
DIR=${2:?usage: pwg_e2e.sh HOST DIR NAME...}
shift 2
NAMES=("$@")

HERE=$(cd "$(dirname "$0")" && pwd)
PROBE="$HERE/../scripts/client"

DEV=$(ssh root@"$HOST" 'uci -q get martis-print.print.device')
if [ "$DEV" != "/tmp/cap.prn" ]; then
    echo "refusing to run: device is '$DEV', expected /tmp/cap.prn" >&2
    echo "set it with: uci set martis-print.print.device=/tmp/cap.prn" >&2
    exit 2
fi

submit() {
    # $1 = pwg file on this machine
    python3 - "$HOST" "$1" "$PROBE" <<'PY'
import sys
host, path, probe = sys.argv[1], sys.argv[2], sys.argv[3]
sys.path.insert(0, probe)
import ipp_probe as P

doc = open(path, "rb").read()
uri = "ipp://%s/ipp/print" % host
body = P.ipp_request(P.OP_PRINT_JOB, 1, uri, doc=doc,
                     doc_format="image/pwg-raster",
                     job_name=path.rsplit("/", 1)[-1])
line, hdrs, payload = P.http_post(host, 631, body, timeout=300)
status, _, _ = P.parse_response(payload)
print("  %s  ipp=0x%04x  doc=%d" % (line, status, len(doc)))
sys.exit(0 if status == 0 else 1)
PY
}

# The daemon passes -p <DMPAPER> to foo2xqx now that the page header must name
# the tray's sheet; the reference encoder has to get the same code.
case "$(ssh root@"$HOST" 'uci -q get martis-print.print.paper' 2>/dev/null | tr A-Z a-z)" in
    letter) PAPER_CODE=1 ;; legal) PAPER_CODE=5 ;; executive) PAPER_CODE=7 ;;
    a3) PAPER_CODE=8 ;; a4|"") PAPER_CODE=9 ;; a5) PAPER_CODE=11 ;;
    b4) PAPER_CODE=12 ;; b5) PAPER_CODE=13 ;; *) PAPER_CODE=9 ;;
esac

fail=0
for name in "${NAMES[@]}"; do
    pg="$DIR/$name.pwg"
    pbm="$DIR/$name.pbm"
    if [ ! -f "$pg" ] || [ ! -f "$pbm" ]; then
        echo "$name: missing $pg or $pbm" >&2
        fail=1
        continue
    fi

    echo "=== $name"
    scp -q "$pbm" root@"$HOST":/tmp/ref_in.pbm || { fail=1; continue; }
    ssh root@"$HOST" ': > /tmp/cap.prn'

    before=$(ssh root@"$HOST" 'grep -o "\"total\": [0-9]*" /var/run/martis-print/status.json')
    submit "$pg" || { echo "  submit rejected"; fail=1; continue; }

    # wait for the pipeline to finish: active=false and total changed
    for _ in $(seq 1 40); do
        sleep 2
        now=$(ssh root@"$HOST" 'grep -o "\"active\": [a-z]*" /var/run/martis-print/status.json')
        tot=$(ssh root@"$HOST" 'grep -o "\"total\": [0-9]*" /var/run/martis-print/status.json')
        case "$now" in *false*) [ "$tot" != "$before" ] && break ;; esac
    done

    failed=$(ssh root@"$HOST" 'grep -o "\"failed\": [0-9]*" /var/run/martis-print/status.json')
    ssh root@"$HOST" 'foo2xqx -r600x600 -p'"$PAPER_CODE"' < /tmp/ref_in.pbm > /tmp/ref_out.prn'
    ssh root@"$HOST" 'cat /tmp/cap.prn' > "$DIR/cap_$name.bin"
    ssh root@"$HOST" 'cat /tmp/ref_out.prn' > "$DIR/ref_$name.bin"

    CAP="$DIR/cap_$name.bin" REF="$DIR/ref_$name.bin" python3 - "$name" "$failed" <<'PY'
import os, re, sys
a = open(os.environ["CAP"], "rb").read()
b = open(os.environ["REF"], "rb").read()
mask = lambda s: re.sub(rb'JobAttr4=\d+', b'JobAttr4=X', s)
ok = len(a) > 0 and mask(a) == mask(b)
print("  %s  cap=%d ref=%d  %s" % (sys.argv[1], len(a), len(b),
      "PAYLOAD IDENTICAL" if ok else "MISMATCH"))
sys.exit(0 if ok else 1)
PY
    [ $? -ne 0 ] && fail=1
    echo "  failed=$failed"
done

exit $fail
