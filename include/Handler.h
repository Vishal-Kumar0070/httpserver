#pragma once
#include <string>
#include "Config.h"

struct HandlerResult {
    std::string response;  // the complete bytes to send back (status line + headers + body)
    bool keepAlive;        // may the connection stay open for another request?
};

// Turns ONE complete request header block (everything up to and including the
// blank line) into ONE response. This function does no network I/O at all, which
// is why the same code serves all three concurrency models.
//   allowKeepAlive: the server's veto (e.g. connection already served its max requests).
HandlerResult handleRequest(const std::string& rawHeaders, const Config& cfg, bool allowKeepAlive);

// A minimal response for problems detected by the I/O layer itself
// (408 timeout, 431 headers too large, 503 overloaded). Always closes the connection.
std::string buildSimpleResponse(int code);

const char* reasonPhrase(int code);
std::string httpDate();
