#include "src/detect/detection_log.h"
#include "src/core/clock.h"
#include "src/core/utf8_path.h"
#include <iomanip>
#include <filesystem>
#include <sstream>
#include <cmath>

namespace sabit::detect {

namespace {

std::string format_opt_double(bool present, double val, int precision) {
    if (!present) return "";
    std::ostringstream ss;
    ss << std::fixed << std::setprecision(precision) << val;
    return ss.str();
}

std::string escape_csv_text(const std::string& raw) {
    std::string out;
    out.reserve(raw.size() + 2);
    out.push_back('"');
    for (char c : raw) {
        if (c == '"') out += "\"\"";
        else if (c != '\n' && c != '\r') out.push_back(c);
    }
    out.push_back('"');
    return out;
}

void write_detection_row(std::ofstream& out, const std::string& time_str, const core::Frame& frame, const Detection& det) {
    const double cx = static_cast<double>(det.x) + static_cast<double>(det.width) * 0.5;
    const double cy = static_cast<double>(det.y) + static_cast<double>(det.height) * 0.5;
    const bool has_scale = det.pixel_scale_arcsec > 0.0;

    out << time_str << ","
        << frame.seq << ","
        << escape_csv_text(det.label) << ","
        << std::fixed << std::setprecision(4) << det.confidence << ","
        << std::fixed << std::setprecision(2) << det.x << ","
        << std::fixed << std::setprecision(2) << det.y << ","
        << std::fixed << std::setprecision(2) << det.width << ","
        << std::fixed << std::setprecision(2) << det.height << ","
        << frame.exposure_us << ","
        << std::fixed << std::setprecision(1) << frame.gain << ","
        << format_opt_double(std::isfinite(frame.sensor_temp_c), frame.sensor_temp_c, 1) << ","
        << escape_csv_text(det.ai_model) << ","
        << std::fixed << std::setprecision(2) << cx << ","
        << std::fixed << std::setprecision(2) << cy << ","
        << escape_csv_text(det.coord_source) << ","
        << format_opt_double(det.has_ephemeris, det.site_lat_deg, 5) << ","
        << format_opt_double(det.has_ephemeris, det.site_lon_deg, 5) << ","
        << format_opt_double(det.has_ephemeris, det.site_elev_m, 1) << ","
        << format_opt_double(det.has_ephemeris, det.ephem_moon_alt_deg, 4) << ","
        << format_opt_double(det.has_ephemeris, det.ephem_moon_az_deg, 4) << ","
        << format_opt_double(det.has_ephemeris, det.ephem_sun_alt_deg, 4) << ","
        << format_opt_double(det.has_ephemeris, det.ephem_sun_az_deg, 4) << ","
        << format_opt_double(det.has_ephemeris, det.elongation_deg, 4) << ","
        << format_opt_double(det.has_ephemeris, det.arcv_deg, 4) << ","
        << format_opt_double(det.has_ephemeris, det.daz_deg, 4) << ","
        << format_opt_double(has_scale, det.pixel_scale_arcsec, 3) << ","
        << format_opt_double(has_scale, det.offset_x_arcmin, 3) << ","
        << format_opt_double(has_scale, det.offset_y_arcmin, 3) << ","
        << format_opt_double(det.has_measured_coords, det.ref_center_alt_deg, 4) << ","
        << format_opt_double(det.has_measured_coords, det.ref_center_az_deg, 4) << ","
        << format_opt_double(det.has_measured_coords, det.measured_alt_deg, 4) << ","
        << format_opt_double(det.has_measured_coords, det.measured_az_deg, 4) << ","
        << format_opt_double(det.has_measured_coords && det.has_ephemeris, det.ephem_residual_arcmin, 3) << "\n";
}

} // namespace

const char* DetectionLogger::csv_header() {
    return "timestamp_utc,frame_id,label,confidence,x,y,width,height,exposure_us,gain,sensor_temp_c,"
           "ai_model,bbox_cx_px,bbox_cy_px,coord_source,"
           "site_lat_deg,site_lon_deg,site_elev_m,"
           "ephem_moon_alt_deg,ephem_moon_az_deg,ephem_sun_alt_deg,ephem_sun_az_deg,"
           "elongation_deg,arcv_deg,daz_deg,"
           "pixel_scale_arcsec,offset_x_arcmin,offset_y_arcmin,"
           "ref_center_alt_deg,ref_center_az_deg,"
           "bbox_measured_alt_deg,bbox_measured_az_deg,ephem_residual_arcmin";
}

DetectionLogger::DetectionLogger(const std::string& csv_path) {
    if (!csv_path.empty()) {
        open(csv_path);
    }
}

DetectionLogger::~DetectionLogger() {
    close();
}

bool DetectionLogger::open(const std::string& csv_path) {
    std::lock_guard<std::mutex> lock(mutex_);
    close_unlocked();
    csv_path_ = csv_path;
    const std::filesystem::path p = core::utf8_to_path(csv_path_);

    std::error_code ec;
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path(), ec);
    }
    ec.clear();
    bool exists = std::filesystem::exists(p, ec);
    if (ec) return false;
    bool is_empty = false;
    if (exists) {
        is_empty = (std::filesystem::file_size(p, ec) == 0);
    }

    out_.open(p, std::ios::app);
    if (!out_.is_open()) {
        return false;
    }

    if (!exists || is_empty) {
        out_ << csv_header() << "\n";
        out_.flush();
    }

    return true;
}

void DetectionLogger::close_unlocked() {
    if (out_.is_open()) {
        out_.flush();
        out_.close();
    }
}

void DetectionLogger::close() {
    std::lock_guard<std::mutex> lock(mutex_);
    close_unlocked();
}

void DetectionLogger::log(const core::Frame& frame, const Detection& detection) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!out_.is_open()) return;

    std::string time_str = core::Clock::to_iso8601(frame.timestamp_utc);
    write_detection_row(out_, time_str, frame, detection);
    ++logged_count_;
}

void DetectionLogger::log_batch(const core::Frame& frame, const std::vector<Detection>& detections) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!out_.is_open()) return;

    std::string time_str = core::Clock::to_iso8601(frame.timestamp_utc);

    for (const auto& det : detections) {
        write_detection_row(out_, time_str, frame, det);
        ++logged_count_;
    }
    out_.flush();
}

void DetectionLogger::flush() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (out_.is_open()) {
        out_.flush();
    }
}

} // namespace sabit::detect
