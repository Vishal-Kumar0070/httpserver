#pragma once
#include <cstddef>
#include <string>

// How the server handles many clients at once (the heart of Phases 5 and 6).
enum class Mode {
    Thread,  // one new thread per connection
    Pool,    // fixed set of worker threads fed from a queue
    Epoll    // one thread, event loop, non-blocking sockets
};

struct Config {
    int         port               = 8080;
    Mode        mode               = Mode::Epoll;
    int         threads            = 8;      // pool mode only
    std::string docRoot            = "www";  // folder we serve files from
    bool        verbose            = false;  // print one access-log line per request
    int         requestTimeoutSec  = 10;     // max time to receive one request; also the idle limit
    std::size_t maxHeaderBytes     = 8192;   // bigger request headers get 431
    int         maxRequestsPerConn = 1000;   // then we close the connection (fairness)
    int         maxConnections     = 10000;  // beyond this, new clients get 503
};
