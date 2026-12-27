#include "src/core/logger.h"
#include "src/core/clock.h"
#include "src/core/utf8_path.h"
#include <iostream>
#include <fstream>
#include <mutex>
#include <atomic>
#include <filesystem>
#include <deque>

namespace sabit::core {

static std::mutex g_log_mutex;
static std::atomic<LogLevel> g_current_level{LogLevel::Info};
static std::ofstream g_app_log_stream;
static std::ofstream g_session_log_stream;
static std::deque<std::string> g_ui_queue;

static const char* level_to_string(LogLevel level) {
    switch (level) {
        case LogLevel::Trace:    return "TRACE";
        case LogLevel::Debug:    return "DEBUG";
        case LogLevel::Info:     return "INFO ";
        case LogLevel::Warn:     return "WARN ";
        case LogLevel::Error:    return "ERROR";
        case LogLevel::Critical: return "CRIT ";
        default:                 return "INFO ";
    }
}

void Logger::init(const std::string& app_log_dir, bool verbose) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    g_current_level.store(verbose ? LogLevel::Debug : LogLevel::Info, std::memory_order_relaxed);

    if (!app_log_dir.empty()) {
        try {
            std::filesystem::path dir_path = utf8_to_path(app_log_dir);
            std::filesystem::create_directories(dir_path);
            std::filesystem::path log_file = dir_path / "app.log";
            g_app_log_stream.open(log_file, std::ios::out | std::ios::app);
        } catch (...) {
            std::cerr << "[Logger] Failed to open app log directory: " << app_log_dir << std::endl;
        }
    }
}

void Logger::set_session_log(const std::string& session_log_path) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_session_log_stream.is_open()) {
        g_session_log_stream.close();
    }
    try {
        std::filesystem::path p = utf8_to_path(session_log_path);
        if (p.has_parent_path()) {
            std::filesystem::create_directories(p.parent_path());
        }
        g_session_log_stream.open(p, std::ios::out | std::ios::app);
    } catch (...) {
        std::cerr << "[Logger] Failed to open session log: " << session_log_path << std::endl;
    }
}

void Logger::close_session_log() {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_session_log_stream.is_open()) {
        g_session_log_stream.close();
    }
}

void Logger::set_level(LogLevel level) {
    g_current_level.store(level, std::memory_order_relaxed);
}

LogLevel Logger::get_level() {
    return g_current_level.load(std::memory_order_relaxed);
}

void Logger::log(LogLevel level, std::string_view msg) {
    if (static_cast<int>(level) < static_cast<int>(g_current_level.load(std::memory_order_relaxed))) {
        return;
    }

    std::string timestamp = Clock::to_iso8601(Clock::now_utc());
    const char* lvl_str = level_to_string(level);

    std::lock_guard<std::mutex> lock(g_log_mutex);

    // Console output (avoid std::endl flush stall on non-error levels)
    std::ostream& os = (level >= LogLevel::Warn) ? std::cerr : std::cout;
    os << "[" << timestamp << "] [" << lvl_str << "] " << msg << '\n';
    if (level >= LogLevel::Error) {
        os.flush();
    }

    // App log stream
    if (g_app_log_stream.is_open()) {
        g_app_log_stream << "[" << timestamp << "] [" << lvl_str << "] " << msg << '\n';
        if (level >= LogLevel::Warn) {
            g_app_log_stream.flush();
        }
    }

    // Session log stream
    if (g_session_log_stream.is_open()) {
        g_session_log_stream << "[" << timestamp << "] [" << lvl_str << "] " << msg << '\n';
        if (level >= LogLevel::Warn) {
            g_session_log_stream.flush();
        }
    }

    // In-memory queue for the UI Live Log panel (bounded, drop-oldest)
    std::string short_ts = (timestamp.size() >= 19) ? timestamp.substr(11, 8) : timestamp;
    g_ui_queue.push_back(std::string("[") + short_ts + "] [" + lvl_str + "] " + std::string(msg));
    if (g_ui_queue.size() > 500) g_ui_queue.pop_front();
}

std::vector<std::string> Logger::drain_recent() {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    std::vector<std::string> out(g_ui_queue.begin(), g_ui_queue.end());
    g_ui_queue.clear();
    return out;
}

} // namespace sabit::core
