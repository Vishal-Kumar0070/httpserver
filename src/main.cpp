#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <sys/resource.h>
#include <unistd.h>

#include "Config.h"
#include "Logger.h"
#include "Net.h"
#include "Server.h"

volatile std::sig_atomic_t g_stop = 0;

// A signal handler may only do trivial things. We just raise a flag; the main
// loops notice it within half a second and shut down cleanly.
static void onSignal(int) { g_stop = 1; }

static void usage(const char* prog) {
    std::printf(
        "Usage: %s [port] [options]\n"
        "  --port N        port to listen on (default 8080)\n"
        "  --mode M        thread | pool | epoll   (default epoll)\n"
        "  --threads N     worker threads for pool mode (default 8)\n"
        "  --root DIR      folder to serve (default ./www)\n"
        "  --timeout SEC   max seconds to receive a request / idle limit (default 10)\n"
        "  -v              log one line per request\n"
        "  -h              this help\n",
        prog);
}

static bool toInt(const char* s, int lo, int hi, int& out) {
    char* end = nullptr;
    long v = std::strtol(s, &end, 10);
    if (*s == '\0' || *end != '\0' || v < lo || v > hi) return false;
    out = static_cast<int>(v);
    return true;
}

static bool parseArgs(int argc, char** argv, Config& cfg) {
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto need = [&](const char* name) -> const char* {
            if (i + 1 >= argc) { std::fprintf(stderr, "%s needs a value\n", name); return nullptr; }
            return argv[++i];
        };
        const char* v = nullptr;
        if (a == "-h" || a == "--help") { usage(argv[0]); std::exit(0); }
        else if (a == "-v" || a == "--verbose") cfg.verbose = true;
        else if (a == "--port") {
            if (!(v = need("--port")) || !toInt(v, 1, 65535, cfg.port)) { std::fprintf(stderr, "bad port\n"); return false; }
        } else if (a == "--threads") {
            if (!(v = need("--threads")) || !toInt(v, 1, 1024, cfg.threads)) { std::fprintf(stderr, "bad thread count\n"); return false; }
        } else if (a == "--timeout") {
            if (!(v = need("--timeout")) || !toInt(v, 1, 3600, cfg.requestTimeoutSec)) { std::fprintf(stderr, "bad timeout\n"); return false; }
        } else if (a == "--root") {
            if (!(v = need("--root"))) return false;
            cfg.docRoot = v;
        } else if (a == "--mode") {
            if (!(v = need("--mode"))) return false;
            std::string m = v;
            if (m == "thread") cfg.mode = Mode::Thread;
            else if (m == "pool") cfg.mode = Mode::Pool;
            else if (m == "epoll") cfg.mode = Mode::Epoll;
            else { std::fprintf(stderr, "unknown mode '%s'\n", v); return false; }
        } else if (!a.empty() && a[0] != '-') {
            if (!toInt(a.c_str(), 1, 65535, cfg.port)) { std::fprintf(stderr, "bad port '%s'\n", a.c_str()); return false; }
        } else {
            std::fprintf(stderr, "unknown option '%s'\n", a.c_str());
            return false;
        }
    }
    return true;
}

// Each connection uses one file descriptor, and the default per-process limit
// (often 1024) is low for a server. Raise the soft limit up to the hard limit.
static void raiseFdLimit(Config& cfg) {
    rlimit rl{};
    if (::getrlimit(RLIMIT_NOFILE, &rl) != 0) return;
    rlim_t want = rl.rlim_max < 65536 ? rl.rlim_max : 65536;
    if (rl.rlim_cur < want) {
        rl.rlim_cur = want;
        ::setrlimit(RLIMIT_NOFILE, &rl);
        ::getrlimit(RLIMIT_NOFILE, &rl);
    }
    // keep a safety margin of fds for the listen socket, epoll fd, files, stdout, ...
    long usable = static_cast<long>(rl.rlim_cur) - 64;
    if (usable < 16) usable = 16;
    if (cfg.maxConnections > usable) cfg.maxConnections = static_cast<int>(usable);
}

static const char* modeName(Mode m) {
    switch (m) {
        case Mode::Thread: return "thread-per-connection";
        case Mode::Pool:   return "thread-pool";
        case Mode::Epoll:  return "epoll";
    }
    return "?";
}

int main(int argc, char* argv[]) {
    Config cfg;
    if (!parseArgs(argc, argv, cfg)) { usage(argv[0]); return 2; }

    if (!std::filesystem::is_directory(cfg.docRoot)) {
        std::fprintf(stderr, "document root '%s' is not a directory (run from the project folder or use --root)\n",
                     cfg.docRoot.c_str());
        return 2;
    }

    // Phase 4a: writing to a client that already hung up raises SIGPIPE, whose default
    // action kills the process. Ignore it; send() then just fails with EPIPE.
    std::signal(SIGPIPE, SIG_IGN);

    // Ctrl+C / kill -> set g_stop. No SA_RESTART, so blocking calls return early with EINTR.
    struct sigaction sa{};
    sa.sa_handler = onSignal;
    sigemptyset(&sa.sa_mask);
    ::sigaction(SIGINT, &sa, nullptr);
    ::sigaction(SIGTERM, &sa, nullptr);

    raiseFdLimit(cfg);
    logger::setEnabled(cfg.verbose);

    int listenFd = createListenSocket(cfg.port, cfg.mode == Mode::Epoll);
    if (listenFd < 0) return 1;

    std::printf("httpserver listening on port %d  [mode: %s%s, root: %s, timeout: %ds]\n",
                cfg.port, modeName(cfg.mode),
                cfg.mode == Mode::Pool ? (", threads: " + std::to_string(cfg.threads)).c_str() : "",
                cfg.docRoot.c_str(), cfg.requestTimeoutSec);
    std::fflush(stdout);

    switch (cfg.mode) {
        case Mode::Thread: runThreadPerConnection(cfg, listenFd); break;
        case Mode::Pool:   runThreadPool(cfg, listenFd);          break;
        case Mode::Epoll:  runEpoll(cfg, listenFd);               break;
    }

    ::close(listenFd);
    std::printf("shut down cleanly\n");
    return 0;
}
