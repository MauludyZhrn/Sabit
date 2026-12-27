#ifndef SABIT_APP_APP_CONTROLLER_H
#define SABIT_APP_APP_CONTROLLER_H

#include <memory>
#include <string>
#include <vector>
#include <atomic>
#include <deque>
#include <mutex>
#include <thread>
#include <condition_variable>
#include <functional>
#include <optional>

#include "src/core/frame.h"
#include "src/core/result.h"
#include "src/core/ring_buffer.h"
#include "src/core/latest_slot.h"
#include "src/camera/icamera.h"
#include "src/camera/sim/simulator_camera.h"
#include "src/camera/zwo/zwo_camera.h"
#include "src/camera/qhy/qhy_camera.h"
#include "src/camera/ascom/ascom_camera.h"
#include "src/camera/uvc/uvc_camera.h"
#include "src/imaging/calibration.h"
#include "src/imaging/stacker.h"
#include "src/imaging/stretch.h"
#include "src/imaging/io/avi_writer.h"
#include "src/imaging/io/mp4_writer.h"
#include "src/detect/onnx_detector.h"
#include "src/detect/detection_log.h"
#include "src/astro/site.h"
#include "src/astro/ephemeris.h"
#include "src/astro/criteria.h"
#include "src/astro/plate_solver.h"
#include "src/mount/imount.h"
#include "src/mount/ascom_mount.h"
#include "src/mount/simulator_mount.h"
#include "src/app/session.h"

namespace sabit::app {

struct PreviewData {
    int width{0};
    int height{0};
    int source_width{0};
    int source_height{0};
    double source_fps{0.0};
    std::string source_pixel_format;
    std::vector<uint8_t> rgb_pixels; // 8-bit RGB preview
    std::vector<uint32_t> histogram_256;
    std::vector<uint32_t> histogram_r;
    std::vector<uint32_t> histogram_g;
    std::vector<uint32_t> histogram_b;
    uint64_t seq{0};
    int64_t exposure_us{0};
    double gain{0.0};
    double sensor_temp_c{0.0};
    double actual_fps{0.0};
    int64_t timestamp_utc_ms{0};
    float stretch_black_pt{0.0f};
    float stretch_white_pt{1.0f};
    float stretch_gamma{1.0f};
    bool stretch_enabled{true};
    bool timestamp_frames{false};
    bool is_color_histogram{false};
    bool stretch_unlinked_active{false};
    std::array<float, 3> stretch_black_rgb{0.0f, 0.0f, 0.0f};
    std::array<float, 3> stretch_white_rgb{1.0f, 1.0f, 1.0f};
    std::array<float, 3> hist_peak_pct{0.0f, 0.0f, 0.0f};
    std::array<float, 3> hist_clip_pct{0.0f, 0.0f, 0.0f};
};

struct AiAutoCaptureConfig {
    bool enabled{false};
    std::string format{"png"};     // "png", "jpg", "fits", "tiff", "dual" (PNG + FITS)
    int cooldown_sec{3};           // Minimum seconds between captures (1..60)
    bool annotate_bbox{true};      // Draw 2-color BBox & Alt/Az badge on PNG/JPG
    float conf_bypass_delta{0.10f}; // Bypass cooldown if confidence jumps >= +10%
};

using AiAnnotatedImageWriter = std::function<bool(
    const std::string& filepath,
    const std::string& format,
    const std::vector<uint8_t>& rgb8,
    int width,
    int height,
    const std::vector<detect::Detection>& detections
)>;

struct SystemStatus {
    bool camera_connected{false};
    std::string camera_name;
    double actual_fps{0.0};
    uint64_t frames_captured{0};
    uint64_t frames_recorded{0};
    uint64_t frames_dropped{0};
    double disk_write_mb_s{0.0};
    uint64_t disk_free_bytes{0};
    bool disk_low_space_warning{false}; // < 2 GB
    bool is_recording{false};
    bool is_ai_active{false};
    std::string active_session_name;

    // Telescope Mount telemetry snapshot
    bool mount_connected{false};
    bool mount_valid_coords{false};
    bool mount_slewing{false};
    bool mount_tracking{false};
    bool mount_st4_only{false};
    double mount_alt_deg{0.0};
    double mount_az_deg{0.0};
    std::string mount_name;
};

class AppController {
public:
    AppController();
    ~AppController();

    // Sesi Pengamatan
    bool start_session(const std::string& location, const std::string& target, const std::string& observer = "Sabit Observer");
    void end_session();
    [[nodiscard]] bool is_session_active() const;
    [[nodiscard]] SessionInfo session_info() const;
    void log_session_event(const std::string& event);
    Session& session() { return session_; }
    [[nodiscard]] const Session& session() const { return session_; }

    // Kamera Hardware & Simulator
    std::vector<camera::CameraId> enumerate_cameras(bool force_rescan = false);
    core::Result<camera::CameraCaps> connect_camera(const camera::CameraId& id);
    void disconnect_camera();
    [[nodiscard]] std::optional<camera::CameraId> last_connected_camera() const;
    core::Result<camera::CameraSettings> apply_camera_settings(const camera::CameraSettings& settings);
    [[nodiscard]] camera::CameraCaps camera_caps() const;
    [[nodiscard]] camera::CameraStatus camera_status() const;

    // Pemrosesan & Kalibrasi
    void set_master_dark(imaging::MasterDark dark);
    void set_master_flat(imaging::MasterFlat flat);
    bool load_dark_file(const std::string& path);
    bool load_flat_file(const std::string& path);
    void enable_dark_subtraction(bool enable);
    void enable_flat_correction(bool enable);
    [[nodiscard]] bool has_master_dark() const;
    [[nodiscard]] bool has_master_flat() const;
    void clear_master_dark();
    void clear_master_flat();

    // Diagnostik & Ekspor
    bool export_diagnostic(const std::string& zip_dest_path, bool mask_coordinates = false);

    // Stacking
    void enable_stacking(bool enable);
    void enable_stack_alignment(bool enable);
    void set_stack_method(imaging::StackMethod method);
    void reset_stacker();

    // Stretch & Visual Peningkatan
    void set_stretch_enabled(bool enable);
    void set_auto_stretch(bool enable);
    void set_auto_stretch_mode(imaging::AutoStretchMode mode);
    void set_unlinked_rgb(bool enable);
    void set_manual_stretch(double black_point, double white_point);
    void set_manual_stretch_full(double black_point, double white_point, double gamma);
    void set_gamma(double gamma);
    void set_exp_gain_shift(double shift_ev);
    void set_fps_limit(double max_fps);
    void enable_clahe(bool enable);
    void set_clahe_clip_limit(float clip_limit);
    void enable_unsharp_mask(bool enable);
    void enable_invert(bool enable);
    [[nodiscard]] imaging::StretchConfig stretch_config() const;

    // Image Controls & Preprocessing (SharpCap-style)
    void set_timestamp_frames(bool enable);
    void set_banding_suppression(int level);
    void set_planet_stabilization(bool enable);
    void set_background_subtraction(int mode);
    void set_remove_satellite_trails(bool enable);
    void set_flip_mode(int mode);
    void set_mask_over_exposed(bool enable);
    void set_ca_reduction(bool enable);

    // AI Deteksi
    core::Result<void> init_ai(const std::string& model_path = "models/hilal/yolov8s/hilal_yolov8s_640.onnx", const std::string& manifest_path = "models/manifest.json");
    core::Result<detect::ModelProfile> set_active_ai_model(const std::string& model_id);
    [[nodiscard]] detect::ModelProfile active_ai_profile() const;
    [[nodiscard]] std::string ai_execution_provider() const { return detector_.active_execution_provider(); }
    void enable_ai(bool enable);
    [[nodiscard]] bool is_ai_enabled() const;
    [[nodiscard]] bool is_ai_ready() const { return detector_.is_initialized(); }
    void set_ai_conf_threshold(float conf);
    [[nodiscard]] float ai_conf_threshold() const;
    void set_ai_nms_threshold(float nms);
    [[nodiscard]] float ai_nms_threshold() const;
    std::vector<detect::Detection> get_latest_overlay(int64_t max_age_ms = 500) const;
    void set_ai_auto_capture_config(const AiAutoCaptureConfig& cfg);
    [[nodiscard]] AiAutoCaptureConfig ai_auto_capture_config() const;
    void set_ai_auto_capture_enabled(bool enable);
    [[nodiscard]] bool is_ai_auto_capture_enabled() const;
    [[nodiscard]] uint64_t ai_auto_capture_count() const { return ai_auto_captured_.load(); }
    void set_ai_annotated_image_writer(AiAnnotatedImageWriter writer);

    // Perekaman Berkas & Folder Tangkapan
    void set_captures_dir(const std::string& dir);
    [[nodiscard]] std::string captures_dir() const;
    void set_active_target(const std::string& target);
    [[nodiscard]] std::string active_target() const;
    bool start_recording(
        const std::string& format = "fits",
        int count = -1,
        const std::string& target_override = "",
        int max_duration_sec = 0
    ); // count == -1 = continuous, max_duration_sec == 0 = unlimited time
    void stop_recording();
    [[nodiscard]] bool is_recording() const;
    bool capture_single_snapshot(const std::string& format = "fits", const std::string& target_override = "");

    // Preview UI & Status
    [[nodiscard]] uint64_t preview_version() const { return preview_slot_.version(); }
    std::shared_ptr<const PreviewData> get_latest_preview_shared();
    std::optional<PreviewData> get_latest_preview();
    [[nodiscard]] std::optional<core::Frame> latest_raw_frame() const;
    SystemStatus get_system_status();

    // Astronomi & Falak
    void set_observer_site(const astro::Site& site);
    [[nodiscard]] astro::Site observer_site() const;
    void set_optics_config(const astro::OpticsConfig& optics);
    [[nodiscard]] astro::OpticsConfig optics_config() const;
    void set_plate_solve_reference(
        const astro::PlateSolveResult& sol,
        core::Clock::TimePoint solved_utc = core::Clock::now_utc()
    );
    void clear_plate_solve_reference();
    [[nodiscard]] std::optional<astro::PlateSolveResult> latest_plate_solve() const;
    void enrich_detections(const core::Frame& f, std::vector<detect::Detection>& dets) const;
    [[nodiscard]] std::string active_bbox_coord_source() const;
    [[nodiscard]] astro::MoonPhenomena calculate_ephemeris(const core::Clock::TimePoint& tp = core::Clock::now_utc()) const;
    [[nodiscard]] astro::EphemerisTimes calculate_ephemeris_times(int year, int month, int day) const;
    [[nodiscard]] astro::EphemerisTimes calculate_ephemeris_times(const core::Clock::TimePoint& tp = core::Clock::now_utc()) const;

    // Telescope Mount (ASCOM / Simulator)
    std::vector<mount::MountId> enumerate_mounts(bool force_rescan = false);
    core::Result<mount::MountCapabilities> connect_mount(const mount::MountId& id);
    void disconnect_mount();
    [[nodiscard]] bool is_mount_connected() const;
    [[nodiscard]] mount::MountCapabilities mount_capabilities() const;
    [[nodiscard]] mount::MountTelemetry mount_telemetry() const;
    [[nodiscard]] std::optional<mount::MountId> last_connected_mount() const;
    core::Result<void> slew_mount_to_alt_az(double alt_deg, double az_deg);
    core::Result<void> slew_mount_to_moon();
    core::Result<void> sync_mount_to_moon();
    core::Result<void> abort_mount_slew();
    core::Result<void> set_mount_tracking(bool enabled);
    core::Result<void> set_mount_park(bool park);
    static core::Result<void> open_mount_setup_dialog(const std::string& prog_id);

    // Event callbacks
    void set_status_message_callback(std::function<void(const std::string&)> cb) {
        std::lock_guard<std::mutex> lk(callback_mutex_);
        status_msg_callback_ = std::move(cb);
    }

private:
    void disconnect_camera_locked();
    void stop_recording_impl(bool wait_for_writer);
    void close_writers_on_writer_thread();
    [[nodiscard]] std::shared_ptr<camera::ICamera> camera_snapshot() const;
    void emit_status_message(const std::string& msg) const;
    void on_camera_frame(const core::Frame& frame);
    void processing_worker();
    void writer_worker();
    void ai_capture_worker();
    void handle_ai_detection(const core::Frame& f, const detect::DetectionResult& r);
    void append_capture_metadata_csv(
        const std::string& csv_path,
        const std::string& media_filepath,
        const std::string& format_name,
        const core::Frame& frame,
        const astro::Site& site,
        const astro::OpticsConfig& optics,
        const astro::MoonPhenomena& phen,
        const std::optional<detect::Detection>& best_det
    );
    void update_power_management(bool recording);
    void check_disk_space();

    // Sesi
    Session session_;
    mutable std::mutex paths_mutex_;
    std::string captures_dir_{"Captures"};
    std::string active_target_{"Hilal"};

    // Kamera
    std::mutex camera_lifecycle_mutex_;
    mutable std::mutex camera_mutex_;
    std::shared_ptr<camera::ICamera> camera_;
    camera::CameraCaps camera_caps_{};
    std::atomic<bool> camera_connected_{false};
    std::optional<camera::CameraId> last_connected_camera_;
    std::vector<camera::CameraId> cached_cameras_;
    mutable std::mutex enum_mutex_;
    std::atomic<double> max_fps_limit_{0.0};
    std::chrono::steady_clock::time_point last_frame_accept_time_{};

    // Threading & Pipeline Slots
    core::LatestSlot<std::shared_ptr<const PreviewData>> preview_slot_;
    core::RingBuffer<core::Frame> record_ring_buffer_{64, 512ULL * 1024ULL * 1024ULL}; // Bounded 64-frame / 512 MB drop-oldest buffer

    // Snapshot cache for non-destructive single-frame capture during active recording
    mutable std::mutex snapshot_mutex_;
    core::Frame last_raw_frame_;
    core::Frame last_proc_frame_;
    int last_proc_flip_mode_{0};
    std::shared_ptr<const PreviewData> last_preview_snap_;

    // Threads
    std::thread processing_thread_;
    std::thread writer_thread_;
    std::atomic<bool> pipeline_running_{false};
    std::condition_variable frame_cv_;
    std::mutex frame_mutex_;
    std::optional<core::Frame> next_process_frame_;

    // Kalibrasi
    imaging::CalibrationProcessor calibration_;

    // Stacker
    std::unique_ptr<imaging::LiveStacker> stacker_;
    std::atomic<bool> stacking_enabled_{false};

    // Stretch
    imaging::ImageStretcher stretcher_;
    mutable std::mutex stretcher_mutex_;

    // AI
    detect::OnnxDetector detector_;
    std::unique_ptr<detect::DetectionLogger> detection_logger_;
    mutable std::mutex det_log_mutex_;
    std::atomic<bool> ai_enabled_{false};
    mutable std::mutex overlay_mutex_;
    std::vector<detect::Detection> latest_enriched_overlay_;
    std::chrono::steady_clock::time_point latest_overlay_steady_{};

    // AI Auto-Capture async worker
    struct AiCaptureJob {
        core::Frame frame;
        std::vector<detect::Detection> detections;
        AiAutoCaptureConfig cfg;
    };
    std::thread ai_capture_thread_;
    mutable std::mutex ai_capture_mutex_;
    std::condition_variable ai_capture_cv_;
    std::deque<AiCaptureJob> ai_capture_queue_;
    AiAutoCaptureConfig ai_auto_capture_cfg_{};
    std::chrono::steady_clock::time_point last_ai_capture_steady_{};
    float last_ai_capture_conf_{0.0f};
    std::atomic<uint64_t> ai_auto_captured_{0};
    AiAnnotatedImageWriter ai_annotated_writer_;

    // Recording
    std::atomic<bool> is_recording_{false};
    mutable std::mutex record_mutex_;
    std::string record_format_{"fits"};
    std::chrono::steady_clock::time_point record_start_steady_{};
    int record_max_duration_sec_{0};
    std::atomic<uint64_t> record_session_gen_{0};
    std::atomic<int> target_record_count_{-1};
    std::atomic<uint64_t> frames_recorded_{0};
    std::atomic<double> disk_write_mb_s_{0.0};
    std::chrono::steady_clock::time_point last_manifest_write_time_{};
    std::unique_ptr<imaging::io::AviWriter> avi_writer_;
    std::unique_ptr<imaging::io::Mp4Writer> mp4_writer_;
    std::mutex writer_close_mutex_;
    std::condition_variable writer_close_cv_;
    bool writer_close_requested_{false};
    std::mutex capture_meta_mutex_;
    std::ofstream capture_meta_stream_;
    std::string capture_meta_path_;
    uint32_t capture_meta_unflushed_{0};

    // Astronomi & Kalibrasi Optik
    mutable std::mutex astro_mutex_;
    astro::Site site_{"Semarang", -6.9932, 110.4203, 25.0, 7.0, true};
    astro::OpticsConfig optics_config_{};
    std::optional<astro::PlateSolveResult> plate_solve_ref_;
    core::Clock::TimePoint plate_solve_time_utc_{};

    // Telescope Mount
    mutable std::mutex mount_mutex_;
    mutable std::mutex mount_enum_mutex_;
    std::shared_ptr<mount::IMount> mount_;
    std::optional<mount::MountId> last_connected_mount_;
    std::vector<mount::MountId> cached_mounts_;

    // Status & Metrics
    std::atomic<uint64_t> frames_captured_{0};
    std::atomic<uint64_t> frames_dropped_{0};
    std::atomic<uint64_t> disk_free_bytes_{0};
    std::atomic<bool> disk_low_space_warning_{false};
    std::atomic<double> measured_fps_{0.0};
    std::chrono::steady_clock::time_point last_fps_time_{};
    uint64_t fps_counter_{0};
    mutable std::mutex fps_mutex_;

    mutable std::mutex callback_mutex_;
    std::function<void(const std::string&)> status_msg_callback_;
};

} // namespace sabit::app

#endif // SABIT_APP_APP_CONTROLLER_H
