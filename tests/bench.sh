#!/usr/bin/env bash
# Benchmarks all three server modes with wrk at 100 and 1000 connections.
#   usage:  bash tests/bench.sh [seconds-per-run]      (default 15)
# Needs: wrk (sudo apt install wrk). Run from anywhere; results are printed as a table.
cd "$(dirname "$0")/.."
DUR=${1:-15}
PORT=8080
ulimit -n 10000          # one file descriptor per connection; the default (1024) is too low for 1000

echo "machine: $(nproc) CPU cores"
printf '\n%-7s %-6s %10s %10s %10s %9s %8s  %s\n' mode conns req/sec avg_lat p99_lat peak_MB threads notes

for conns in 100 1000; do
  for mode in thread pool epoll; do
    ./server --port $PORT --mode $mode > /dev/null 2>&1 &
    server_pid=$!
    sleep 1

    # halfway through the run, count the server's threads (they are gone again once wrk disconnects)
    ( sleep $((DUR / 2)); ls /proc/$server_pid/task 2>/dev/null | wc -l > /tmp/bench_threads ) &
    sampler_pid=$!

    out=$(wrk -t4 -c$conns -d${DUR}s --latency http://localhost:$PORT/ 2>&1)
    wait $sampler_pid                      # wait ONLY for the sampler (a bare `wait` would also wait for the server)

    rps=$(awk '/Requests\/sec/ {printf "%.0f", $2}' <<<"$out")
    avg=$(awk '/^ +Latency / {print $2; exit}' <<<"$out")
    p99=$(awk '/ 99%/ {print $2}' <<<"$out")
    mem=$(awk '/VmHWM/ {printf "%.1f", $2/1024}' /proc/$server_pid/status)
    thr=$(cat /tmp/bench_threads)
    notes=$(grep -E "Socket errors|Non-2xx" <<<"$out" | tr -s ' ' | tr '\n' ';')

    printf '%-7s %-6s %10s %10s %10s %9s %8s  %s\n' "$mode" "$conns" "${rps:-?}" "${avg:-?}" "${p99:-?}" "${mem:-?}" "${thr:-?}" "$notes"

    kill -INT $server_pid
    wait $server_pid 2>/dev/null
    sleep 1
  done
done
