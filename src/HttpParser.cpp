#include "HttpParser.h"
#include <algorithm>
#include <cctype>

static std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return s;
}

static std::string trim(const std::string& s) {
    size_t start = s.find_first_not_of(" \t");
    if (start == std::string::npos) return "";
    size_t end = s.find_last_not_of(" \t");
    return s.substr(start, end - start + 1);
}

ParseResult parseRequest(const std::string& raw, HttpRequest& req) {
    // ---- Request line: METHOD SP PATH SP VERSION ----
    size_t lineEnd = raw.find("\r\n");
    if (lineEnd == std::string::npos) return ParseResult::BadRequest;

    std::string line = raw.substr(0, lineEnd);
    size_t sp1 = line.find(' ');
    if (sp1 == std::string::npos) return ParseResult::BadRequest;
    size_t sp2 = line.find(' ', sp1 + 1);
    if (sp2 == std::string::npos) return ParseResult::BadRequest;

    req.method  = line.substr(0, sp1);
    req.path    = line.substr(sp1 + 1, sp2 - sp1 - 1);
    req.version = line.substr(sp2 + 1);

    if (req.method.empty() || req.path.empty() || req.path[0] != '/')
        return ParseResult::BadRequest;
    if (req.version.rfind("HTTP/", 0) != 0)
        return ParseResult::BadRequest;
    if (req.version != "HTTP/1.1" && req.version != "HTTP/1.0")
        return ParseResult::VersionNotSupported;

    // ---- Headers: "Name: value" lines until a blank line ----
    size_t pos = lineEnd + 2;
    while (true) {
        size_t end = raw.find("\r\n", pos);
        if (end == std::string::npos) return ParseResult::BadRequest;
        if (end == pos) break;  // blank line = end of headers

        std::string header = raw.substr(pos, end - pos);
        size_t colon = header.find(':');
        if (colon == std::string::npos || colon == 0)
            return ParseResult::BadRequest;

        std::string name = header.substr(0, colon);
        // HTTP forbids whitespace between the name and the colon ("Host : x").
        // Accepting it is a classic request-smuggling ingredient, so we reject it.
        if (name.find_first_of(" \t") != std::string::npos)
            return ParseResult::BadRequest;

        req.headers[toLower(name)] = trim(header.substr(colon + 1));
        pos = end + 2;
    }
    return ParseResult::Ok;
}
