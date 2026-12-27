#include "Logger.h"

#include <atomic>
#include <cstdio>
#include <ctime>
#include <mutex>

namespace {
std::atomic<bool> g_enabled{false};
std::mutex g_mutex;  // several threads may log at once; the mutex keeps lines from interleaving
}  // namespace

namespace logger {

void setEnabled(bool on) { g_enabled = on; }
bool enabled() { return g_enabled; }

void log(const std::string& line) {
    if (!g_enabled) return;
    char stamp[32];
    std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_r(&now, &tm);  // localtime_r (not localtime) is the thread-safe version
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &tm);

    std::lock_guard<std::mutex> lock(g_mutex);
    std::fprintf(stdout, "[%s] %s\n", stamp, line.c_str());
    std::fflush(stdout);
}

}  // namespace logger
