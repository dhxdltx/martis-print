#!/bin/sh
# bench4: steady state on a long job, dense pages, and the 1200 dpi memory
# clamp (where the pipeline must fall back to a single encoder).
cd /tmp || exit 1
PS=/tmp/martis-print-new
F2X=/tmp/foo2xqx-new
GS=/usr/bin/gs

now() { cut -d' ' -f1 /proc/uptime; }
el()  { awk "BEGIN{printf \"%.2f\", $2-$1}"; }

run_job() {                       # $1=tag $2=workers $3=doc $4=port $5=res
	tag=$1; w=$2; doc=$3; port=$4; res=${5:-600x600}
	rm -f "/tmp/o.$tag.xqx" "/tmp/s.$tag.json"
	: > "/tmp/o.$tag.xqx"
	"$PS" -o "/tmp/s.$tag.json" -p "$port" -D "/tmp/o.$tag.xqx" -m auto \
		-R 1 -r "$res" -P A4 -x "$F2X" -G "$GS" -B 0 -I 0 -T "$w" -i 600 &
	pid=$!
	sleep 2
	t0=$(now)
	timeout 600 sh -c "cat '$doc' | nc 127.0.0.1 $port"
	rc=$?
	t1=$(now)
	echo "--- $tag: -T $w -r $res $(basename $doc) rc=$rc elapsed=$(el $t0 $t1)s"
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

echo "=== 24 pages (steady state, window/back-pressure exercise)"
run_job a24 0 /tmp/p24.ps 9131
run_job s24 1 /tmp/p24.ps 9132

echo "=== 8 dense pages (60 text lines + chart per page)"
run_job ad8 0 /tmp/p8dense.ps 9133
run_job sd8 1 /tmp/p8dense.ps 9134

echo "=== 1200 dpi, 2 pages: worker count must fall back to 1 (memory clamp)"
run_job a1200 0 /tmp/p2.ps 9135 1200x1200
run_job s1200 1 /tmp/p2.ps 9136 1200x1200

echo "=== byte identity (only the XQX header timestamp may differ)"
for p in "s24 a24" "sd8 ad8" "s1200 a1200"; do
	set -- $p
	n=$(cmp -l /tmp/o.$1.xqx /tmp/o.$2.xqx 2>/dev/null | wc -l)
	echo "$1 vs $2: $n differing bytes, sizes $(wc -c < /tmp/o.$1.xqx) / $(wc -c < /tmp/o.$2.xqx)"
done
echo "=== leftovers (must be empty)"
ps w | grep -E "martis-print-new|foo2xqx-new" | grep -v grep
echo "=== done"
