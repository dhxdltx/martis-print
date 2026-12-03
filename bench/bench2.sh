#!/bin/sh
# Render pipeline benchmark v2: serial vs page-parallel, file sink (no paper).
# Every job is wrapped in `timeout` so a regression can never hang the box.
cd /tmp || exit 1

PS=/tmp/martis-print-new
F2X=/tmp/foo2xqx-new
GS=/usr/bin/gs

now() { cut -d' ' -f1 /proc/uptime; }
el()  { awk "BEGIN{printf \"%.2f\", $2-$1}"; }

run_job() {                       # $1=tag $2=workers $3=doc $4=port
	tag=$1; w=$2; doc=$3; port=$4
	rm -f "/tmp/o.$tag.xqx" "/tmp/s.$tag.json"
	: > "/tmp/o.$tag.xqx"
	"$PS" -o "/tmp/s.$tag.json" -p "$port" -D "/tmp/o.$tag.xqx" -m auto \
		-R 1 -r 600x600 -P A4 -x "$F2X" -G "$GS" -B 0 -I 0 -T "$w" -i 600 &
	pid=$!
	sleep 2
	t0=$(now)
	timeout 300 sh -c "cat '$doc' | nc 127.0.0.1 $port"
	rc=$?
	t1=$(now)
	echo "--- $tag: -T $w doc=$doc ($(wc -c < "$doc") bytes) rc=$rc elapsed=$(el $t0 $t1)s"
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

run_job auto8 0 /tmp/p8.ps 9111
run_job ser8  1 /tmp/p8.ps 9112
run_job auto1 0 /tmp/p1.ps 9113
run_job ser1  1 /tmp/p1.ps 9114
run_job t4_8  4 /tmp/p8.ps 9115

echo "--- byte compare (serial vs parallel); only the embedded"
echo "    YYYYmmddHHMMSS timestamp in the XQX job frame may differ:"
echo -n "8p: "; cmp -l /tmp/o.ser8.xqx /tmp/o.auto8.xqx | wc -l
echo -n "1p: "; cmp -l /tmp/o.ser1.xqx /tmp/o.auto1.xqx | wc -l
echo -n "T4: "; cmp -l /tmp/o.ser8.xqx /tmp/o.t4_8.xqx | wc -l
echo "sizes: $(wc -c < /tmp/o.ser8.xqx) / $(wc -c < /tmp/o.auto8.xqx) / $(wc -c < /tmp/o.t4_8.xqx)"
echo "--- leftovers (must be empty)"
ps w | grep -E "martis-print-new|foo2xqx-new" | grep -v grep
ls /tmp/pjpage-* 2>/dev/null
echo "--- done"
