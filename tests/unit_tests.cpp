// Unit tests for the request parser. Build and run with:  make unit
#include <cstdio>
#include <string>
#include "HttpParser.h"

static int failures = 0;
#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) { std::printf("  FAIL line %d: %s\n", __LINE__, #cond); ++failures; } \
        else         { std::printf("  ok   %s\n", #cond); }              \
    } while (0)

int main() {
    std::printf("parser unit tests\n");
    HttpRequest r;

    CHECK(parseRequest("GET /a?b=1 HTTP/1.1\r\nHost: x\r\nX-Foo:  bar \r\n\r\n", r) == ParseResult::Ok);
    CHECK(r.method == "GET" && r.path == "/a?b=1" && r.version == "HTTP/1.1");
    CHECK(r.headers["host"] == "x");           // names are lowercased
    CHECK(r.headers["x-foo"] == "bar");        // values are trimmed

    HttpRequest r2;
    CHECK(parseRequest("GARBAGE\r\n\r\n", r2) == ParseResult::BadRequest);
    CHECK(parseRequest("GET\r\n\r\n", r2) == ParseResult::BadRequest);
    CHECK(parseRequest("GET noslash HTTP/1.1\r\nHost: x\r\n\r\n", r2) == ParseResult::BadRequest);
    CHECK(parseRequest("GET / FTP/1.1\r\nHost: x\r\n\r\n", r2) == ParseResult::BadRequest);
    CHECK(parseRequest("GET / HTTP/2.0\r\nHost: x\r\n\r\n", r2) == ParseResult::VersionNotSupported);
    CHECK(parseRequest("GET / HTTP/1.1\r\nNoColonHere\r\n\r\n", r2) == ParseResult::BadRequest);
    CHECK(parseRequest("GET / HTTP/1.1\r\n: nothing\r\n\r\n", r2) == ParseResult::BadRequest);
    CHECK(parseRequest("GET / HTTP/1.1\r\nHost : x\r\n\r\n", r2) == ParseResult::BadRequest);  // space before colon
    CHECK(parseRequest("GET / HTTP/1.1\r\nHost: x\r\n", r2) == ParseResult::BadRequest);       // no blank line
    CHECK(parseRequest("", r2) == ParseResult::BadRequest);

    std::printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
    return failures ? 1 : 0;
}
