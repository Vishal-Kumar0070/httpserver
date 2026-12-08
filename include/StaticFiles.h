#pragma once
#include <string>

struct FileResult {
    int status;
    std::string contentType;
    std::string body;
};

// Maps a request path (like "/style.css?v=2") to a file under docRoot.
FileResult serveStatic(const std::string& docRoot, const std::string& rawPath);