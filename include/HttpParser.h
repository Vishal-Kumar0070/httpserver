#pragma once
#include <string>
#include "HttpRequest.h"

enum class ParseResult { Ok, BadRequest, VersionNotSupported };

// Parses the raw request text (request line + headers + final blank line) into req.
ParseResult parseRequest(const std::string& raw, HttpRequest& req);
