#ifndef SABIT_APP_SESSION_H
#define SABIT_APP_SESSION_H

#include <string>
#include <mutex>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include "src/camera/icamera.h"
#include "src/detect/detection.h"

namespace sabit::app {

struct SessionInfo {
    std::string session_id;
    std::string folder_name;
    std::string folder_path;
    std::string location{"Semarang"};
    std::string target{"Hilal"};
    std::string observer{"Sabit Observer"};
    std::string start_time_utc;
    std::string end_time_utc;
    uint64_t frames_captured{0};
    uint64_t frames_recorded{0};
    uint64_t detections_count{0};
    uint64_t disk_usage_bytes{0};
    std::string camera_driver;
    std::string camera_model;
    std::string camera_serial;
    std::string mount_driver;
    std::string mount_name;
    std::string mount_prog_id;
    bool is_active{false};

    // AI & Astrometric Telemetry Summary (Stage 1)
    bool has_detection_telemetry{false};
    std::string ai_model;
    std::string last_coord_source{"Ephem-Sync"};
    double last_det_conf{0.0};
    double max_det_conf{0.0};
    double last_det_alt_deg{0.0};
    double last_det_az_deg{0.0};
    bool last_det_has_measured{false};
    double last_det_residual_arcmin{0.0};
    double last_det_elong_deg{0.0};
};

class Session {
public:
    Session();
    ~Session();

    bool start(
        const std::string& base_captures_dir,
        const std::string& location,
        const std::string& target,
        const camera::CameraCaps& caps,
        const std::string& observer = "Sabit Observer"
    );

    void finish();

    void update_counts(uint64_t captured, uint64_t recorded, uint64_t detections);
    void add_recorded_bytes(uint64_t bytes);
    void set_mount_info(const std::string& driver, const std::string& name, const std::string& prog_id);
    void record_detection_telemetry(const detect::Detection& det);
    void write_manifest(bool recalc_disk_usage = false);
    void log_event(const std::string& message);

    std::string begin_capture_event(const std::string& capture_type, int target_count, const std::string& format);
    void end_capture_event();

    [[nodiscard]] std::string get_frame_filepath(const std::string& ext, uint64_t seq) const;
    [[nodiscard]] std::string get_capture_metadata_csv_filepath() const;
    [[nodiscard]] std::string get_log_filepath() const;
    [[nodiscard]] std::string get_detections_csv_filepath() const;
    [[nodiscard]] std::string get_manifest_filepath() const;
    [[nodiscard]] std::string get_logs_dir() const;
    [[nodiscard]] std::string get_captures_dir() const;
    [[nodiscard]] std::string get_current_event_dir() const;

    [[nodiscard]] SessionInfo info() const;
    [[nodiscard]] bool is_active() const;

    bool export_diagnostic_zip(const std::string& zip_dest_path, bool mask_coordinates = false) const;

private:
    void finish_locked();
    void calculate_disk_usage_locked();
    void write_manifest_unlocked(const SessionInfo& snap, const std::string& logs_dir, const std::string& captures_dir) const;

    mutable std::mutex mutex_;
    SessionInfo info_{};
    std::ofstream log_stream_;
    std::string logs_dir_;
    std::string captures_dir_;
    std::string current_event_dir_;
    std::string current_event_prefix_;
};

} // namespace sabit::app

#endif // SABIT_APP_SESSION_H
