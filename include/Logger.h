#pragma once
#include <string>

// Tiny thread-safe logger. Logging is off unless the server is started with -v,
// because printing a line per request would distort benchmark results.
namespace logger {
void setEnabled(bool on);
bool enabled();
void log(const std::string& line);
}  // namespace logger
