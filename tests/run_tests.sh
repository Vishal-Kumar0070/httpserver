#!/usr/bin/env bash
# Integration tests: start the real server in each mode and talk to it over real sockets.
# Run from anywhere:  bash tests/run_tests.sh      (or: make test)
#
# Each check compares what the server ACTUALLY returned with what it SHOULD return.
# A test only means something if it could fail, so the tests aim at real files
# (a secret outside the document root, a sibling folder, /etc/passwd).
set -u
cd "$(dirname "$0")/.."

SERVER=./server
PORT=${PORT:-18080}
PASS=0
FAIL=0
SPID=""
TMP=$(mktemp -d)

cleanup() {
    [ -n "$SPID" ] && kill "$SPID" 2>/dev/null && wait "$SPID" 2>/dev/null
    rm -rf "$TMP"
}
trap cleanup EXIT

# ---- test site: docroot "site", a secret OUTSIDE it, and a sibling folder whose
# ---- name merely STARTS WITH the docroot's name ("site-evil" vs "site").
mkdir -p "$TMP/site" "$TMP/site-evil"
cp www/index.html www/style.css "$TMP/site/"
echo "top secret" > "$TMP/secret.txt"
echo "evil" > "$TMP/site-evil/x.txt"
head -c 200000 /dev/urandom > "$TMP/site/random.bin"

check() {  # check "name" "actual text" "expected substring"
    if [[ "$2" == *"$3"* ]]; then
        PASS=$((PASS + 1)); echo "  ok   $1"
    else
        FAIL=$((FAIL + 1)); echo "  FAIL $1"
        echo "         expected to contain: $3"
        echo "         got: ${2:0:300}"
    fi
}
check_not() {  # check_not "name" "actual text" "substring that must NOT appear"
    if [[ "$2" != *"$3"* ]]; then
        PASS=$((PASS + 1)); echo "  ok   $1"
    else
        FAIL=$((FAIL + 1)); echo "  FAIL $1 (must not contain: $3)"
    fi
}

# raw 'printf-format-string' [seconds-to-wait]
# Sends EXACT bytes over a TCP socket (curl would tidy paths and add headers).
raw() {
    exec 3<>"/dev/tcp/127.0.0.1/$PORT" || return 1
    printf "$1" >&3
    timeout "${2:-0.6}" cat <&3
    exec 3<&- 3>&-
}

code() { curl -s -o /dev/null -w '%{http_code}' --max-time 3 "$@"; }

start() {
    "$SERVER" --port "$PORT" --mode "$1" --root "$TMP/site" --timeout 2 --threads 4 >/dev/null 2>&1 &
    SPID=$!
    for _ in $(seq 60); do
        (exec 3<>"/dev/tcp/127.0.0.1/$PORT") 2>/dev/null && return 0
        sleep 0.1
    done
    echo "server failed to start"; exit 1
}

stop() {
    kill -INT "$SPID" 2>/dev/null
    wait "$SPID"; local rc=$?
    SPID=""
    check "[$1] clean shutdown on Ctrl+C (exit code 0)" "$rc" "0"
}

run_suite() {
    local mode=$1
    echo
    echo "=== mode: $mode ==="
    start "$mode"
    local base="http://localhost:$PORT"

    echo "-- static files"
    check "GET / is 200"                      "$(curl -si --max-time 3 $base/)" "HTTP/1.1 200 OK"
    check "index is text/html"                "$(curl -si --max-time 3 $base/)" "Content-Type: text/html"
    check "style.css is text/css"             "$(curl -si --max-time 3 $base/style.css)" "Content-Type: text/css"
    check "query string ignored"              "$(code "$base/style.css?v=2")" "200"
    check "missing file is 404"               "$(code $base/nothing.html)" "404"
    check "POST is 405"                       "$(code -X POST $base/)" "405"
    check "405 carries Allow header"          "$(curl -si --max-time 3 -X POST $base/)" "Allow: GET, HEAD"
    check "DELETE is 405"                     "$(code -X DELETE $base/)" "405"

    echo "-- path traversal (exact bytes via raw socket)"
    out=$(raw 'GET /../secret.txt HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n')
    check "../secret.txt is 403"              "$out" "403 Forbidden"
    check_not "secret contents not leaked"    "$out" "top secret"
    check "%2e%2e encoded is 403"             "$(raw 'GET /%%2e%%2e/secret.txt HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n')" "403 Forbidden"
    check "sibling folder site-evil is 403"   "$(raw 'GET /../site-evil/x.txt HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n')" "403 Forbidden"
    check "/etc/passwd via many .. is 403"    "$(raw 'GET /../../../../../../../../../etc/passwd HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n')" "403 Forbidden"
    check "//etc/passwd stays inside root"    "$(raw 'GET //etc/passwd HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n')" "404 Not Found"

    echo "-- malformed requests"
    check "garbage request line is 400"       "$(raw 'GARBAGE\r\n\r\n')" "400 Bad Request"
    check "HTTP/1.1 without Host is 400"      "$(raw 'GET / HTTP/1.1\r\n\r\n')" "400 Bad Request"
    check "HTTP/2.0 is 505"                   "$(raw 'GET / HTTP/2.0\r\nHost: x\r\n\r\n')" "505"
    check "HTTP/1.0 without Host is fine"     "$(raw 'GET / HTTP/1.0\r\n\r\n')" "200 OK"
    check "space before colon is 400"         "$(raw 'GET / HTTP/1.1\r\nHost : x\r\n\r\n')" "400 Bad Request"
    check "chunked request body is 501"       "$(raw 'GET / HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n')" "501"
    check "GET with a body is 400"            "$(raw 'GET / HTTP/1.1\r\nHost: x\r\nContent-Length: 5\r\n\r\nhello')" "400 Bad Request"
    big=$(head -c 10000 /dev/zero | tr '\0' a)
    check "10 KB header is 431"               "$(raw "GET / HTTP/1.1\\r\\nHost: x\\r\\nX-Big: $big\\r\\n\\r\\n")" "431"

    echo "-- HEAD and Date"
    head_len=$(curl -sI --max-time 3 $base/ | tr -d '\r' | grep -i '^content-length' | awk '{print $2}')
    get_len=$(curl -s --max-time 3 $base/ | wc -c)
    check "HEAD Content-Length equals GET body size" "$head_len" "$get_len"
    check_not "HEAD sends no body"            "$(raw 'HEAD / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n')" "<html>"
    check "HEAD on missing file is 404"       "$(code -I $base/nothing.html)" "404"
    dateline=$(curl -sI --max-time 3 $base/ | tr -d '\r' | grep -i '^date:')
    check "Date header is GMT"                "$dateline" "GMT"
    utc_hour=$(date -u +%H)
    check "Date header matches UTC clock"     "$dateline" "$utc_hour:"

    echo "-- binary integrity"
    curl -s --max-time 5 $base/random.bin -o "$TMP/out.bin"
    cmp -s "$TMP/site/random.bin" "$TMP/out.bin" && r=identical || r=DIFFERENT
    check "200 KB random file arrives identical" "$r" "identical"

    echo "-- keep-alive"
        check "curl reuses one connection for 2 requests" \
        "$(curl -s --max-time 3 -o /dev/null -o /dev/null -w '%{num_connects} ' $base/ $base/style.css)" "1 0"
    two=$(raw 'GET / HTTP/1.1\r\nHost: x\r\n\r\nGET /style.css HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n')
    check "pipelined requests: two 200 responses" "$(grep -c 'HTTP/1.1 200' <<<"$two")" "2"
    check "HTTP/1.1 defaults to keep-alive"   "$(raw 'GET / HTTP/1.1\r\nHost: x\r\n\r\n' 0.3)" "Connection: keep-alive"
    check "Connection: close is honoured"     "$(raw 'GET / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n')" "Connection: close"
    check "HTTP/1.0 closes by default"        "$(raw 'GET / HTTP/1.0\r\n\r\n')" "Connection: close"
    check "HTTP/1.0 + keep-alive header stays open" "$(raw 'GET / HTTP/1.0\r\nConnection: keep-alive\r\n\r\n' 0.3)" "Connection: keep-alive"

    echo "-- timeouts (server started with --timeout 2)"
    check "half a request gets 408"           "$(raw 'GET / HTTP/1.1\r\nHost: x\r\n' 3.5)" "408 Request Timeout"
    t0=$(date +%s.%N)
    exec 3<>"/dev/tcp/127.0.0.1/$PORT"; timeout 5 cat <&3 >/dev/null; exec 3<&- 3>&-
    t1=$(date +%s.%N)
    idle=$(awk -v a="$t0" -v b="$t1" 'BEGIN{d=b-a; print (d>=1.5 && d<=3.6) ? "closed-on-time" : "wrong-time(" d ")"}')
    check "idle connection closed silently after ~2s" "$idle" "closed-on-time"
    slow=$( ( trap '' PIPE; exec 3<>"/dev/tcp/127.0.0.1/$PORT"; res=open
              for _ in $(seq 10); do printf 'G' >&3 2>/dev/null || { res=closed; break; }; sleep 0.5; done
              echo $res ) 2>/dev/null )
    check "slowloris (1 byte / 0.5 s) cut off at the deadline" "$slow" "closed"

    echo "-- robustness"
    ( exec 4<>"/dev/tcp/127.0.0.1/$PORT"; sleep 3 ) &   # an idle client hogging one connection
    local idle_pid=$!
    sleep 0.3
    check "one idle client does not block others" "$(code $base/)" "200"
    wait "$idle_pid"   # wait ONLY for the idle client (a bare `wait` would also wait for the server)
    for _ in $(seq 40); do   # clients that ask for a big file and hang up immediately
        ( exec 3<>"/dev/tcp/127.0.0.1/$PORT"; printf 'GET /random.bin HTTP/1.1\r\nHost: x\r\n\r\n' >&3; exec 3>&- ) 2>/dev/null
    done
    kill -PIPE "$SPID" 2>/dev/null
    sleep 0.3
    check "server survives abrupt disconnects and a SIGPIPE" "$(code $base/)" "200"

    stop "$mode"
}

for m in thread pool epoll; do run_suite "$m"; done

echo
echo "================================"
echo "passed: $PASS   failed: $FAIL"
[ "$FAIL" -eq 0 ]
