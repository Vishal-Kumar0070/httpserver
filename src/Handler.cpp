#include "Handler.h"

#include <algorithm>
#include <cctype>
#include <ctime>

#include "HttpParser.h"
#include "HttpRequest.h"
#include "Logger.h"
#include "StaticFiles.h"

const char* reasonPhrase(int code) {
    switch (code) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 408: return "Request Timeout";
        case 431: return "Request Header Fields Too Large";
        case 500: return "Internal Server Error";
        case 501: return "Not Implemented";
        case 503: return "Service Unavailable";
        case 505: return "HTTP Version Not Supported";
        default:  return "Unknown";
    }
}

// HTTP dates are always in GMT, in this exact format: "Tue, 08 Dec 2026 12:00:00 GMT".
// The text only changes once per second, so each thread caches the last one it made.
std::string httpDate() {
    thread_local std::time_t cachedAt = 0;
    thread_local char cached[40] = {0};
    std::time_t now = std::time(nullptr);
    if (now != cachedAt) {
        std::tm tm{};
        gmtime_r(&now, &tm);  // gmtime_r = thread-safe "break time into UTC fields"
        std::strftime(cached, sizeof(cached), "%a, %d %b %Y %H:%M:%S GMT", &tm);
        cachedAt = now;
    }
    return cached;
}

// Content-Length is computed from the body BEFORE we decide whether to attach it,
// so a HEAD response advertises exactly the size the matching GET would send.
static std::string buildResponse(int code, const std::string& contentType,
                                 const std::string& body, bool keepAlive,
                                 int keepAliveTimeout, bool headOnly,
                                 const std::string& extraHeaders) {
    std::string r;
    r.reserve(256 + (headOnly ? 0 : body.size()));
    r += "HTTP/1.1 ";
    r += std::to_string(code);
    r += ' ';
    r += reasonPhrase(code);
    r += "\r\nDate: ";
    r += httpDate();
    r += "\r\nServer: httpserver/1.0\r\nContent-Type: ";
    r += contentType;
    r += "\r\nContent-Length: ";
    r += std::to_string(body.size());
    r += "\r\nX-Content-Type-Options: nosniff\r\n";
    if (keepAlive) {
        r += "Connection: keep-alive\r\nKeep-Alive: timeout=";
        r += std::to_string(keepAliveTimeout);
        r += "\r\n";
    } else {
        r += "Connection: close\r\n";
    }
    r += extraHeaders;
    r += "\r\n";
    if (!headOnly) r += body;
    return r;
}

std::string buildSimpleResponse(int code) {
    return buildResponse(code, "text/plain; charset=utf-8",
                         std::string(reasonPhrase(code)) + "\n", false, 0, false, "");
}

// ---- helpers for the Connection header ("close", "keep-alive", or a comma list) ----

static std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return s;
}

static bool hasToken(const std::string& headerValue, const std::string& token) {
    std::string v = lower(headerValue);
    size_t pos = 0;
    while (pos <= v.size()) {
        size_t comma = v.find(',', pos);
        if (comma == std::string::npos) comma = v.size();
        std::string part = v.substr(pos, comma - pos);
        size_t a = part.find_first_not_of(" \t");
        size_t b = part.find_last_not_of(" \t");
        if (a != std::string::npos && part.substr(a, b - a + 1) == token) return true;
        pos = comma + 1;
    }
    return false;
}

// HTTP/1.1: persistent unless the client says "close".
// HTTP/1.0: closes unless the client says "keep-alive".
static bool clientWantsKeepAlive(const HttpRequest& req) {
    auto it = req.headers.find("connection");
    std::string value = (it == req.headers.end()) ? "" : it->second;
    if (req.version == "HTTP/1.1") return !hasToken(value, "close");
    return hasToken(value, "keep-alive");
}

// Valid Content-Length = digits only. nonZero tells us whether a body follows.
static bool parseContentLength(const std::string& v, bool& nonZero) {
    if (v.empty() || v.size() > 18) return false;
    nonZero = false;
    for (char c : v) {
        if (c < '0' || c > '9') return false;
        if (c != '0') nonZero = true;
    }
    return true;
}

HandlerResult handleRequest(const std::string& rawHeaders, const Config& cfg, bool allowKeepAlive) {
    HttpRequest req;
    ParseResult pr = parseRequest(rawHeaders, req);

    // Any response produced via fail() closes the connection: when a request is
    // malformed or has a body we do not read, we can no longer trust where the
    // NEXT request on this connection would begin.
    auto fail = [&](int code, const std::string& extra = "") -> HandlerResult {
        if (logger::enabled())
            logger::log((req.method.empty() ? std::string("-") : req.method) + " " +
                        (req.path.empty() ? std::string("-") : req.path) + " -> " +
                        std::to_string(code));
        return {buildResponse(code, "text/plain; charset=utf-8",
                              std::string(reasonPhrase(code)) + "\n", false, 0, false, extra),
                false};
    };

    if (pr == ParseResult::VersionNotSupported) return fail(505);
    if (pr == ParseResult::BadRequest) return fail(400);

    // HTTP/1.1 requires a Host header (virtual hosting); HTTP/1.0 does not.
    if (req.version == "HTTP/1.1" && req.headers.count("host") == 0) return fail(400);

    // We do not implement chunked request bodies.
    if (req.headers.count("transfer-encoding")) return fail(501);

    bool hasBody = false;
    auto cl = req.headers.find("content-length");
    if (cl != req.headers.end() && !parseContentLength(cl->second, hasBody)) return fail(400);

    if (req.method != "GET" && req.method != "HEAD") return fail(405, "Allow: GET, HEAD\r\n");
    if (hasBody) return fail(400);  // GET/HEAD with a body: we never read it, so close

    bool headOnly = (req.method == "HEAD");
    FileResult f = serveStatic(cfg.docRoot, req.path);

    bool keep = allowKeepAlive && clientWantsKeepAlive(req) && f.status != 500;
    std::string response = buildResponse(f.status, f.contentType, f.body, keep,
                                         cfg.requestTimeoutSec, headOnly, "");

    if (logger::enabled())
        logger::log(req.method + " " + req.path + " -> " + std::to_string(f.status) + " (" +
                    std::to_string(f.body.size()) + " bytes)");
    return {std::move(response), keep};
}
