#pragma once
#include <string>

// Creates a listening TCP socket on `port` (all interfaces, IPv6 + IPv4 when possible).
// Returns the fd, or -1 on failure (the reason is printed with perror).
int createListenSocket(int port, bool nonBlocking);

// Writes ALL of `data` to a blocking socket, retrying partial writes.
// Returns false if the peer went away or the send timed out.
bool sendAll(int fd, const std::string& data);

// Polite way to end a connection WE decided to close.
//  1. shutdown(SHUT_WR) sends FIN right after our response ("I'm done talking").
//  2. We keep reading and DISCARDING what the client still sends, for up to lingerMs
//     (or until the client closes), and only then should the caller close().
// Why: closing a socket that still has unread incoming data makes Linux send a TCP
// reset (RST). A reset can destroy our response (e.g. the 431 error) before the client
// has read it. lingerMs = 0 just discards what has already arrived.
void finishAndDrain(int fd, int lingerMs);
