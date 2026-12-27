#include "Net.h"

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <poll.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

static const int kBacklog = 1024;  // queue of finished handshakes waiting for accept()

int createListenSocket(int port, bool nonBlocking) {
    int flags = SOCK_STREAM | SOCK_CLOEXEC | (nonBlocking ? SOCK_NONBLOCK : 0);
    int one = 1;

    // Preferred: one IPv6 socket that ALSO accepts IPv4 (dual-stack). This is why
    // "curl localhost" no longer wastes a try on ::1 and gets "connection refused".
    int fd = ::socket(AF_INET6, flags, 0);
    if (fd >= 0) {
        int off = 0;
        ::setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof(off));
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        sockaddr_in6 a6{};
        a6.sin6_family = AF_INET6;
        a6.sin6_addr = in6addr_any;
        a6.sin6_port = htons(static_cast<uint16_t>(port));
        if (::bind(fd, reinterpret_cast<sockaddr*>(&a6), sizeof(a6)) == 0 &&
            ::listen(fd, kBacklog) == 0) {
            return fd;
        }
        ::close(fd);
    }

    // Fallback: plain IPv4 (machines with IPv6 disabled).
    fd = ::socket(AF_INET, flags, 0);
    if (fd < 0) { std::perror("socket"); return -1; }
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in a4{};
    a4.sin_family = AF_INET;
    a4.sin_addr.s_addr = htonl(INADDR_ANY);
    a4.sin_port = htons(static_cast<uint16_t>(port));
    if (::bind(fd, reinterpret_cast<sockaddr*>(&a4), sizeof(a4)) < 0) {
        std::perror("bind");
        ::close(fd);
        return -1;
    }
    if (::listen(fd, kBacklog) < 0) {
        std::perror("listen");
        ::close(fd);
        return -1;
    }
    return fd;
}

bool sendAll(int fd, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        // MSG_NOSIGNAL: if the client already hung up, return EPIPE instead of raising SIGPIPE.
        ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (n > 0) {
            sent += static_cast<size_t>(n);
        } else if (n < 0 && errno == EINTR) {
            continue;  // interrupted by a signal: just retry
        } else {
            return false;  // error, or send timeout (EAGAIN with SO_SNDTIMEO)
        }
    }
    return true;
}

void finishAndDrain(int fd, int lingerMs) {
    using Clock = std::chrono::steady_clock;
    ::shutdown(fd, SHUT_WR);
    auto deadline = Clock::now() + std::chrono::milliseconds(lingerMs);
    char tmp[4096];
    size_t drained = 0;
    while (drained < (1u << 20)) {  // never swallow more than 1 MiB
        ssize_t n = ::recv(fd, tmp, sizeof(tmp), MSG_DONTWAIT);
        if (n > 0) { drained += static_cast<size_t>(n); continue; }
        if (n == 0) break;                        // client closed too: finished
        if (errno == EINTR) continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) break;
        // Nothing available right now: wait (at most until the deadline) for more.
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0) break;
        pollfd p{fd, POLLIN, 0};
        ::poll(&p, 1, static_cast<int>(left));
    }
}
