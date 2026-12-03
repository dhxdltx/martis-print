#!/bin/sh
# bench3: PDF input, image-heavy pages, corrupt input, and peak memory.
cd /tmp || exit 1
PS=/tmp/martis-print-new
F2X=/tmp/foo2xqx-new
GS=/usr/bin/gs

now() { cut -d' ' -f1 /proc/uptime; }
el()  { awk "BEGIN{printf \"%.2f\", $2-$1}"; }

sample_mem() {                            # $1 = file to append samples to
	while :; do
		awk '/MemAvailable/{print $2}' /proc/meminfo
		sleep 0.2
	done > "$1" 2>/dev/null
}

min_mem() { awk 'NR==1{m=$1} {if($1<m)m=$1} END{printf "%d", m}' "$1" 2>/dev/null; }

run_job() {                       # $1=tag $2=workers $3=doc $4=port
	tag=$1; w=$2; doc=$3; port=$4
	rm -f "/tmp/o.$tag.xqx" "/tmp/s.$tag.json" "/tmp/m.$tag"
	: > "/tmp/o.$tag.xqx"
	"$PS" -o "/tmp/s.$tag.json" -p "$port" -D "/tmp/o.$tag.xqx" -m auto \
		-R 1 -r 600x600 -P A4 -x "$F2X" -G "$GS" -B 0 -I 0 -T "$w" -i 600 &
	pid=$!
	sleep 2
	sample_mem "/tmp/m.$tag" &
	spid=$!
	t0=$(now)
	timeout 300 sh -c "cat '$doc' | nc 127.0.0.1 $port"
	rc=$?
	t1=$(now)
	kill $spid 2>/dev/null
	wait $spid 2>/dev/null
	echo "--- $tag: -T $w $(basename $doc) rc=$rc elapsed=$(el $t0 $t1)s mem_min=$(min_mem /tmp/m.$tag)kB"
	echo -n "    status: "
	grep -o '"workers": [0-9]*' "/tmp/s.$tag.json" | tr '\n' ' '
	grep -o '"failed": [0-9]*' "/tmp/s.$tag.json" | tr '\n' ' '
	echo -n "error: "
	grep -o '"last_error": "[^"]*"' "/tmp/s.$tag.json"
	echo "    output: $(wc -c < "/tmp/o.$tag.xqx") bytes"
	kill -9 $pid 2>/dev/null
	wait $pid 2>/dev/null
	sleep 1
}

echo "=== make a PDF from the 8-page PS (tests the gs PDF path)"
$GS -q -dBATCH -dNOPAUSE -sDEVICE=pdfwrite -sOutputFile=/tmp/p8.pdf /tmp/p8.ps
ls -l /tmp/p8.pdf

echo "=== PDF: 8 pages"
run_job pdf_auto 0 /tmp/p8.pdf 9121
run_job pdf_ser  1 /tmp/p8.pdf 9122

echo "=== image-heavy: 4 pages of halftoned noise"
run_job img_auto 0 /tmp/img4.ps 9123
run_job img_ser  1 /tmp/img4.ps 9124

echo "=== corrupt input (must fail cleanly, daemon must survive)"
rm -f /tmp/s.bad.json /tmp/o.bad.xqx; : > /tmp/o.bad.xqx
"$PS" -o /tmp/s.bad.json -p 9125 -D /tmp/o.bad.xqx -m auto -R 1 -r 600x600 \
	-P A4 -x "$F2X" -G "$GS" -B 0 -I 0 -T 0 -i 600 &
pid=$!
sleep 2
timeout 60 sh -c "printf 'this is not postscript at all\nXXXX' | nc 127.0.0.1 9125"
echo "corrupt rc=$?"
sleep 2
echo -n "corrupt status: "
grep -o '"failed": [0-9]*' /tmp/s.bad.json | tr '\n' ' '
grep -o '"last_error": "[^"]*"' /tmp/s.bad.json
echo "corrupt output: $(wc -c < /tmp/o.bad.xqx) bytes"
ps w | grep -c "martis-print-new" | tr -d '\n'; echo " martis-print-new processes (1 = alive, 0 = died)"
kill -9 $pid 2>/dev/null; wait $pid 2>/dev/null

echo "=== byte identity (only the XQX header timestamp may differ)"
for p in "pdf_ser pdf_auto" "img_ser img_auto"; do
	set -- $p
	n=$(cmp -l /tmp/o.$1.xqx /tmp/o.$2.xqx 2>/dev/null | wc -l)
	echo "$1 vs $2: $n differing bytes, sizes $(wc -c < /tmp/o.$1.xqx) / $(wc -c < /tmp/o.$2.xqx)"
done
echo "=== leftovers (must be empty)"
ps w | grep -E "martis-print-new|foo2xqx-new" | grep -v grep
echo "=== done"
