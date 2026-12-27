// Blocking-I/O servers: thread-per-connection (Phase 5a) and thread pool (Phase 5b).
// Both use serveConnection(); they differ only in WHO runs it.

#include <atomic>
#include <cerrno>
#include <chrono>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <system_error>
#include <thread>
#include <unistd.h>

#include "Handler.h"
#include "Net.h"
#include "Server.h"
#include "ThreadPool.h"

namespace {

using Clock = std::chrono::steady_clock;
std::atomic<int> g_active{0};  // live connection threads (thread-per-connection mode)

// Waits up to 500 ms for a new client, so the loop can notice g_stop (Ctrl+C)
// even when nobody is connecting. Returns the client fd, or -1.
int acceptWithPoll(int listenFd) {
    pollfd p{listenFd, POLLIN, 0};
    if (::poll(&p, 1, 500) <= 0) return -1;
    int cfd = ::accept4(listenFd, nullptr, nullptr, SOCK_CLOEXEC);
    if (cfd < 0) {
        if (errno == EMFILE || errno == ENFILE) ::usleep(10000);  // out of fds: do not spin
        return -1;
    }
    return cfd;
}

void reject503(int cfd) {
    std::string r = buildSimpleResponse(503);
    ::send(cfd, r.data(), r.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
    ::close(cfd);
}

}  // namespace

bool serveConnection(int fd, const Config& cfg) {
    // recv() wakes up at least once per second, so we can check the deadline and g_stop.
    timeval rcv{1, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rcv, sizeof(rcv));
    // A client that never reads our response must not block a worker forever.
    timeval snd{cfg.requestTimeoutSec, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &snd, sizeof(snd));
    int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    const auto timeout = std::chrono::seconds(cfg.requestTimeoutSec);
    // ONE deadline per request cycle. It is NOT extended when bytes arrive, so a
    // "slowloris" client trickling one byte at a time still gets cut off.
    auto deadline = Clock::now() + timeout;

    std::string buf;  // bytes received but not yet consumed
    char tmp[8192];
    int served = 0;

    while (!g_stop) {
        size_t end = buf.find("\r\n\r\n");  // blank line = end of one request's headers

        if (end != std::string::npos) {
            size_t len = end + 4;
            if (len > cfg.maxHeaderBytes) {
                sendAll(fd, buildSimpleResponse(431));
                return true;
            }
            std::string raw = buf.substr(0, len);
            buf.erase(0, len);  // anything left is the start of the NEXT (pipelined) request

            bool canKeep = (served + 1 < cfg.maxRequestsPerConn) && !g_stop;
            HandlerResult r = handleRequest(raw, cfg, canKeep);
            ++served;
            if (!sendAll(fd, r.response)) return false;  // client vanished
            if (!r.keepAlive) return true;               // we are ending the connection

            deadline = Clock::now() + timeout;  // new request cycle
            continue;
        }

        // No complete request yet.
        if (buf.size() > cfg.maxHeaderBytes) {
            sendAll(fd, buildSimpleResponse(431));
            return true;
        }
        if (Clock::now() >= deadline) {
            if (!buf.empty()) sendAll(fd, buildSimpleResponse(408));  // half a request: tell them
            return true;                                              // idle: just close
        }

        ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
        if (n > 0) {
            buf.append(tmp, static_cast<size_t>(n));
        } else if (n == 0) {
            return false;  // client closed the connection
        } else if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
            continue;  // 1-second receive timeout (or signal): loop re-checks deadline/g_stop
        } else {
            return false;  // real error, e.g. connection reset
        }
    }
    return false;  // server is shutting down
}

// ---------------------------------------------------------------------------
// Phase 5a: a brand-new thread for every connection.
// ---------------------------------------------------------------------------
void runThreadPerConnection(const Config& cfg, int listenFd) {
    while (!g_stop) {
        int cfd = acceptWithPoll(listenFd);
        if (cfd < 0) continue;

        if (g_active.load() >= cfg.maxConnections) {
            reject503(cfd);
            continue;
        }
        ++g_active;
        try {
            std::thread([cfd, &cfg] {
                bool lingerNeeded = false;
                try { lingerNeeded = serveConnection(cfd, cfg); } catch (...) {}
                finishAndDrain(cfd, lingerNeeded ? 1000 : 0);
                ::close(cfd);
                --g_active;
            }).detach();  // detached: nobody joins it; it cleans up after itself
        } catch (const std::system_error&) {  // the OS refused to create another thread
            --g_active;
            reject503(cfd);
        }
    }
    // Shutdown: give in-flight connections up to 5 s to notice g_stop and finish.
    for (int i = 0; i < 500 && g_active.load() > 0; ++i) ::usleep(10000);
}

// ---------------------------------------------------------------------------
// Phase 5b: fixed pool of workers.
// ---------------------------------------------------------------------------
void runThreadPool(const Config& cfg, int listenFd) {
    ThreadPool pool(static_cast<size_t>(cfg.threads), [&cfg](int fd) {
        bool lingerNeeded = false;
        try { lingerNeeded = serveConnection(fd, cfg); } catch (...) {}
        finishAndDrain(fd, lingerNeeded ? 1000 : 0);
        ::close(fd);
    });
    const size_t maxQueue = 1024;  // waiting connections beyond this get 503 (backpressure)

    while (!g_stop) {
        int cfd = acceptWithPoll(listenFd);
        if (cfd < 0) continue;
        if (!pool.tryPush(cfd, maxQueue)) reject503(cfd);
    }
    // ~ThreadPool stops and joins the workers here.
}
