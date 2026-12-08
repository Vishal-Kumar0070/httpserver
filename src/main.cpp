#include <iostream>
#include <string>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include "HttpParser.h"
#include "StaticFiles.h"

static bool sendAll(int fd, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        ssize_t n = send(fd, data.data() + sent, data.size() - sent, 0);
        if (n <= 0) return false;
        sent += n;
    }
    return true;
}

static void sendResponse(int fd, int code, const std::string& reason,
                         const std::string& contentType, const std::string& body,
                         const std::string& extraHeaders = "") {
    std::string resp =
        "HTTP/1.1 " + std::to_string(code) + " " + reason + "\r\n"
        "Content-Type: " + contentType + "\r\n"
        "Content-Length: " + std::to_string(body.size()) + "\r\n"
        "Connection: close\r\n" + extraHeaders +
        "\r\n" + body;
    sendAll(fd, resp);
}

static std::string reasonPhrase(int code) {
    switch (code) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 500: return "Internal Server Error";
        default:  return "Unknown";
    }
}

// Keeps reading until the blank line that ends the headers.
static bool readRequest(int fd, std::string& raw) {
    const size_t MAX_HEADER_BYTES = 8192;
    char buf[4096];
    while (raw.find("\r\n\r\n") == std::string::npos) {
        if (raw.size() > MAX_HEADER_BYTES) return false;
        ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) return false;
        raw.append(buf, n);
    }
    return true;
}

int main(int argc, char* argv[]) {
    int port = (argc > 1) ? std::atoi(argv[1]) : 8080;

    // 1. Create a TCP socket
    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) { perror("socket"); return 1; }

    // Let us restart the server immediately without "Address already in use"
    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    // 2. Bind to a port on all network interfaces
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);
    if (bind(server_fd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("bind");
        return 1;
    }

    // 3. Start listening
    if (listen(server_fd, 128) < 0) { perror("listen"); return 1; }
    std::cout << "Listening on port " << port << "\n";

    // 4. Serve clients, one at a time (for now)
    while (true) {
        int client_fd = accept(server_fd, nullptr, nullptr);
        if (client_fd < 0) { perror("accept"); continue; }

               std::string raw;
        if (!readRequest(client_fd, raw)) {
            sendResponse(client_fd, 400, "Bad Request", "text/plain", "Bad Request\n");
            close(client_fd);
            continue;
        }

        HttpRequest req;
        ParseResult result = parseRequest(raw, req);

        if (result == ParseResult::VersionNotSupported) {
            sendResponse(client_fd, 505, "HTTP Version Not Supported",
                         "text/plain", "HTTP Version Not Supported\n");
        } else if (result == ParseResult::BadRequest || req.headers.count("host") == 0) {
            sendResponse(client_fd, 400, "Bad Request", "text/plain", "Bad Request\n");
        } else if (req.method != "GET") {
            sendResponse(client_fd, 405, "Method Not Allowed", "text/plain",
                         "Method Not Allowed\n", "Allow: GET\r\n");
        } else {
            FileResult f = serveStatic("www", req.path);
            sendResponse(client_fd, f.status, reasonPhrase(f.status),
                         f.contentType, f.body);
        }
        close(client_fd);
    }
}