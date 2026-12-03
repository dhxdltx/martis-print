#!/bin/sh
# Render pipeline benchmark: serial vs page-parallel, output to a file sink
# (needs no paper). Run on the router: sh /tmp/bench_pipeline.sh
cd /tmp || exit 1

PS=/tmp/martis-print-new
F2X=/tmp/foo2xqx-new
GS=/usr/bin/gs

run_job() {                       # $1=tag $2=workers $3=doc $4=port
	tag=$1; w=$2; doc=$3; port=$4
	rm -f "/tmp/o.$tag.xqx" "/tmp/s.$tag.json"
	: > "/tmp/o.$tag.xqx"
	"$PS" -o "/tmp/s.$tag.json" -p "$port" -D "/tmp/o.$tag.xqx" -m auto \
		-R 1 -r 600x600 -P A4 -x "$F2X" -G "$GS" -B 0 -I 0 -T "$w" -i 600 &
	pid=$!
	sleep 2
	echo "--- $tag: workers=$w doc=$doc ($(wc -c < "$doc") bytes)"
	time (cat "$doc" | nc 127.0.0.1 "$port")
	sleep 1
	echo -n "status: "
	grep -o '"workers": [0-9]*' "/tmp/s.$tag.json" | tr '\n' ' '
	grep -o '"total": [0-9]*' "/tmp/s.$tag.json" | tr '\n' ' '
	grep -o '"last_error": "[^"]*"' "/tmp/s.$tag.json"
	echo "output: $(wc -c < "/tmp/o.$tag.xqx") bytes"
	kill $pid 2>/dev/null
	wait $pid 2>/dev/null
	sleep 1
}

run_job ser1  1 /tmp/p8.ps 9105
run_job par2  2 /tmp/p8.ps 9106
run_job ser1b 1 /tmp/p1.ps 9107
run_job par2b 2 /tmp/p1.ps 9108
echo "--- byte compare (serial vs parallel, 8 pages)"
cmp /tmp/o.ser1.xqx /tmp/o.par2.xqx && echo "IDENTICAL" || echo "DIFFER"
cmp /tmp/o.ser1b.xqx /tmp/o.par2b.xqx && echo "IDENTICAL(1p)" || echo "DIFFER(1p)"
