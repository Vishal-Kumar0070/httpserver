# httpserver

An HTTP/1.1 web server written from scratch in C++17 on raw POSIX sockets. No frameworks, no networking libraries.
It serves static files and ships with **three interchangeable concurrency models**, so they can be benchmarked head to head:

| `--mode` | How clients are handled |
|---|---|
| `thread` | one new thread per connection |
| `pool`   | fixed pool of worker threads fed from a queue |
| `epoll`  | single thread, non-blocking sockets, Linux `epoll` event loop (default) |

## Features

- Hand-written HTTP/1.1 request parser (request line, headers) with strict validation
- Static file serving with correct `Content-Type`, `Date`, `Content-Length`
- `GET` and `HEAD`; `405` with an `Allow` header for everything else
- Persistent connections (keep-alive), request pipelining, `Connection: close`, HTTP/1.0 semantics
- Status codes: 200, 400, 403, 404, 405, 408, 431, 500, 501, 503, 505
- Security: path-traversal protection (decode, then `canonical()`, then root-prefix check), header-size limit,
  per-request deadline (slowloris defence), connection cap, ignored `SIGPIPE`
- Lingering close, so error responses are not destroyed by a TCP reset
- Graceful shutdown on Ctrl+C
- Dual-stack IPv6/IPv4 listening socket

## Build and run

```bash
make                       # release build -> ./server
./server                   # epoll mode on port 8080, serving ./www
./server --mode pool --threads 8 --port 9000 -v
```

| Option | Meaning |
|---|---|
| `--port N` or a bare `N` | port (default 8080) |
| `--mode thread\|pool\|epoll` | concurrency model (default epoll) |
| `--threads N` | workers in pool mode (default 8) |
| `--root DIR` | folder to serve (default `www`) |
| `--timeout SEC` | max time to receive a request / idle limit (default 10) |
| `-v` | one access-log line per request |

Other targets: `make test` (unit + integration tests), `make unit`, `make debug`
(AddressSanitizer + UBSan build -> `./server-debug`), `make clean`.

## Project layout

```
include/ src/
  main.cpp            argument parsing, signals, picks a mode
  Net.cpp             listen socket, sendAll, lingering close
  HttpParser.cpp      raw bytes -> HttpRequest
  Handler.cpp         HttpRequest -> response bytes (no I/O; shared by all modes)
  StaticFiles.cpp     URL -> file, MIME types, path-traversal defence
  BlockingServer.cpp  thread-per-connection and thread-pool modes
  ThreadPool.h        mutex + condition-variable work queue
  EpollServer.cpp     event loop and per-connection state machine
  Logger.cpp          thread-safe access log
tests/
  unit_tests.cpp      parser unit tests
  run_tests.sh        integration tests, run against all three modes
  bench.sh            wrk benchmark of all three modes at 100 and 1000 connections
```

## How a request flows

```
bytes arrive -> buffer until "\r\n\r\n" -> parseRequest -> validate (Host, method, body)
   -> serveStatic (decode, canonical path, inside-root check, read file)
   -> build response (Date, Content-Length, Connection) -> send -> keep-alive or close
```

The `Handler` does no network I/O, so thread-per-connection, thread pool and epoll differ only in
*who reads and writes the sockets*.

## Design notes

- **TCP is a byte stream.** One `recv()` may hold half a request or two requests, so each connection keeps a buffer
  and extracts complete requests from it.
- **When to close.** Any error response closes the connection, because after a malformed request or an unread body we can
  no longer tell where the next request starts.
- **Deadlines are never extended by incoming bytes**, so a client trickling one byte at a time is still cut off.
- **Path traversal.** The path is URL-decoded first, then resolved to its real absolute location with
  `std::filesystem::canonical`, then checked to be inside the (canonical) document root, including the `/` after the root
  name, so `site-evil` cannot pass for `site`.
- **Lingering close.** Closing a socket that still has unread incoming data makes Linux send a TCP reset, which can destroy
  the response before the client reads it. After our final response the server sends FIN, keeps discarding input for up to a
  second, and only then closes.
- **epoll details.** Level-triggered, one `recv` per event; a connection whose output cannot be written listens only for
  `EPOLLOUT` (backpressure); closes are deferred to the end of each loop pass so a reused fd number cannot match a stale event.

## Testing

`make test` runs parser unit tests, then starts the real server in each mode and runs 40 checks per mode (120 in total)
over real sockets:

- traversal attempts aimed at real files (a secret outside the root, a sibling folder, `/etc/passwd`), plain and `%2e%2e`-encoded
- malformed requests, missing `Host`, unsupported versions, chunked bodies, oversized headers
- HEAD and GET report the same `Content-Length`; HEAD sends no body
- binary integrity (`cmp` on 200 KB of random data)
- keep-alive, pipelining, `Connection: close`, HTTP/1.0 behaviour
- 408 timeouts, idle-connection cleanup, a slowloris client
- a client hanging up mid-download, a stray `SIGPIPE`, clean shutdown on Ctrl+C

Memory safety was checked with `make debug` (AddressSanitizer + UBSan) under `wrk` load in all three modes.

## Benchmarks

Machine: WSL2 Ubuntu, 12 logical CPUs (`nproc`). `wrk` and the server run on the same machine.
Command: `bash tests/bench.sh 30`, which runs `wrk -t4 -c<N> -d30s --latency http://localhost:8080/` against each mode.
Serving the 185-byte `index.html` (a 407-byte response including headers) over keep-alive connections.

| Mode | Connections | Requests/sec | Avg latency | p99 latency | Peak memory | Notes |
|---|---|---|---|---|---|---|
| thread | 100 | 72,129 | 1.04 ms | 6.01 ms | 8.8 MB | 101 threads |
| pool (8 workers) | 100 | 40,433 | 31.3 ms | 1.17 s | 4.6 MB | 9 threads, 1,111 client timeouts |
| epoll | 100 | 26,076 | 3.92 ms | 11.2 ms | 4.3 MB | 1 thread |
| thread | 1000 | 72,059 | 7.65 ms | 27.8 ms | 36.2 MB | 1001 threads |
| pool (8 workers) | 1000 | 30,458 | 1.90 ms | 1.06 ms* | 4.6 MB | 9 threads, 840 client timeouts |
| epoll | 1000 | 18,982 | 52.4 ms | 77.2 ms | 4.9 MB | 1 thread |

\* `wrk` measures latency only for requests that received a response, so this figure ignores the clients that were never
served (see the timeouts). Read latency together with the timeout count.

Results vary from run to run on WSL2 (epoll at 100 connections measured 19.9k, 26.1k and 37.3k req/s in different runs).

### What the numbers show

- **Thread-per-connection has the highest throughput** (about 72k req/s at both loads), but memory grows with the number of
  threads: 8.8 MB at 101 threads, 36.2 MB at 1001.
- **epoll uses a constant 4-5 MB and one thread**, but it is the slowest in throughput because a single event loop can use
  only one of the 12 logical CPUs.
- **The thread pool starves clients under keep-alive**: a worker stays with one connection until it closes, so with more
  connections than workers the rest wait, and hundreds of requests time out. Re-running the pool with `--threads 1024` at 1,000 connections removed the timeouts
  (86,326 req/s, p99 20.5 ms), which confirms the cause.
- **Latency follows throughput in this test.** Every connection sends its next request as soon as it gets a response, so
  average latency is about *connections / throughput* (Little's law): for epoll at 1000 connections, 1000 / 18,982 = 52.7 ms.

### Profiling

Counting system calls with `strace -c -f ./server --mode epoll` while `wrk -t4 -c100` ran
(2,173 requests served) showed about 19 syscalls per request: 17 for path and file handling
(11 failing `readlink` calls from `canonical()`, 2 `newfstatat`, `getcwd`, `openat`, `read`,
`close`) and only about 2 for networking (`recvfrom`, `sendto`; `epoll_wait` is spread over many
events). These are counts per request, not CPU time. Most per-request work is therefore
resolving and reading the file, not the I/O model.

## Known limitations and next steps

- `epoll` mode is single-threaded, so it uses one core. Running one event loop per core with `SO_REUSEPORT` would scale it.
- The document root is re-resolved and the file re-read on every request. Resolving the root once and caching small files
  (revalidated with a single `stat`) would remove most of the per-request cost found by profiling.
- Whole files are read into memory (capped at 32 MiB); `sendfile()` would stream them without copying.
- Pool mode ties up one worker per keep-alive connection.
- No request bodies (POST/PUT are rejected), no chunked encoding, no TLS, no HTTP/2.
- The parser is strict but not a full RFC 9112 implementation (no obsolete line folding, no method-token validation).
- Linux only (`epoll`, `accept4`).
