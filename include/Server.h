#pragma once
#include <csignal>
#include "Config.h"

// Set to 1 by the SIGINT/SIGTERM handler (Ctrl+C). Every loop checks it so the
// server can shut down cleanly instead of being killed mid-request.
extern volatile std::sig_atomic_t g_stop;

// Handles one client connection with blocking I/O, looping over keep-alive requests.
// Does NOT close fd; the caller does. Returns true if the SERVER decided to end the
// connection (so the caller should linger before closing), false if the client left.
bool serveConnection(int fd, const Config& cfg);

// Phase 5a / 5b / 6: three ways to serve many clients at once.
void runThreadPerConnection(const Config& cfg, int listenFd);
void runThreadPool(const Config& cfg, int listenFd);
void runEpoll(const Config& cfg, int listenFd);
