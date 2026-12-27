// Phase 6: a single-threaded event loop built on Linux epoll.
//
// Instead of one thread BLOCKED per client, we hand the kernel a list of sockets
// and ask "which of these are ready?". epoll_wait() sleeps until at least one is,
// then we do only the work that is possible right now. No call ever blocks, so one
// thread can juggle thousands of connections.
//
// Every connection is a small state machine:
//   in    - bytes received, not yet parsed
//   out   - response bytes waiting to be written
//   flags - keep open? peer closed? waiting for the socket to become writable?

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <string>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

#include "Handler.h"
#include "Net.h"
#include "Server.h"

namespace {

using Clock = std::chrono::steady_clock;

// If a client pipelines requests but does not read responses, stop parsing more
// once this much output is queued (otherwise memory grows without limit).
constexpr size_t kMaxPendingOut = 1 << 20;  // 1 MiB
constexpr int    kLingerMs = 1000;          // how long we keep discarding input after our final response

struct Conn {
    int fd = -1;
    std::string in;
    std::string out;
    size_t outOff = 0;             // how much of `out` is already sent
    bool wantWrite = false;        // true: waiting for EPOLLOUT (socket buffer was full)
    bool closeAfterWrite = false;  // close once `out` is fully sent
    bool peerClosed = false;       // client sent FIN (finished sending)
    bool lingering = false;        // final response sent; discarding input until client closes
    bool dead = false;             // scheduled for closing at the end of this loop pass
    int served = 0;                // requests answered on this connection
    Clock::time_point deadline;    // when to give up on this connection
};

class EpollServer {
public:
    EpollServer(const Config& cfg, int listenFd) : cfg_(cfg), listenFd_(listenFd) {}
    void run();

private:
    void acceptAll();
    bool onReadable(Conn& c);
    bool service(Conn& c);
    bool beginLinger(Conn& c);
    void processBuffered(Conn& c);
    bool flush(Conn& c);
    void setInterest(Conn& c, bool write);
    void queueResponse(Conn& c, std::string&& bytes);
    void queueSimple(Conn& c, int code);
    void sweepTimeouts();
    void markDead(Conn& c);
    void reap();

    const Config& cfg_;
    int listenFd_;
    int ep_ = -1;
    std::unordered_map<int, Conn> conns_;
    std::vector<int> dead_;
};

void EpollServer::run() {
    ep_ = ::epoll_create1(EPOLL_CLOEXEC);
    if (ep_ < 0) { std::perror("epoll_create1"); return; }

    epoll_event ev{};
    ev.events = EPOLLIN;  // "tell me when a new client is waiting"
    ev.data.fd = listenFd_;
    ::epoll_ctl(ep_, EPOLL_CTL_ADD, listenFd_, &ev);

    std::vector<epoll_event> events(256);
    auto lastSweep = Clock::now();

    while (!g_stop) {
        int n = ::epoll_wait(ep_, events.data(), static_cast<int>(events.size()), 500);
        if (n < 0) {
            if (errno == EINTR) continue;  // signal (Ctrl+C): loop re-checks g_stop
            std::perror("epoll_wait");
            break;
        }

        for (int i = 0; i < n; ++i) {
            int fd = events[i].data.fd;
            uint32_t e = events[i].events;

            if (fd == listenFd_) { acceptAll(); continue; }

            auto it = conns_.find(fd);
            if (it == conns_.end() || it->second.dead) continue;
            Conn& c = it->second;

            if (e & EPOLLERR) { markDead(c); continue; }

            bool ok = true;
            if ((e & EPOLLOUT) && c.wantWrite)      ok = service(c);     // socket drained: continue sending
            else if (e & (EPOLLIN | EPOLLHUP))      ok = onReadable(c);  // data (or EOF) arrived
            if (!ok) markDead(c);
        }

        // Closing is deferred to here so that a closed fd number cannot be reused
        // by accept() and then wrongly matched with a stale event from this batch.
        reap();

        auto now = Clock::now();
        if (now - lastSweep >= std::chrono::seconds(1)) {
            sweepTimeouts();
            reap();
            lastSweep = now;
        }
    }

    for (auto& kv : conns_) ::close(kv.first);  // shutdown: hang up on everyone
    conns_.clear();
    ::close(ep_);
}

void EpollServer::acceptAll() {
    // The listening socket is non-blocking: keep accepting until there is nobody left.
    for (;;) {
        int cfd = ::accept4(listenFd_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            if (errno == EMFILE || errno == ENFILE) ::usleep(1000);  // out of fds: avoid spinning
            return;  // EAGAIN = no more pending clients
        }
        if (static_cast<int>(conns_.size()) >= cfg_.maxConnections) {
            std::string r = buildSimpleResponse(503);
            ::send(cfd, r.data(), r.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
            ::close(cfd);
            continue;
        }
        int one = 1;
        ::setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

        epoll_event ev{};
        ev.events = EPOLLIN;
        ev.data.fd = cfd;
        if (::epoll_ctl(ep_, EPOLL_CTL_ADD, cfd, &ev) < 0) { ::close(cfd); continue; }

        Conn& c = conns_[cfd];
        c.fd = cfd;
        c.deadline = Clock::now() + std::chrono::seconds(cfg_.requestTimeoutSec);
    }
}

// Level-triggered epoll: if data remains after one recv(), epoll_wait reports the
// socket again. So we read ONCE per event, which avoids a wasted EAGAIN syscall.
bool EpollServer::onReadable(Conn& c) {
    if (c.lingering) {  // our last response is out: just throw away whatever the client still sends
        char junk[4096];
        ssize_t n = ::recv(c.fd, junk, sizeof(junk), 0);
        if (n == 0) return false;  // client closed: done
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return false;
        return true;
    }
    char tmp[16384];
    ssize_t n = ::recv(c.fd, tmp, sizeof(tmp), 0);
    if (n > 0) {
        c.in.append(tmp, static_cast<size_t>(n));
    } else if (n == 0) {
        c.peerClosed = true;
    } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
        return false;  // real error (e.g. reset)
    }
    return service(c);
}

// The "drive" loop: parse what we can, write what we can, and decide what happens next.
// Returns false when the connection should be closed.
bool EpollServer::service(Conn& c) {
    for (;;) {
        processBuffered(c);
        if (!flush(c)) return false;
        if (c.wantWrite) return true;        // kernel buffer full: wait for EPOLLOUT
        if (c.closeAfterWrite) return beginLinger(c); // final response sent: polite close
        // We may have paused parsing only because of the output cap; continue if so.
        if (c.in.find("\r\n\r\n") != std::string::npos) continue;
        if (c.peerClosed) return false;      // client is done and nothing is pending
        return true;
    }
}

// "Lingering close": send FIN after our last response, then keep discarding input for up
// to kLingerMs. Closing immediately could make the kernel send a RST that destroys the
// response (see finishAndDrain in Net.cpp).
bool EpollServer::beginLinger(Conn& c) {
    if (c.peerClosed) return false;  // client already finished; nothing to wait for
    ::shutdown(c.fd, SHUT_WR);
    c.lingering = true;
    c.in.clear();
    c.deadline = Clock::now() + std::chrono::milliseconds(kLingerMs);
    return true;
}

void EpollServer::processBuffered(Conn& c) {
    while (!c.closeAfterWrite) {
        if (c.out.size() - c.outOff >= kMaxPendingOut) break;  // backpressure

        size_t end = c.in.find("\r\n\r\n");
        if (end == std::string::npos) {
            if (c.in.size() > cfg_.maxHeaderBytes) queueSimple(c, 431);
            break;  // need more bytes
        }
        size_t len = end + 4;
        if (len > cfg_.maxHeaderBytes) { queueSimple(c, 431); break; }

        std::string raw = c.in.substr(0, len);
        c.in.erase(0, len);

        bool canKeep = (c.served + 1 < cfg_.maxRequestsPerConn) && !g_stop;
        HandlerResult r = handleRequest(raw, cfg_, canKeep);
        ++c.served;
        queueResponse(c, std::move(r.response));
        if (!r.keepAlive) c.closeAfterWrite = true;
    }
}

void EpollServer::queueResponse(Conn& c, std::string&& bytes) {
    if (c.out.empty()) c.out = std::move(bytes);  // common case: no copy
    else c.out += bytes;
}

void EpollServer::queueSimple(Conn& c, int code) {
    queueResponse(c, buildSimpleResponse(code));
    c.closeAfterWrite = true;
    c.in.clear();
}

// Tries to send everything in `out` WITHOUT blocking.
bool EpollServer::flush(Conn& c) {
    const bool hadData = !c.out.empty();
    while (c.outOff < c.out.size()) {
        ssize_t n = ::send(c.fd, c.out.data() + c.outOff, c.out.size() - c.outOff, MSG_NOSIGNAL);
        if (n > 0) {
            c.outOff += static_cast<size_t>(n);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;  // the kernel's send buffer is full; resume when epoll says writable
        } else {
            return false;
        }
    }

    if (c.outOff == c.out.size()) {  // fully sent
        c.out.clear();
        c.outOff = 0;
        if (c.wantWrite) setInterest(c, false);
        // The idle clock restarts only when a response was really delivered. Resetting it on
        // every call would let a slowloris client keep extending its own deadline.
        if (hadData) c.deadline = Clock::now() + std::chrono::seconds(cfg_.requestTimeoutSec);
    } else if (!c.wantWrite) {
        setInterest(c, true);
    }
    return true;
}

// While a response is stuck waiting to be written we listen ONLY for EPOLLOUT.
// This also stops us reading more input from a client that is not reading ours.
void EpollServer::setInterest(Conn& c, bool write) {
    epoll_event ev{};
    ev.events = write ? EPOLLOUT : EPOLLIN;
    ev.data.fd = c.fd;
    ::epoll_ctl(ep_, EPOLL_CTL_MOD, c.fd, &ev);
    c.wantWrite = write;
}

void EpollServer::sweepTimeouts() {
    auto now = Clock::now();
    for (auto& kv : conns_) {
        Conn& c = kv.second;
        if (c.dead || c.deadline > now) continue;
        // Half a request and nothing queued: the client was too slow, tell it so.
        if (!c.wantWrite && !c.in.empty() && !c.closeAfterWrite) {
            std::string r = buildSimpleResponse(408);
            ::send(c.fd, r.data(), r.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
        }
        markDead(c);
    }
}

void EpollServer::markDead(Conn& c) {
    if (c.dead) return;
    c.dead = true;
    dead_.push_back(c.fd);
}

void EpollServer::reap() {
    for (int fd : dead_) {
        finishAndDrain(fd, 0);  // discard already-arrived input so close() does not trigger a RST
        ::close(fd);         // closing also removes the fd from the epoll set
        conns_.erase(fd);
    }
    dead_.clear();
}

}  // namespace

void runEpoll(const Config& cfg, int listenFd) {
    EpollServer server(cfg, listenFd);
    server.run();
}
