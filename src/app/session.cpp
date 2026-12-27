#include "src/app/session.h"
#include "src/core/clock.h"
#include "src/core/logger.h"
#include "src/core/utf8_path.h"

#include <iomanip>
#include <sstream>
#include <chrono>
#include <cctype>
#include <algorithm>

namespace sabit::app {

namespace {

std::string sanitize_filename(const std::string& input) {
    std::string clean;
    clean.reserve(input.size());
    for (unsigned char uc : input) {
        char c = static_cast<char>(uc);
        if (uc < 0x20 || c == ' ' || c == ':' || c == '/' || c == '\\' || c == '?' ||
            c == '*' || c == '|' || c == '<' || c == '>' || c == '"') {
            clean.push_back('_');
        } else {
            clean.push_back(c);
        }
    }
    // Trim trailing dots and spaces (forbidden on Windows NTFS)
    while (!clean.empty() && (clean.back() == '.' || clean.back() == ' ')) {
        clean.pop_back();
    }
    if (clean.empty()) {
        return "Item";
    }
    // Guard against Windows reserved device names (CON, PRN, AUX, NUL, COM1-9, LPT1-9)
    std::string upper = clean;
    std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char ch) {
        return static_cast<char>(std::toupper(ch));
    });
    if (upper == "CON" || upper == "PRN" || upper == "AUX" || upper == "NUL" ||
        (upper.size() == 4 && (upper.rfind("COM", 0) == 0 || upper.rfind("LPT", 0) == 0) &&
         upper[3] >= '1' && upper[3] <= '9')) {
        clean = "_" + clean;
    }
    return clean;
}

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char uc : s) {
        switch (uc) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (uc < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", uc);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(uc));
                }
                break;
        }
    }
    return out;
}

std::string get_datetime_str(const core::Clock::TimePoint& tp) {
    auto tt = std::chrono::system_clock::to_time_t(tp);
    std::tm gm{};
#if defined(_WIN32)
    gmtime_s(&gm, &tt);
#else
    gmtime_r(&tt, &gm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y%m%d_%H%M%S", &gm);
    return std::string(buf);
}

} // namespace

Session::Session() = default;

Session::~Session() {
    finish();
}

bool Session::start(
    const std::string& base_captures_dir,
    const std::string& location,
    const std::string& target,
    const camera::CameraCaps& caps,
    const std::string& observer
) {
    SessionInfo snap;
    std::string snap_logs_dir;
    std::string snap_captures_dir;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (info_.is_active) {
            finish_locked();
        }

        auto now = core::Clock::now_utc();
        std::string dt_str = get_datetime_str(now);
        std::string clean_loc = sanitize_filename(location.empty() ? "Observation" : location);
        std::string clean_target = sanitize_filename(target.empty() ? "Hilal" : target);

        // Synthetic simulator sessions are explicitly tagged in folder name
        const std::string sim_prefix = (caps.driver == "sim") ? "[SIMULATOR]_" : "";
        std::string folder_name = sim_prefix + "Session_" + dt_str + "_" + clean_loc + "_" + clean_target;
        std::filesystem::path base_path = base_captures_dir.empty()
            ? std::filesystem::path("Captures")
            : core::utf8_to_path(base_captures_dir);
        std::filesystem::path session_dir = base_path / core::utf8_to_path(folder_name);

        // Handle collision if folder already exists (non-throwing)
        std::error_code ec;
        int counter = 1;
        while (std::filesystem::exists(session_dir, ec) && !ec && counter < 10000) {
            folder_name = sim_prefix + "Session_" + dt_str + "_" + clean_loc + "_" + clean_target + "_" + std::to_string(counter++);
            session_dir = base_path / core::utf8_to_path(folder_name);
        }

        ec.clear();
        std::filesystem::create_directories(session_dir, ec);
        if (ec) {
            SABIT_LOG_ERROR("Failed to create session directory: ", core::path_to_utf8(session_dir), " (", ec.message(), ")");
            return false;
        }

        // Create organized subfolders: logs/ and captures/
        std::filesystem::path logs_dir = session_dir / "logs";
        std::filesystem::path captures_dir = session_dir / "captures";
        std::filesystem::create_directories(logs_dir, ec);
        std::filesystem::create_directories(captures_dir, ec);

        logs_dir_ = core::path_to_utf8(logs_dir);
        captures_dir_ = core::path_to_utf8(captures_dir);
        current_event_dir_.clear();
        current_event_prefix_.clear();

        info_.session_id = folder_name;
        info_.folder_name = folder_name;
        info_.folder_path = core::path_to_utf8(session_dir);
        info_.location = location;
        info_.target = target;
        info_.observer = observer;
        info_.start_time_utc = core::Clock::to_iso8601(now);
        info_.end_time_utc = "";
        info_.frames_captured = 0;
        info_.frames_recorded = 0;
        info_.detections_count = 0;
        info_.disk_usage_bytes = 0;
        info_.camera_driver = caps.driver;
        info_.camera_model = caps.model;
        info_.camera_serial = caps.serial;
        info_.mount_driver.clear();
        info_.mount_name.clear();
        info_.mount_prog_id.clear();
        info_.is_active = true;
        info_.has_detection_telemetry = false;
        info_.ai_model.clear();
        info_.last_coord_source = "Ephem-Sync";
        info_.last_det_conf = 0.0;
        info_.max_det_conf = 0.0;
        info_.last_det_alt_deg = 0.0;
        info_.last_det_az_deg = 0.0;
        info_.last_det_has_measured = false;
        info_.last_det_residual_arcmin = 0.0;
        info_.last_det_elong_deg = 0.0;

        // Open session.log in logs/ folder
        std::filesystem::path log_path = logs_dir / "session.log";
        if (log_stream_.is_open()) {
            log_stream_.close();
        }
        log_stream_.open(log_path, std::ios::app);
        if (log_stream_.is_open()) {
            log_stream_ << "=== Sabit Session Log: " << info_.session_id << " ===\n";
            log_stream_ << "Started (UTC): " << info_.start_time_utc << "\n";
            log_stream_ << "Location: " << info_.location << ", Target: " << info_.target << ", Observer: " << info_.observer << "\n";
            log_stream_ << "Camera: " << info_.camera_model << " [" << info_.camera_driver << "] SN: " << info_.camera_serial << "\n";
            log_stream_ << "Storage Organization: Logs -> logs/, Captures -> captures/<event_timestamp>/\n";
            log_stream_ << "----------------------------------------\n";
            log_stream_.flush();
        }

        snap = info_;
        snap_logs_dir = logs_dir_;
        snap_captures_dir = captures_dir_;
    }

    write_manifest_unlocked(snap, snap_logs_dir, snap_captures_dir);
    SABIT_LOG_INFO("Session started: ", snap.folder_path);
    return true;
}

void Session::finish_locked() {
    if (!info_.is_active) return;

    info_.end_time_utc = core::Clock::to_iso8601(core::Clock::now_utc());
    info_.is_active = false;

    calculate_disk_usage_locked();

    if (log_stream_.is_open()) {
        log_stream_ << "----------------------------------------\n";
        log_stream_ << "Finished (UTC): " << info_.end_time_utc << "\n";
        log_stream_ << "Total Captured: " << info_.frames_captured
                    << ", Recorded: " << info_.frames_recorded
                    << ", Detections: " << info_.detections_count << "\n";
        log_stream_ << "Total Disk Usage: " << (info_.disk_usage_bytes / 1024 / 1024) << " MB\n";
        log_stream_.flush();
        log_stream_.close();
    }

    write_manifest_unlocked(info_, logs_dir_, captures_dir_);
    SABIT_LOG_INFO("Session finished: ", info_.folder_path);
}

void Session::finish() {
    std::lock_guard<std::mutex> lock(mutex_);
    finish_locked();
}

void Session::update_counts(uint64_t captured, uint64_t recorded, uint64_t detections) {
    std::lock_guard<std::mutex> lock(mutex_);
    info_.frames_captured = captured;
    info_.frames_recorded = recorded;
    info_.detections_count = detections;
}

void Session::add_recorded_bytes(uint64_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    info_.disk_usage_bytes += bytes;
}

void Session::set_mount_info(const std::string& driver, const std::string& name, const std::string& prog_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    info_.mount_driver = driver;
    info_.mount_name = name;
    info_.mount_prog_id = prog_id;
}

void Session::record_detection_telemetry(const detect::Detection& det) {
    std::lock_guard<std::mutex> lock(mutex_);
    info_.has_detection_telemetry = true;
    if (!det.ai_model.empty()) {
        info_.ai_model = det.ai_model;
    }
    info_.last_coord_source = det.coord_source.empty() ? "Ephem-Sync" : det.coord_source;
    info_.last_det_conf = static_cast<double>(det.confidence);
    if (info_.last_det_conf > info_.max_det_conf) {
        info_.max_det_conf = info_.last_det_conf;
    }
    info_.last_det_has_measured = det.has_measured_coords;
    if (det.has_measured_coords) {
        info_.last_det_alt_deg = det.measured_alt_deg;
        info_.last_det_az_deg = det.measured_az_deg;
        info_.last_det_residual_arcmin = det.ephem_residual_arcmin;
    } else if (det.has_ephemeris) {
        info_.last_det_alt_deg = det.ephem_moon_alt_deg;
        info_.last_det_az_deg = det.ephem_moon_az_deg;
        info_.last_det_residual_arcmin = 0.0;
    }
    if (det.has_ephemeris) {
        info_.last_det_elong_deg = det.elongation_deg;
    }
}

void Session::calculate_disk_usage_locked() {
    uint64_t total = 0;
    try {
        std::error_code ec;
        const std::filesystem::path folder_p = core::utf8_to_path(info_.folder_path);
        if (!info_.folder_path.empty() && std::filesystem::exists(folder_p, ec) && !ec) {
            for (const auto& entry : std::filesystem::recursive_directory_iterator(folder_p, ec)) {
                if (ec) break;
                if (entry.is_regular_file(ec) && !ec) {
                    auto sz = entry.file_size(ec);
                    if (!ec) total += sz;
                }
            }
        }
    } catch (...) {}
    info_.disk_usage_bytes = total;
}

void Session::write_manifest(bool recalc_disk_usage) {
    SessionInfo snap;
    std::string snap_logs_dir;
    std::string snap_captures_dir;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (info_.folder_path.empty()) return;
        snap = info_;
        snap_logs_dir = logs_dir_;
        snap_captures_dir = captures_dir_;
    }

    // Only traverse the entire session directory when explicitly requested (e.g. session finish);
    // periodic 5s manifest writes use the incrementally tracked disk_usage_bytes (PERF-005).
    if (recalc_disk_usage) {
        uint64_t total = 0;
        try {
            std::error_code ec;
            const std::filesystem::path folder_p = core::utf8_to_path(snap.folder_path);
            if (std::filesystem::exists(folder_p, ec) && !ec) {
                for (const auto& entry : std::filesystem::recursive_directory_iterator(folder_p, ec)) {
                    if (ec) break;
                    if (entry.is_regular_file(ec) && !ec) {
                        auto sz = entry.file_size(ec);
                        if (!ec) total += sz;
                    }
                }
            }
        } catch (...) {}
        snap.disk_usage_bytes = total;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (info_.folder_path == snap.folder_path) {
                info_.disk_usage_bytes = total;
            }
        }
    }

    write_manifest_unlocked(snap, snap_logs_dir, snap_captures_dir);
}

void Session::write_manifest_unlocked(const SessionInfo& snap, const std::string& logs_dir, const std::string& captures_dir) const {
    if (snap.folder_path.empty()) return;

    std::filesystem::path primary_dir = logs_dir.empty() ? core::utf8_to_path(snap.folder_path) : core::utf8_to_path(logs_dir);
    std::filesystem::path final_path = primary_dir / "session.json";
    std::filesystem::path temp_path = primary_dir / "session.json.tmp";

    std::ostringstream ss;
    ss << "{\n"
       << "  \"schema\": 2,\n"
       << "  \"session_id\": \"" << json_escape(snap.session_id) << "\",\n"
       << "  \"location\": \"" << json_escape(snap.location) << "\",\n"
       << "  \"target\": \"" << json_escape(snap.target) << "\",\n"
       << "  \"observer\": \"" << json_escape(snap.observer) << "\",\n"
       << "  \"start_time_utc\": \"" << json_escape(snap.start_time_utc) << "\",\n"
       << "  \"end_time_utc\": \"" << json_escape(snap.end_time_utc) << "\",\n"
       << "  \"is_active\": " << (snap.is_active ? "true" : "false") << ",\n"
       << "  \"data_source\": \"" << (snap.camera_driver == "sim" ? "[SIMULATOR] SYNTHETIC DATA - NOT A REAL OBSERVATION" : "hardware") << "\",\n"
       << "  \"is_simulator\": " << (snap.camera_driver == "sim" ? "true" : "false") << ",\n"
       << "  \"structure\": {\n"
       << "    \"logs_dir\": \"" << json_escape(logs_dir.empty() ? "logs" : logs_dir) << "\",\n"
       << "    \"captures_dir\": \"" << json_escape(captures_dir.empty() ? "captures" : captures_dir) << "\"\n"
       << "  },\n"
       << "  \"metrics\": {\n"
       << "    \"frames_captured\": " << snap.frames_captured << ",\n"
       << "    \"frames_recorded\": " << snap.frames_recorded << ",\n"
       << "    \"detections_count\": " << snap.detections_count << ",\n"
       << "    \"disk_usage_bytes\": " << snap.disk_usage_bytes << "\n"
       << "  },\n"
       << "  \"camera\": {\n"
       << "    \"driver\": \"" << json_escape(snap.camera_driver) << "\",\n"
       << "    \"model\": \"" << json_escape(snap.camera_model) << "\",\n"
       << "    \"serial\": \"" << json_escape(snap.camera_serial) << "\"\n"
       << "  },\n"
       << "  \"mount\": {\n"
       << "    \"driver\": \"" << json_escape(snap.mount_driver) << "\",\n"
       << "    \"name\": \"" << json_escape(snap.mount_name) << "\",\n"
       << "    \"prog_id\": \"" << json_escape(snap.mount_prog_id) << "\"\n"
       << "  },\n"
       << "  \"ai_telemetry\": {\n"
       << "    \"has_telemetry\": " << (snap.has_detection_telemetry ? "true" : "false") << ",\n"
       << "    \"model\": \"" << json_escape(snap.ai_model) << "\",\n"
       << "    \"coord_source\": \"" << json_escape(snap.last_coord_source) << "\",\n"
       << "    \"last_confidence\": " << std::fixed << std::setprecision(4) << snap.last_det_conf << ",\n"
       << "    \"max_confidence\": " << std::fixed << std::setprecision(4) << snap.max_det_conf << ",\n"
       << "    \"has_measured_coords\": " << (snap.last_det_has_measured ? "true" : "false") << ",\n"
       << "    \"last_alt_deg\": " << std::fixed << std::setprecision(4) << snap.last_det_alt_deg << ",\n"
       << "    \"last_az_deg\": " << std::fixed << std::setprecision(4) << snap.last_det_az_deg << ",\n"
       << "    \"last_residual_arcmin\": " << std::fixed << std::setprecision(2) << snap.last_det_residual_arcmin << ",\n"
       << "    \"last_elongation_deg\": " << std::fixed << std::setprecision(3) << snap.last_det_elong_deg << "\n"
       << "  }\n"
       << "}\n";

    std::ofstream out(temp_path, std::ios::trunc);
    if (out.is_open()) {
        out << ss.str();
        out.flush();
        bool ok = out.good();
        out.close();

        std::error_code ec;
        if (ok) {
            std::filesystem::rename(temp_path, final_path, ec);
            if (ec) {
                ec.clear();
                std::filesystem::copy_file(temp_path, final_path, std::filesystem::copy_options::overwrite_existing, ec);
                std::filesystem::remove(temp_path, ec);
            }

            // Also duplicate manifest in root session folder for easy access
            std::filesystem::path root_manifest = core::utf8_to_path(snap.folder_path) / "session.json";
            if (root_manifest != final_path) {
                std::filesystem::copy_file(final_path, root_manifest, std::filesystem::copy_options::overwrite_existing, ec);
            }
        } else {
            std::filesystem::remove(temp_path, ec);
        }
    }
}

void Session::log_event(const std::string& message) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!log_stream_.is_open()) return;

    std::string time_str = core::Clock::to_iso8601(core::Clock::now_utc());
    log_stream_ << "[" << time_str << "] " << message << "\n";
    log_stream_.flush();
}

std::string Session::begin_capture_event(const std::string& capture_type, int target_count, const std::string& format) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto now = core::Clock::now_utc();
    std::string dt_str = get_datetime_str(now);
    std::string safe_target = sanitize_filename(info_.target.empty() ? "Hilal" : info_.target);

    std::string event_folder_name;
    if (target_count == 1 || capture_type == "Snapshot") {
        event_folder_name = "Snapshot_" + dt_str;
        current_event_prefix_ = "Snapshot_" + dt_str;
    } else if (format == "avi" || format == "mp4") {
        event_folder_name = "Video_" + dt_str;
        current_event_prefix_ = safe_target + "_" + dt_str;
    } else if (target_count < 0) {
        event_folder_name = "Sequence_" + dt_str + "_" + safe_target + "_Continuous";
        current_event_prefix_ = safe_target + "_" + dt_str;
    } else {
        event_folder_name = "Sequence_" + dt_str + "_" + safe_target + "_" + std::to_string(target_count) + "Frames";
        current_event_prefix_ = safe_target + "_" + dt_str;
    }

    std::filesystem::path base_cap = captures_dir_.empty()
        ? (core::utf8_to_path(info_.folder_path) / "captures")
        : core::utf8_to_path(captures_dir_);
    std::filesystem::path event_path = base_cap / core::utf8_to_path(event_folder_name);

    std::error_code ec;
    int col_idx = 1;
    while (std::filesystem::exists(event_path, ec) && !ec && col_idx < 1000) {
        event_path = base_cap / core::utf8_to_path(event_folder_name + "_" + std::to_string(col_idx++));
    }
    ec.clear();
    std::filesystem::create_directories(event_path, ec);
    current_event_dir_ = core::path_to_utf8(event_path);

    if (log_stream_.is_open()) {
        std::string time_str = core::Clock::to_iso8601(now);
        log_stream_ << "[" << time_str << "] [CAPTURE_EVENT] Created subfolder: " << event_folder_name
                    << " (Type: " << capture_type << ", Count: " << target_count << ", Format: " << format << ")\n";
        log_stream_.flush();
    }

    return current_event_dir_;
}

void Session::end_capture_event() {
    std::lock_guard<std::mutex> lock(mutex_);
    current_event_dir_.clear();
    current_event_prefix_.clear();
}

std::string Session::get_frame_filepath(const std::string& ext, uint64_t seq) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::filesystem::path dir = current_event_dir_.empty()
        ? (captures_dir_.empty() ? core::utf8_to_path(info_.folder_path) : core::utf8_to_path(captures_dir_))
        : core::utf8_to_path(current_event_dir_);

    std::string prefix = current_event_prefix_.empty()
        ? sanitize_filename(info_.target.empty() ? "Hilal" : info_.target)
        : current_event_prefix_;

    if (ext == "avi" || ext == "mp4") {
        return core::path_to_utf8(dir / core::utf8_to_path(prefix + "." + ext));
    }
    return core::path_to_utf8(dir / core::utf8_to_path(prefix + "_" + std::to_string(seq) + "." + ext));
}

std::string Session::get_capture_metadata_csv_filepath() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::filesystem::path dir = current_event_dir_.empty()
        ? (captures_dir_.empty() ? core::utf8_to_path(info_.folder_path) : core::utf8_to_path(captures_dir_))
        : core::utf8_to_path(current_event_dir_);
    return core::path_to_utf8(dir / "capture_metadata.csv");
}

std::string Session::get_log_filepath() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::filesystem::path dir = logs_dir_.empty() ? core::utf8_to_path(info_.folder_path) : core::utf8_to_path(logs_dir_);
    return core::path_to_utf8(dir / "session.log");
}

std::string Session::get_detections_csv_filepath() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::filesystem::path dir = logs_dir_.empty() ? core::utf8_to_path(info_.folder_path) : core::utf8_to_path(logs_dir_);
    return core::path_to_utf8(dir / "detections.csv");
}

std::string Session::get_manifest_filepath() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::filesystem::path dir = logs_dir_.empty() ? core::utf8_to_path(info_.folder_path) : core::utf8_to_path(logs_dir_);
    return core::path_to_utf8(dir / "session.json");
}

std::string Session::get_logs_dir() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return logs_dir_.empty() ? core::path_to_utf8(core::utf8_to_path(info_.folder_path) / "logs") : logs_dir_;
}

std::string Session::get_captures_dir() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return captures_dir_.empty() ? core::path_to_utf8(core::utf8_to_path(info_.folder_path) / "captures") : captures_dir_;
}

std::string Session::get_current_event_dir() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return current_event_dir_;
}

SessionInfo Session::info() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return info_;
}

bool Session::is_active() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return info_.is_active;
}

bool Session::export_diagnostic_zip(const std::string& zip_dest_path, bool mask_coordinates) const {
    std::filesystem::path manifest_path;
    std::filesystem::path log_path;
    std::filesystem::path csv_path;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (info_.folder_path.empty()) return false;
        std::filesystem::path log_dir = logs_dir_.empty() ? core::utf8_to_path(info_.folder_path) : core::utf8_to_path(logs_dir_);
        manifest_path = log_dir / "session.json";
        log_path = log_dir / "session.log";
        csv_path = log_dir / "detections.csv";
    }

    // Perform all file I/O unlocked with non-throwing std::error_code
    std::filesystem::path dest_dir = core::utf8_to_path(zip_dest_path).replace_extension("");
    std::error_code ec;
    std::filesystem::create_directories(dest_dir, ec);
    if (ec) {
        SABIT_LOG_ERROR("Failed to create diagnostic export directory: ", core::path_to_utf8(dest_dir), " (", ec.message(), ")");
        return false;
    }

    std::filesystem::path dest_manifest = dest_dir / "session.json";
    if (std::filesystem::exists(manifest_path, ec) && !ec) {
        std::filesystem::copy_file(manifest_path, dest_manifest, std::filesystem::copy_options::overwrite_existing, ec);
        if (!ec && mask_coordinates) {
            std::ifstream in(dest_manifest);
            std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            in.close();
            // Redact location field
            size_t pos = content.find("\"location\":");
            if (pos != std::string::npos) {
                size_t start = content.find("\"", pos + 11);
                size_t end = (start != std::string::npos) ? content.find("\"", start + 1) : std::string::npos;
                if (start != std::string::npos && end != std::string::npos) {
                    content.replace(start + 1, end - start - 1, "[REDACTED]");
                }
            }
            std::ofstream out(dest_manifest, std::ios::trunc);
            out << content;
        }
    }

    ec.clear();
    if (std::filesystem::exists(log_path, ec) && !ec) {
        std::filesystem::copy_file(log_path, dest_dir / "session.log", std::filesystem::copy_options::overwrite_existing, ec);
    }
    ec.clear();
    if (std::filesystem::exists(csv_path, ec) && !ec) {
        std::filesystem::copy_file(csv_path, dest_dir / "detections.csv", std::filesystem::copy_options::overwrite_existing, ec);
    }
    ec.clear();
    if (std::filesystem::exists("settings.json", ec) && !ec) {
        std::filesystem::path dest_settings = dest_dir / "settings.json";
        std::filesystem::copy_file("settings.json", dest_settings, std::filesystem::copy_options::overwrite_existing, ec);
        if (!ec && mask_coordinates) {
            std::ifstream in(dest_settings);
            std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            in.close();
            // Mask lat/lon
            size_t lat_pos = content.find("\"latitude\":");
            if (lat_pos != std::string::npos) {
                size_t comma = content.find_first_of(",\n\r}", lat_pos);
                if (comma != std::string::npos) {
                    content.replace(lat_pos, comma - lat_pos, "\"latitude\": 0.0");
                }
            }
            size_t lon_pos = content.find("\"longitude\":");
            if (lon_pos != std::string::npos) {
                size_t comma = content.find_first_of(",\n\r}", lon_pos);
                if (comma != std::string::npos) {
                    content.replace(lon_pos, comma - lon_pos, "\"longitude\": 0.0");
                }
            }
            std::ofstream out(dest_settings, std::ios::trunc);
            out << content;
        }
    }

    return true;
}

} // namespace sabit::app
