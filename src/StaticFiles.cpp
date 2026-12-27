#include "StaticFiles.h"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <unordered_map>

namespace fs = std::filesystem;

// Files bigger than this are refused instead of being loaded into memory.
// (A production server would stream them with sendfile(); see README "limitations".)
static const std::uintmax_t kMaxFileBytes = 32ull * 1024 * 1024;

static int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Turns "%20" into ' ' etc. Returns false on malformed encoding.
static bool urlDecode(const std::string& in, std::string& out) {
    out.clear();
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%') {
            if (i + 2 >= in.size()) return false;
            int hi = hexVal(in[i + 1]), lo = hexVal(in[i + 2]);
            if (hi < 0 || lo < 0) return false;
            out.push_back(static_cast<char>(hi * 16 + lo));
            i += 2;
        } else {
            out.push_back(in[i]);
        }
    }
    return true;
}

static std::string mimeType(std::string ext) {
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    static const std::unordered_map<std::string, std::string> types = {
        {".html", "text/html; charset=utf-8"},
        {".htm",  "text/html; charset=utf-8"},
        {".css",  "text/css; charset=utf-8"},
        {".js",   "text/javascript; charset=utf-8"},
        {".json", "application/json"},
        {".txt",  "text/plain; charset=utf-8"},
        {".png",  "image/png"},
        {".jpg",  "image/jpeg"},
        {".jpeg", "image/jpeg"},
        {".gif",  "image/gif"},
        {".svg",  "image/svg+xml"},
        {".ico",  "image/x-icon"},
        {".pdf",  "application/pdf"},
    };
    auto it = types.find(ext);
    return it != types.end() ? it->second : "application/octet-stream";
}

static FileResult error(int status, const std::string& msg) {
    return {status, "text/plain; charset=utf-8", msg + "\n"};
}

FileResult serveStatic(const std::string& docRoot, const std::string& rawPath) {
    // 1. Drop the query string / fragment
    std::string path = rawPath.substr(0, rawPath.find_first_of("?#"));

    // 2. Decode %XX, and reject embedded NUL bytes
    std::string decoded;
    if (!urlDecode(path, decoded) || decoded.find('\0') != std::string::npos)
        return error(400, "Bad Request");

    // 3. "/" or "/dir/" means index.html
    if (decoded.empty() || decoded.back() == '/') decoded += "index.html";

    // Remove leading slashes so the path stays relative to docRoot
    size_t start = decoded.find_first_not_of('/');
    std::string relative = (start == std::string::npos) ? "index.html" : decoded.substr(start);

    // 4. Resolve to real absolute paths (removes ".." and symlinks)
    std::error_code ec;
    fs::path root = fs::canonical(docRoot, ec);
    if (ec) return error(500, "Internal Server Error");

    fs::path target = fs::canonical(root / relative, ec);
    if (ec) return error(404, "Not Found");

    // 5. The security check: target must still be inside root
    std::string t = target.string(), r = root.string();
    bool inside = t.compare(0, r.size(), r) == 0 &&
                  (t.size() == r.size() || t[r.size()] == '/');
    if (!inside) return error(403, "Forbidden");

    if (!fs::is_regular_file(target, ec)) return error(404, "Not Found");

    // 6. Read the file in one go and return it
    std::uintmax_t size = fs::file_size(target, ec);
    if (ec) return error(500, "Internal Server Error");
    if (size > kMaxFileBytes) return error(500, "File too large to serve");

    std::ifstream file(target, std::ios::binary);
    if (!file) return error(403, "Forbidden");
    std::string body(static_cast<size_t>(size), '\0');
    if (size > 0 && !file.read(&body[0], static_cast<std::streamsize>(size)))
        return error(500, "Internal Server Error");
    return {200, mimeType(target.extension().string()), std::move(body)};
}
