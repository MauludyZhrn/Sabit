#include "src/app/app_controller.h"
#include "src/core/logger.h"
#include "src/imaging/io/fits_writer.h"
#include "src/imaging/io/image_writer.h"
#include "src/imaging/debayer.h"

#include <windows.h>
#if defined(_WIN32)
#include <setupapi.h>
#endif
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace sabit::app {

AppController::AppController() {
    imaging::StackerConfig stack_cfg;
    stack_cfg.method = imaging::StackMethod::Mean;
    stack_cfg.stack_ram_mb = 2048; // 2048 MB RAM limit
    stacker_ = std::make_unique<imaging::LiveStacker>(stack_cfg);

    pipeline_running_.store(true);
    processing_thread_ = std::thread(&AppController::processing_worker, this);
    writer_thread_ = std::thread(&AppController::writer_worker, this);

    check_disk_space();
}

AppController::~AppController() {
    stop_recording();
    end_session();

    pipeline_running_.store(false);
    frame_cv_.notify_all();
    record_ring_buffer_.shutdown();

    if (processing_thread_.joinable()) processing_thread_.join();
    if (writer_thread_.joinable()) writer_thread_.join();

    disconnect_camera();
    disconnect_mount();
    update_power_management(false);
}

void AppController::update_power_management(bool recording) {
#if defined(_WIN32)
    if (recording) {
        // Prevent Windows from sleeping, turning off display, or idling during observations (FR-32)
        SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
    } else {
        SetThreadExecutionState(ES_CONTINUOUS);
    }
#endif
}

void AppController::check_disk_space() {
    try {
        std::filesystem::space_info si = std::filesystem::space(captures_dir_);
        disk_free_bytes_.store(si.available);
        bool low = (si.available < 2ULL * 1024ULL * 1024ULL * 1024ULL); // < 2 GB (FR-18)
        disk_low_space_warning_.store(low);

        if (low && is_recording_.load()) {
            if (si.available < 500ULL * 1024ULL * 1024ULL) { // < 500 MB Emergency stop
                SABIT_LOG_ERROR("Disk free space critical (< 500 MB). Stopping recording immediately!");
                stop_recording();
                if (status_msg_callback_) {
                    status_msg_callback_("Recording stopped: Disk full (< 500 MB)!");
                }
            }
        }
    } catch (...) {}
}

bool AppController::start_session(const std::string& location, const std::string& target, const std::string& observer) {
    bool ok = session_.start(captures_dir_, location, target, camera_caps_, observer);
    if (ok) {
        auto mt = mount_telemetry();
        if (mt.connected) {
            auto last_m = last_connected_mount();
            session_.set_mount_info(last_m ? last_m->driver : "ascom", mt.mount_name, mt.driver_id);
        }
        std::lock_guard<std::mutex> lk(det_log_mutex_);
        std::string csv_path = session_.get_detections_csv_filepath();
        detection_logger_ = std::make_unique<detect::DetectionLogger>(csv_path);
    }
    return ok;
}

void AppController::end_session() {
    if (is_recording_.load()) {
        stop_recording();
    }
    session_.finish();
    {
        std::lock_guard<std::mutex> lk(det_log_mutex_);
        if (detection_logger_) {
            detection_logger_->flush();
            detection_logger_->close();
            detection_logger_.reset();
        }
    }
}

bool AppController::is_session_active() const {
    return session_.is_active();
}

SessionInfo AppController::session_info() const {
    return session_.info();
}

void AppController::log_session_event(const std::string& event) {
    if (session_.is_active()) {
        session_.log_event(event);
    }
}

std::vector<camera::CameraId> AppController::enumerate_cameras(bool force_rescan) {
    std::lock_guard<std::mutex> lk(enum_mutex_);
    if (!force_rescan && !cached_cameras_.empty()) {
        return cached_cameras_;
    }

    std::vector<camera::CameraId> list;

    // 1. UVC / DirectShow Driver Cameras (Webcam & Capture Cards)
    auto uvc_list = camera::UvcCamera::enumerate_cameras();
    list.insert(list.end(), uvc_list.begin(), uvc_list.end());

    // 2. ZWO ASI Native SDK Cameras
    auto zwo_list = camera::ZwoCamera::enumerate_cameras();
    if (zwo_list.empty()) {
        list.push_back(camera::CameraId{.driver = "zwo", .id = "auto", .name = "Connect ZWO ASI (Native SDK)"});
    } else {
        list.insert(list.end(), zwo_list.begin(), zwo_list.end());
    }

    // 3. QHYCCD Native SDK Cameras (avoid re-scanning USB endpoints while a QHY camera is actively streaming)
    if (camera_connected_.load() && camera_caps_.driver == "qhy") {
        list.push_back(camera::CameraId{
            .driver = "qhy",
            .id = camera_caps_.serial.empty() ? "auto" : camera_caps_.serial,
            .name = camera_caps_.model.empty() ? "Connect QHYCCD (Native SDK)" : camera_caps_.model
        });
    } else {
        auto qhy_list = camera::QhyCamera::enumerate_cameras();
        if (qhy_list.empty()) {
            list.push_back(camera::CameraId{.driver = "qhy", .id = "auto", .name = "Connect QHYCCD (Native SDK)"});
        } else {
            list.insert(list.end(), qhy_list.begin(), qhy_list.end());
        }
    }

    // 4. ASCOM Camera COM Drivers & Currently Connected USB Astronomy / DSLR Devices
    std::vector<camera::CameraId> present_usb_dslrs;
#if defined(_WIN32)
    // Enumerate ONLY currently attached (present) USB devices via SetupAPI so offline/historical
    // cameras no longer clutter the Cameras menu.
    // Vendor IDs: ZWO (03C3), QHYCCD (1618), Canon (04A9), Nikon (04B0).
    // Intentionally excludes Sony (054C) to avoid matching PlayStation DualShock controllers.
    HDEVINFO dev_info = SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (dev_info != INVALID_HANDLE_VALUE) {
        SP_DEVINFO_DATA dev_data{};
        dev_data.cbSize = sizeof(SP_DEVINFO_DATA);
        for (DWORD idx = 0; SetupDiEnumDeviceInfo(dev_info, idx, &dev_data); ++idx) {
            wchar_t hwid_buf[1024] = {0};
            DWORD reg_type = 0;
            DWORD bytes_needed = 0;
            if (!SetupDiGetDeviceRegistryPropertyW(
                    dev_info, &dev_data, SPDRP_HARDWAREID, &reg_type,
                    reinterpret_cast<PBYTE>(hwid_buf), sizeof(hwid_buf) - sizeof(wchar_t), &bytes_needed)) {
                continue;
            }
            size_t wchar_count = bytes_needed / sizeof(wchar_t);
            std::wstring hwid_upper;
            hwid_upper.reserve(wchar_count);
            for (size_t i = 0; i < wchar_count; ++i) {
                wchar_t c = hwid_buf[i];
                hwid_upper.push_back(c == L'\0' ? L' ' : static_cast<wchar_t>(towupper(c)));
            }

            std::string mapped_driver;
            if (hwid_upper.find(L"VID_03C3") != std::wstring::npos) {
                mapped_driver = "zwo";
            } else if (hwid_upper.find(L"VID_1618") != std::wstring::npos) {
                mapped_driver = "qhy";
            } else if (hwid_upper.find(L"VID_04A9") != std::wstring::npos ||
                       hwid_upper.find(L"VID_04B0") != std::wstring::npos) {
                mapped_driver = "ascom_dslr_usb";
            }
            if (mapped_driver.empty()) continue;

            wchar_t fname[512] = {0};
            DWORD fname_bytes = 0;
            bool ok = SetupDiGetDeviceRegistryPropertyW(
                dev_info, &dev_data, SPDRP_FRIENDLYNAME, &reg_type,
                reinterpret_cast<PBYTE>(fname), sizeof(fname) - sizeof(wchar_t), &fname_bytes) && fname[0] != L'\0';
            if (!ok) {
                fname[0] = L'\0';
                ok = SetupDiGetDeviceRegistryPropertyW(
                    dev_info, &dev_data, SPDRP_DEVICEDESC, &reg_type,
                    reinterpret_cast<PBYTE>(fname), sizeof(fname) - sizeof(wchar_t), &fname_bytes) && fname[0] != L'\0';
            }
            if (!ok) continue;

            int len = WideCharToMultiByte(CP_UTF8, 0, fname, -1, nullptr, 0, nullptr, nullptr);
            std::string name_utf8;
            if (len > 1) {
                name_utf8.resize(len - 1);
                WideCharToMultiByte(CP_UTF8, 0, fname, -1, name_utf8.data(), len, nullptr, nullptr);
            }
            auto semi = name_utf8.find_last_of(';');
            if (semi != std::string::npos && semi + 1 < name_utf8.size()) {
                name_utf8 = name_utf8.substr(semi + 1);
            }
            if (name_utf8.empty()) continue;

            std::string lower_name = name_utf8;
            std::transform(lower_name.begin(), lower_name.end(), lower_name.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (lower_name.find("composite") != std::string::npos ||
                lower_name.find("hub") != std::string::npos ||
                lower_name.find("printer") != std::string::npos ||
                lower_name.find("scanner") != std::string::npos) {
                continue;
            }

            std::string display_name = (mapped_driver == "zwo" || mapped_driver == "qhy")
                ? name_utf8
                : (name_utf8 + " (USB / DSLR)");

            auto is_duplicate = [&](const std::vector<camera::CameraId>& vec) {
                for (const auto& existing : vec) {
                    if (existing.name == display_name || existing.name == name_utf8) return true;
                }
                return false;
            };

            if (mapped_driver == "zwo") {
                if (!is_duplicate(list)) {
                    list.push_back(camera::CameraId{.driver = "zwo", .id = "auto", .name = display_name});
                }
            } else if (mapped_driver == "qhy") {
                if (!is_duplicate(list)) {
                    list.push_back(camera::CameraId{.driver = "qhy", .id = "auto", .name = display_name});
                }
            } else {
                if (!is_duplicate(present_usb_dslrs)) {
                    present_usb_dslrs.push_back(camera::CameraId{
                        .driver = "ascom",
                        .id = "ASCOM.DSLR.Camera",
                        .name = display_name
                    });
                }
            }
        }
        SetupDiDestroyDeviceInfoList(dev_info);
    }
#endif

    // Place actively connected USB DSLR cameras ahead of generic ASCOM drivers
    list.insert(list.end(), present_usb_dslrs.begin(), present_usb_dslrs.end());
    auto ascom_list = camera::AscomCamera::enumerate_cameras(true);
    list.insert(list.end(), ascom_list.begin(), ascom_list.end());

    // 5. Simulator & Test Cameras (SharpCap-compatible Test Cameras + Hilal Simulator)
    list.push_back(camera::CameraId{.driver = "sim", .id = "starfield", .name = "Test Camera 1 (Deep Sky)"});
    list.push_back(camera::CameraId{.driver = "sim", .id = "gradient", .name = "Test Camera 2 (High Speed)"});
    list.push_back(camera::CameraId{.driver = "sim", .id = "hilal", .name = "Simulator: Hilal Dusk (Mono)"});
    list.push_back(camera::CameraId{.driver = "sim", .id = "hilal_color", .name = "Simulator: Hilal Dusk (Color / Bayer RGGB)"});

    cached_cameras_ = list;
    return cached_cameras_;
}

core::Result<camera::CameraCaps> AppController::connect_camera(const camera::CameraId& id) {
    disconnect_camera();
    last_connected_camera_ = id;

    if (id.driver == "sim") {
        camera::SimulatorMode mode = camera::SimulatorMode::Hilal;
        bool is_color = false;
        if (id.id == "gradient") mode = camera::SimulatorMode::Gradient;
        else if (id.id == "starfield") mode = camera::SimulatorMode::StarField;
        else if (id.id == "hilal_color") {
            mode = camera::SimulatorMode::Hilal;
            is_color = true;
        }
        camera_ = std::make_unique<camera::SimulatorCamera>(mode, 1280, 720, is_color);
    } else if (id.driver == "zwo") {
        auto zwo = std::make_unique<camera::ZwoCamera>();
        zwo->set_disconnected_callback([this]() {
            SABIT_LOG_WARN("ZWO Camera disconnected unexpectedly!");
            camera_connected_.store(false);
            session_.log_event("WARNING: ZWO Camera hardware disconnected!");
            if (status_msg_callback_) status_msg_callback_("ZWO Camera disconnected!");
        });
        camera_ = std::move(zwo);
    } else if (id.driver == "qhy") {
        auto qhy = std::make_unique<camera::QhyCamera>();
        qhy->set_disconnected_callback([this]() {
            SABIT_LOG_WARN("QHYCCD Camera disconnected unexpectedly!");
            camera_connected_.store(false);
            session_.log_event("WARNING: QHYCCD Camera hardware disconnected!");
            if (status_msg_callback_) status_msg_callback_("QHYCCD Camera disconnected!");
        });
        camera_ = std::move(qhy);
    } else if (id.driver == "ascom") {
        auto ascom = std::make_unique<camera::AscomCamera>();
        ascom->set_disconnected_callback([this]() {
            SABIT_LOG_WARN("ASCOM Camera disconnected unexpectedly!");
            camera_connected_.store(false);
            session_.log_event("WARNING: ASCOM Camera disconnected!");
            if (status_msg_callback_) status_msg_callback_("ASCOM Camera disconnected!");
        });
        camera_ = std::move(ascom);
    } else if (id.driver == "uvc") {
        auto uvc = std::make_unique<camera::UvcCamera>();
        uvc->set_disconnected_callback([this]() {
            SABIT_LOG_WARN("UVC Camera disconnected unexpectedly!");
            camera_connected_.store(false);
            session_.log_event("WARNING: UVC Camera disconnected!");
            if (status_msg_callback_) status_msg_callback_("UVC Camera disconnected!");
        });
        camera_ = std::move(uvc);
    } else {
        return core::Result<camera::CameraCaps>::err(core::Error(core::ErrorCode::Unsupported, "Unknown camera driver: " + id.driver));
    }

    auto res = camera_->open(id);
    if (!res.is_ok()) {
        camera_.reset();
        return res;
    }

    camera_caps_ = res.value();
    camera_connected_.store(true);

    auto start_res = camera_->start([this](const core::Frame& frame) {
        on_camera_frame(frame);
    });

    if (!start_res.is_ok()) {
        camera_->close();
        camera_.reset();
        camera_connected_.store(false);
        return core::Result<camera::CameraCaps>::err(start_res.error());
    }

    SABIT_LOG_INFO("Camera connected: ", camera_caps_.model, " (", camera_caps_.driver, ")");
    return core::Result<camera::CameraCaps>::ok(camera_caps_);
}

void AppController::disconnect_camera() {
    if (camera_) {
        camera_->stop();
        camera_->close();
        camera_.reset();
    }
    camera_connected_.store(false);
    camera_caps_ = {};
    measured_fps_.store(0.0);
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        next_process_frame_.reset();
    }
    preview_slot_.clear();
}

std::optional<camera::CameraId> AppController::last_connected_camera() const {
    return last_connected_camera_;
}

core::Result<camera::CameraSettings> AppController::apply_camera_settings(const camera::CameraSettings& settings) {
    if (!camera_) {
        return core::Result<camera::CameraSettings>::err(core::Error(core::ErrorCode::InvalidState, "No camera connected"));
    }
    auto res = camera_->apply(settings);
    if (res.is_ok()) {
        camera_caps_ = camera_->caps();
    }
    return res;
}

camera::CameraCaps AppController::camera_caps() const {
    if (camera_) {
        return camera_->caps();
    }
    return camera_caps_;
}

camera::CameraStatus AppController::camera_status() const {
    if (camera_) {
        return camera_->status();
    }
    return camera::CameraStatus{};
}

void AppController::set_master_dark(imaging::MasterDark dark) {
    calibration_.set_master_dark(std::move(dark));
    session_.log_event("Master Dark loaded.");
}

void AppController::set_master_flat(imaging::MasterFlat flat) {
    calibration_.set_master_flat(std::move(flat));
    session_.log_event("Master Flat loaded.");
}

bool AppController::load_dark_file(const std::string& path) {
    auto res = imaging::io::FitsWriter::read_fits_16bit(path);
    if (!res.is_ok()) {
        res = imaging::io::ImageWriter::read_tiff_16bit(path);
    }
    if (!res.is_ok()) return false;
    auto dark_res = imaging::CalibrationProcessor::create_master_dark({res.value()});
    if (!dark_res.is_ok()) return false;
    set_master_dark(std::move(dark_res.value()));
    enable_dark_subtraction(true);
    return true;
}

bool AppController::load_flat_file(const std::string& path) {
    auto res = imaging::io::FitsWriter::read_fits_16bit(path);
    if (!res.is_ok()) {
        res = imaging::io::ImageWriter::read_tiff_16bit(path);
    }
    if (!res.is_ok()) return false;
    const imaging::MasterDark* dark_ptr = calibration_.master_dark().is_valid() ? &calibration_.master_dark() : nullptr;
    auto flat_res = imaging::CalibrationProcessor::create_master_flat({res.value()}, dark_ptr);
    if (!flat_res.is_ok()) return false;
    set_master_flat(std::move(flat_res.value()));
    enable_flat_correction(true);
    return true;
}

void AppController::enable_dark_subtraction(bool enable) {
    calibration_.enable_dark(enable);
}

void AppController::enable_flat_correction(bool enable) {
    calibration_.enable_flat(enable);
}

bool AppController::has_master_dark() const {
    return calibration_.master_dark().is_valid();
}

bool AppController::has_master_flat() const {
    return calibration_.master_flat().is_valid();
}

void AppController::clear_master_dark() {
    calibration_.clear_dark();
    session_.log_event("Master Dark cleared.");
}

void AppController::clear_master_flat() {
    calibration_.clear_flat();
    session_.log_event("Master Flat cleared.");
}

bool AppController::export_diagnostic(const std::string& zip_dest_path, bool mask_coordinates) {
    return session_.export_diagnostic_zip(zip_dest_path, mask_coordinates);
}

void AppController::enable_stacking(bool enable) {
    stacking_enabled_.store(enable);
    if (enable && stacker_) {
        stacker_->reset();
    }
}

void AppController::enable_stack_alignment(bool enable) {
    if (stacker_) {
        auto cfg = stacker_->config();
        cfg.align_enabled = enable;
        stacker_->set_config(cfg);
    }
}

void AppController::set_stack_method(imaging::StackMethod method) {
    if (stacker_) {
        auto cfg = stacker_->config();
        cfg.method = method;
        stacker_->set_config(cfg);
    }
}

void AppController::reset_stacker() {
    if (stacker_) {
        stacker_->reset();
    }
}

void AppController::set_stretch_enabled(bool enable) {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    auto cfg = stretcher_.config();
    cfg.stretch_enabled = enable;
    stretcher_.set_config(cfg);
}

void AppController::set_auto_stretch(bool enable) {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    auto cfg = stretcher_.config();
    cfg.auto_stretch = enable;
    stretcher_.set_config(cfg);
}

void AppController::set_auto_stretch_mode(imaging::AutoStretchMode mode) {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    auto cfg = stretcher_.config();
    cfg.auto_stretch_mode = mode;
    stretcher_.set_config(cfg);
}

void AppController::set_unlinked_rgb(bool enable) {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    auto cfg = stretcher_.config();
    cfg.unlinked_rgb = enable;
    stretcher_.set_config(cfg);
}

void AppController::set_manual_stretch(double black_point, double white_point) {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    auto cfg = stretcher_.config();
    cfg.auto_stretch = false;
    // Normalize 0.0..1.0 UI coordinates into 16-bit ADU (0..65535) while remaining safe if caller passes ADU directly
    double bp_adu = (black_point <= 1.0 && white_point <= 1.0) ? (black_point * 65535.0) : black_point;
    double wp_adu = (black_point <= 1.0 && white_point <= 1.0) ? (white_point * 65535.0) : white_point;
    bp_adu = std::clamp(bp_adu, 0.0, 65470.0);
    wp_adu = std::clamp(wp_adu, bp_adu + 65.0, 65535.0);
    cfg.black_point = static_cast<float>(bp_adu);
    cfg.white_point = static_cast<float>(wp_adu);
    stretcher_.set_config(cfg);
}

void AppController::set_manual_stretch_full(double black_point, double white_point, double gamma) {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    auto cfg = stretcher_.config();
    cfg.auto_stretch = false;
    double bp_adu = (black_point <= 1.0 && white_point <= 1.0) ? (black_point * 65535.0) : black_point;
    double wp_adu = (black_point <= 1.0 && white_point <= 1.0) ? (white_point * 65535.0) : white_point;
    bp_adu = std::clamp(bp_adu, 0.0, 65470.0);
    wp_adu = std::clamp(wp_adu, bp_adu + 65.0, 65535.0);
    cfg.black_point = static_cast<float>(bp_adu);
    cfg.white_point = static_cast<float>(wp_adu);
    cfg.gamma = static_cast<float>(std::clamp(gamma, 0.10, 3.00));
    stretcher_.set_config(cfg);
}

void AppController::set_gamma(double gamma) {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    auto cfg = stretcher_.config();
    cfg.gamma = static_cast<float>(std::clamp(gamma, 0.10, 3.00));
    stretcher_.set_config(cfg);
}

void AppController::set_exp_gain_shift(double shift_ev) {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    auto cfg = stretcher_.config();
    cfg.exp_gain_shift = static_cast<float>(shift_ev);
    stretcher_.set_config(cfg);
}

void AppController::set_fps_limit(double max_fps) {
    max_fps_limit_.store(max_fps);
}

void AppController::enable_clahe(bool enable) {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    auto cfg = stretcher_.config();
    cfg.clahe_enabled = enable;
    stretcher_.set_config(cfg);
}

void AppController::set_clahe_clip_limit(float clip_limit) {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    auto cfg = stretcher_.config();
    cfg.clahe_clip_limit = std::clamp(clip_limit, 1.0f, 6.0f);
    stretcher_.set_config(cfg);
}

void AppController::enable_unsharp_mask(bool enable) {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    auto cfg = stretcher_.config();
    cfg.sharpen_enabled = enable;
    stretcher_.set_config(cfg);
}

void AppController::enable_invert(bool enable) {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    auto cfg = stretcher_.config();
    cfg.invert_enabled = enable;
    stretcher_.set_config(cfg);
}

imaging::StretchConfig AppController::stretch_config() const {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    return stretcher_.config();
}

void AppController::set_timestamp_frames(bool enable) {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    auto cfg = stretcher_.config();
    cfg.timestamp_frames = enable;
    stretcher_.set_config(cfg);
}

void AppController::set_banding_suppression(int level) {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    auto cfg = stretcher_.config();
    cfg.banding_suppression = level;
    stretcher_.set_config(cfg);
}

void AppController::set_planet_stabilization(bool enable) {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    auto cfg = stretcher_.config();
    cfg.planet_stabilization = enable;
    stretcher_.set_config(cfg);
}

void AppController::set_background_subtraction(int mode) {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    auto cfg = stretcher_.config();
    cfg.background_subtraction = mode;
    stretcher_.set_config(cfg);
}

void AppController::set_remove_satellite_trails(bool enable) {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    auto cfg = stretcher_.config();
    cfg.remove_satellite_trails = enable;
    stretcher_.set_config(cfg);
}

void AppController::set_flip_mode(int mode) {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    auto cfg = stretcher_.config();
    cfg.flip_mode = mode;
    stretcher_.set_config(cfg);
}

void AppController::set_mask_over_exposed(bool enable) {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    auto cfg = stretcher_.config();
    cfg.mask_over_exposed = enable;
    stretcher_.set_config(cfg);
}

void AppController::set_ca_reduction(bool enable) {
    std::lock_guard<std::mutex> lock(stretcher_mutex_);
    auto cfg = stretcher_.config();
    cfg.ca_reduction = enable;
    stretcher_.set_config(cfg);
}

core::Result<void> AppController::init_ai(const std::string& model_path, const std::string& manifest_path) {
    detect::OnnxDetectorConfig cfg;
    cfg.model_path = model_path;
    cfg.manifest_path = manifest_path;
    cfg.profiles_path = "models/hilal/model_profiles.json";
    cfg.conf_threshold = 0.30f;
    cfg.nms_threshold = 0.45f;
    cfg.num_threads = 2;
    cfg.max_fps = 3.0; // 3 FPS rate-limiter

    if (model_path.find("yolov8n") != std::string::npos) {
        if (auto p = detect::OnnxDetector::find_profile("yolov8n")) {
            cfg.model_id = p->id;
            cfg.conf_threshold = p->confidence_threshold;
            cfg.nms_threshold = p->nms_iou;
        }
    } else if (model_path.find("yolov8s") != std::string::npos) {
        if (auto p = detect::OnnxDetector::find_profile("yolov8s")) {
            cfg.model_id = p->id;
            cfg.conf_threshold = p->confidence_threshold;
            cfg.nms_threshold = p->nms_iou;
        }
    } else {
        cfg.model_id = "custom";
    }

    auto res = detector_.init(cfg);
    if (res.is_ok()) {
        detector_.set_detection_callback([this](const core::Frame& f, const detect::DetectionResult& r) {
            this->handle_ai_detection(f, r);
        });
        detector_.start_worker();
    }
    return res;
}

core::Result<detect::ModelProfile> AppController::set_active_ai_model(const std::string& model_id) {
    auto res = detector_.setActiveModel(model_id);
    if (res.is_ok() && session_.is_active()) {
        const auto& prof = res.value();
        session_.log_event(
            "AI Model switched to " + prof.display_name +
            " (Conf=" + std::to_string(prof.confidence_threshold) +
            ", NMS=" + std::to_string(prof.nms_iou) + ")");
    }
    return res;
}

detect::ModelProfile AppController::active_ai_profile() const {
    return detector_.active_profile();
}

void AppController::handle_ai_detection(const core::Frame& f, const detect::DetectionResult& r) {
    if (r.detections.empty()) {
        std::lock_guard<std::mutex> ov_lk(overlay_mutex_);
        latest_enriched_overlay_.clear();
        return;
    }

    // 1. Enrich detections with ephemeris and (when calibrated via PlateSolve) projected Alt/Az
    std::vector<detect::Detection> enriched = r.detections;
    enrich_detections(f, enriched);

    {
        std::lock_guard<std::mutex> ov_lk(overlay_mutex_);
        latest_enriched_overlay_ = enriched;
        latest_overlay_steady_ = std::chrono::steady_clock::now();
    }

    // 2. Log to active or standalone detection CSV logger
    uint64_t total_logged = 0;
    {
        std::lock_guard<std::mutex> lk(det_log_mutex_);
        if (!detection_logger_) {
            std::string csv_path = session_.is_active()
                ? session_.get_detections_csv_filepath()
                : (std::filesystem::path(captures_dir_) / "logs" / "detections.csv").string();
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::path(csv_path).parent_path(), ec);
            detection_logger_ = std::make_unique<detect::DetectionLogger>(csv_path);
        }
        if (detection_logger_) {
            detection_logger_->log_batch(f, enriched);
            total_logged = detection_logger_->logged_count();
        }
    }

    if (session_.is_active()) {
        session_.update_counts(
            frames_captured_.load(),
            frames_recorded_.load(),
            total_logged
        );
    }

    // 3. Format detailed log line and update session telemetry summary
    for (const auto& det : enriched) {
        if (session_.is_active()) {
            session_.record_detection_telemetry(det);
        }

        char buf[512];
        if (det.has_measured_coords) {
            std::snprintf(buf, sizeof(buf),
                "[AI Sensor] Frame #%llu | %s [%s] (conf: %.1f%%) | BBox: [x=%.1f, y=%.1f, w=%.1f, h=%.1f] | Meas Alt=%+.4f deg, Az=%.4f deg (Resid=%.2f', Elong=%.2f deg) | Exp=%.1fms, Gain=%.1fdB",
                static_cast<unsigned long long>(f.seq),
                det.label.c_str(),
                det.ai_model.empty() ? "unknown" : det.ai_model.c_str(),
                det.confidence * 100.0f,
                det.x, det.y, det.width, det.height,
                det.measured_alt_deg,
                det.measured_az_deg,
                det.ephem_residual_arcmin,
                det.elongation_deg,
                f.exposure_us / 1000.0,
                f.gain);
        } else if (det.has_ephemeris) {
            std::snprintf(buf, sizeof(buf),
                "[AI Sensor] Frame #%llu | %s [%s] (conf: %.1f%%) | BBox: [x=%.1f, y=%.1f, w=%.1f, h=%.1f] | Ephem Alt=%+.4f deg, Az=%.4f deg (Elong=%.2f deg) | Exp=%.1fms, Gain=%.1fdB",
                static_cast<unsigned long long>(f.seq),
                det.label.c_str(),
                det.ai_model.empty() ? "unknown" : det.ai_model.c_str(),
                det.confidence * 100.0f,
                det.x, det.y, det.width, det.height,
                det.ephem_moon_alt_deg,
                det.ephem_moon_az_deg,
                det.elongation_deg,
                f.exposure_us / 1000.0,
                f.gain);
        } else {
            std::snprintf(buf, sizeof(buf),
                "[AI Sensor] Frame #%llu | %s (conf: %.1f%%) | BBox: [x=%.1f, y=%.1f, w=%.1f, h=%.1f] | Exp=%.1fms, Gain=%.1fdB",
                static_cast<unsigned long long>(f.seq),
                det.label.c_str(),
                det.confidence * 100.0f,
                det.x, det.y, det.width, det.height,
                f.exposure_us / 1000.0,
                f.gain);
        }

        std::string log_line(buf);
        SABIT_LOG_INFO(log_line);
        if (session_.is_active()) {
            session_.log_event(log_line);
        }
    }
}

void AppController::enable_ai(bool enable) {
    ai_enabled_.store(enable);
    if (enable) {
        if (!session_.is_active()) {
            auto site_snap = observer_site();
            start_session(site_snap.name, active_target_, "Sabit Observer");
        }
        session_.log_event("AI Sensor activated: continuous bounding box logging active.");
        SABIT_LOG_INFO("AI Sensor activated: continuous bounding box logging active.");
    } else {
        {
            std::lock_guard<std::mutex> ov_lk(overlay_mutex_);
            latest_enriched_overlay_.clear();
        }
        session_.log_event("AI Sensor deactivated.");
        SABIT_LOG_INFO("AI Sensor deactivated.");
    }
}

bool AppController::is_ai_enabled() const {
    return ai_enabled_.load();
}

void AppController::set_ai_conf_threshold(float conf) {
    detector_.setConfidenceThreshold(conf);
}

float AppController::ai_conf_threshold() const {
    return detector_.conf_threshold();
}

void AppController::set_ai_nms_threshold(float nms) {
    detector_.setNmsThreshold(nms);
}

float AppController::ai_nms_threshold() const {
    return detector_.nms_threshold();
}

std::vector<detect::Detection> AppController::get_latest_overlay(int64_t max_age_ms) const {
    if (!ai_enabled_.load()) return {};
    {
        std::lock_guard<std::mutex> ov_lk(overlay_mutex_);
        if (!latest_enriched_overlay_.empty()) {
            auto age_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - latest_overlay_steady_
            ).count();
            if (age_ms <= max_age_ms) {
                return latest_enriched_overlay_;
            }
        }
    }
    return {};
}

void AppController::set_captures_dir(const std::string& dir) {
    if (!dir.empty()) {
        captures_dir_ = dir;
    }
}

std::string AppController::captures_dir() const {
    return captures_dir_;
}

void AppController::set_active_target(const std::string& target) {
    active_target_ = target.empty() ? "Hilal" : target;
}

std::string AppController::active_target() const {
    return active_target_.empty() ? "Hilal" : active_target_;
}

bool AppController::start_recording(const std::string& format, int count, const std::string& target_override) {
    std::string target = target_override.empty() ? active_target() : target_override;
    if (target.empty()) target = "Hilal";

    // Auto-switch / restart session if session is inactive or if target changed
    if (!session_.is_active() || session_.info().target != target) {
        if (session_.is_active()) {
            end_session();
        }
        start_session(observer_site().name, target, "Sabit Observer");
    }

    // Drain any stale queued frames before starting a new recording/snapshot
    while (record_ring_buffer_.pop(std::chrono::milliseconds(0)).has_value()) {}

    record_format_ = format;
    target_record_count_.store(count);
    frames_recorded_.store(0);
    is_recording_.store(true);
    update_power_management(true);

    last_manifest_write_time_ = std::chrono::steady_clock::now();
    std::string cap_type = (count == 1) ? "Snapshot" : ((format == "mp4" || format == "avi") ? "Video" : "Sequence");
    session_.begin_capture_event(cap_type, count, format);
    session_.log_event("Recording started: target=" + target + ", format=" + format + ", target_count=" + std::to_string(count));

    return true;
}

void AppController::stop_recording() {
    if (is_recording_.exchange(false)) {
        update_power_management(false);
        {
            std::lock_guard<std::mutex> lk(avi_mutex_);
            if (avi_writer_ && avi_writer_->is_open()) {
                avi_writer_->close();
                avi_writer_.reset();
            }
            if (mp4_writer_ && mp4_writer_->is_open()) {
                mp4_writer_->close();
                mp4_writer_.reset();
            }
        }
        session_.end_capture_event();
        session_.log_event("Recording stopped. Total frames: " + std::to_string(frames_recorded_.load()));
        session_.write_manifest();
    }
}

bool AppController::is_recording() const {
    return is_recording_.load();
}

void AppController::on_camera_frame(const core::Frame& frame) {
    if (!camera_connected_.load() || !frame.is_valid()) return;

    const double fps_lim = max_fps_limit_.load();
    if (fps_lim > 0.1) {
        auto now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(fps_mutex_);
        if (last_frame_accept_time_.time_since_epoch().count() != 0) {
            double min_interval_ms = 1000.0 / fps_lim;
            double elapsed_ms = std::chrono::duration<double, std::milli>(now - last_frame_accept_time_).count();
            if (elapsed_ms < min_interval_ms * 0.92) {
                return;
            }
        }
        last_frame_accept_time_ = now;
    }

    ++frames_captured_;

    {
        std::lock_guard<std::mutex> lock(fps_mutex_);
        ++fps_counter_;
        auto now = std::chrono::steady_clock::now();
        if (last_fps_time_.time_since_epoch().count() == 0) {
            last_fps_time_ = now;
        } else {
            auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_fps_time_).count();
            if (elapsed_ms >= 500) {
                measured_fps_.store((static_cast<double>(fps_counter_) * 1000.0) / elapsed_ms);
                fps_counter_ = 0;
                last_fps_time_ = now;
            }
        }
    }

    // Put into incoming slot for processing thread
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        next_process_frame_ = frame;
    }
    frame_cv_.notify_one();
}

void AppController::processing_worker() {
    while (pipeline_running_.load()) {
        core::Frame frame;
        {
            std::unique_lock<std::mutex> lock(frame_mutex_);
            frame_cv_.wait(lock, [this]() {
                return !pipeline_running_.load() || next_process_frame_.has_value();
            });

            if (!pipeline_running_.load()) break;

            if (next_process_frame_.has_value()) {
                frame = std::move(*next_process_frame_);
                next_process_frame_.reset();
            }
        }

        if (!frame.is_valid()) continue;

        // 1. Submit to AI Thread if AI active (independent copy, non-destructive)
        if (ai_enabled_.load() && detector_.is_initialized()) {
            detector_.submit_frame(frame);
        }

        // 3. Calibration pipeline (for preview and stacking)
        // Make an independent working frame for preview processing so raw frame is preserved
        core::Frame proc_frame = core::Frame::create_allocated(frame.width, frame.height, frame.channels, frame.bit_depth);
        proc_frame.seq = frame.seq;
        proc_frame.exposure_us = frame.exposure_us;
        proc_frame.gain = frame.gain;
        proc_frame.sensor_temp_c = frame.sensor_temp_c;
        proc_frame.timestamp_utc = frame.timestamp_utc;
        proc_frame.bayer = frame.bayer;
        proc_frame.binning = frame.binning;
        proc_frame.source_width = frame.effective_source_width();
        proc_frame.source_height = frame.effective_source_height();
        proc_frame.source_fps = frame.source_fps;
        std::memcpy(proc_frame.pixels.get(), frame.pixels.get(), frame.byte_size());

        calibration_.apply(proc_frame);

        // 3b. Demosaic one-shot-colour (Bayer) sensors so colour CCD/CMOS cameras
        // are previewed, stacked and recorded as RGB instead of a grey mosaic.
        if (imaging::needs_debayer(proc_frame)) {
            proc_frame = imaging::debayer_bilinear(proc_frame);
        }

        // 4. Stacking pipeline
        if (stacking_enabled_.load() && stacker_) {
            proc_frame = stacker_->process_frame(proc_frame);
        }

        // 5. Stretch to 8-bit preview using ImageStretcher
        PreviewData preview{};
        preview.width = proc_frame.width;
        preview.height = proc_frame.height;
        preview.source_width = proc_frame.effective_source_width();
        preview.source_height = proc_frame.effective_source_height();
        preview.source_fps = proc_frame.source_fps;
        preview.seq = frame.seq;
        preview.exposure_us = frame.exposure_us;
        preview.gain = frame.gain;
        preview.sensor_temp_c = frame.sensor_temp_c;
        preview.actual_fps = measured_fps_.load();
        preview.timestamp_utc_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            frame.timestamp_utc.time_since_epoch()).count();

        imaging::Histogram hist{};
        {
            std::lock_guard<std::mutex> lock(stretcher_mutex_);
            // Keep proc_frame strictly linear & non-destructive for scientific 16-bit FITS/TIFF recording!
            // Preview stretch, auto-STF, gamma, CLAHE, sharpen, and invert apply ONLY to stretched8.
            auto stretched8 = stretcher_.convert_to_preview_8bit(proc_frame, &hist, nullptr);
            const auto scfg = stretcher_.config();
            preview.stretch_black_pt = stretcher_.effective_black_norm();
            preview.stretch_white_pt = stretcher_.effective_white_norm();
            preview.stretch_gamma = stretcher_.effective_gamma();
            preview.stretch_enabled = scfg.stretch_enabled;
            preview.timestamp_frames = scfg.timestamp_frames;

            if (is_recording_.load()) {
                if (record_format_ == "png" || record_format_ == "jpg" || record_format_ == "jpeg" ||
                    record_format_ == "avi" || record_format_ == "mp4") {
                    core::Frame vis_frame = core::Frame::create_allocated(
                        proc_frame.width, proc_frame.height, proc_frame.channels, 16);
                    vis_frame.seq = proc_frame.seq;
                    vis_frame.exposure_us = proc_frame.exposure_us;
                    vis_frame.gain = proc_frame.gain;
                    vis_frame.sensor_temp_c = proc_frame.sensor_temp_c;
                    vis_frame.binning = proc_frame.binning;
                    vis_frame.timestamp_utc = proc_frame.timestamp_utc;
                    vis_frame.source_width = proc_frame.effective_source_width();
                    vis_frame.source_height = proc_frame.effective_source_height();
                    vis_frame.source_fps = proc_frame.source_fps;
                    uint16_t* vdst = vis_frame.pixels.get();
                    const size_t n = std::min(vis_frame.pixel_count(), stretched8.size());
                    for (size_t i = 0; i < n; ++i) {
                        uint16_t v = stretched8[i];
                        vdst[i] = static_cast<uint16_t>((v << 8) | v);
                    }
                    record_ring_buffer_.push(vis_frame);
                } else {
                    // Scientific 16-bit FITS / TIFF: linear calibrated/stacked data, only geometric flip applied
                    if (scfg.flip_mode > 0) {
                        core::Frame sci_frame = core::Frame::create_allocated(
                            proc_frame.width, proc_frame.height, proc_frame.channels, proc_frame.bit_depth);
                        sci_frame.seq = proc_frame.seq;
                        sci_frame.exposure_us = proc_frame.exposure_us;
                        sci_frame.gain = proc_frame.gain;
                        sci_frame.sensor_temp_c = proc_frame.sensor_temp_c;
                        sci_frame.binning = proc_frame.binning;
                        sci_frame.bayer = proc_frame.bayer;
                        sci_frame.timestamp_utc = proc_frame.timestamp_utc;
                        sci_frame.source_width = proc_frame.effective_source_width();
                        sci_frame.source_height = proc_frame.effective_source_height();
                        sci_frame.source_fps = proc_frame.source_fps;
                        std::memcpy(sci_frame.pixels.get(), proc_frame.pixels.get(), proc_frame.byte_size());
                        imaging::ImageStretcher::apply_flip_16bit(sci_frame, scfg.flip_mode);
                        record_ring_buffer_.push(std::move(sci_frame));
                    } else {
                        record_ring_buffer_.push(proc_frame);
                    }
                }
            }

            if (proc_frame.channels >= 3) {
                // Already 3-channel RGB — move directly without 3x grayscale replication!
                preview.rgb_pixels = std::move(stretched8);
            } else {
                // Replicate 8-bit grayscale to 3-channel RGB for display (with Mono Mask Over-Exposed support)
                preview.rgb_pixels.resize(stretched8.size() * 3);
                const int pw = proc_frame.width;
                const int ph = proc_frame.height;
                const uint16_t* raw16 = proc_frame.pixels.get();
                const bool flip_h = (scfg.flip_mode == 1 || scfg.flip_mode == 3);
                const bool flip_v = (scfg.flip_mode == 2 || scfg.flip_mode == 3);
                const bool mask_mono = scfg.mask_over_exposed && raw16 != nullptr &&
                                       stretched8.size() == static_cast<size_t>(pw) * static_cast<size_t>(ph);

                for (size_t i = 0; i < stretched8.size(); ++i) {
                    if (mask_mono) {
                        const int y = static_cast<int>(i / pw);
                        const int x = static_cast<int>(i % pw);
                        const int sy = flip_v ? (ph - 1 - y) : y;
                        const int sx = flip_h ? (pw - 1 - x) : x;
                        if (raw16[static_cast<size_t>(sy) * pw + sx] >= 64800) {
                            preview.rgb_pixels[i * 3 + 0] = 255;
                            preview.rgb_pixels[i * 3 + 1] = 0;
                            preview.rgb_pixels[i * 3 + 2] = 220;
                            continue;
                        }
                    }
                    uint8_t val = stretched8[i];
                    preview.rgb_pixels[i * 3 + 0] = val;
                    preview.rgb_pixels[i * 3 + 1] = val;
                    preview.rgb_pixels[i * 3 + 2] = val;
                }
            }
        }

        preview.histogram_256.assign(hist.bins256.begin(), hist.bins256.end());
        preview.histogram_r.assign(hist.bins256_r.begin(), hist.bins256_r.end());
        preview.histogram_g.assign(hist.bins256_g.begin(), hist.bins256_g.end());
        preview.histogram_b.assign(hist.bins256_b.begin(), hist.bins256_b.end());

        if (camera_) {
            auto cam_st = camera_->status();
            if (cam_st.actual_fps > 0.1) {
                preview.actual_fps = cam_st.actual_fps;
            }
            if (preview.source_fps <= 0.1 && cam_st.source_fps > 0.1) {
                preview.source_fps = cam_st.source_fps;
            }
            if (cam_st.source_width > 0 && cam_st.source_height > 0 && frame.source_width <= 0) {
                preview.source_width = cam_st.source_width;
                preview.source_height = cam_st.source_height;
            }
            preview.source_pixel_format = cam_st.source_pixel_format;
        }

        preview_slot_.put(std::move(preview));
    }
}

void AppController::writer_worker() {
    auto last_speed_check = std::chrono::steady_clock::now();
    uint64_t bytes_written_period = 0;

    while (pipeline_running_.load()) {
        auto opt_frame = record_ring_buffer_.pop(std::chrono::milliseconds(50));
        if (!opt_frame.has_value()) {
            continue;
        }

        const auto& frame = *opt_frame;

        if (is_recording_.load()) {
            std::string ext = "fits";
            if (record_format_ == "tiff" || record_format_ == "tif") ext = "tif";
            else if (record_format_ == "png") ext = "png";
            else if (record_format_ == "jpg" || record_format_ == "jpeg") ext = "jpg";
            else if (record_format_ == "avi") ext = "avi";
            else if (record_format_ == "mp4") ext = "mp4";
            std::string filepath = session_.get_frame_filepath(ext, frame.seq);

            const auto site_snap = observer_site();
            const auto optics_snap = optics_config();
            const auto frame_tp = (frame.timestamp_utc.time_since_epoch().count() != 0)
                ? frame.timestamp_utc
                : core::Clock::now_utc();
            const auto phen = astro::EphemerisCalculator::compute_phenomena(site_snap, frame_tp);

            std::optional<detect::Detection> best_det;
            auto recent_dets = get_latest_overlay(1000);
            if (!recent_dets.empty()) {
                auto it = std::max_element(recent_dets.begin(), recent_dets.end(),
                    [](const detect::Detection& a, const detect::Detection& b) {
                        return a.confidence < b.confidence;
                    });
                best_det = *it;
            }

            auto fmt_num = [](double val, int prec, bool show_sign = false) -> std::string {
                char b[32];
                if (show_sign) {
                    std::snprintf(b, sizeof(b), "%+.*f", prec, val);
                } else {
                    std::snprintf(b, sizeof(b), "%.*f", prec, val);
                }
                return std::string(b);
            };

            const double eff_pix_scale = (best_det && best_det->pixel_scale_arcsec > 0.0)
                ? best_det->pixel_scale_arcsec
                : optics_snap.pixel_scale_arcsec(std::max(1, frame.binning));

            imaging::io::FitsMetadata meta;
            meta.object = session_.info().target;
            meta.observer = session_.info().observer;
            meta.instrument = camera_caps_.model.empty() ? session_.info().camera_model : camera_caps_.model;
            meta.site_latitude = site_snap.latitude;
            meta.site_longitude = site_snap.longitude;
            meta.site_elevation_m = site_snap.elevation_m;

            // Astronomical & Optical FITS header cards (all keys <= 8 chars, values <= 18 chars)
            const auto cam_st_snap = camera_status();
            const int src_w = frame.effective_source_width();
            const int src_h = frame.effective_source_height();
            const double src_fps = (frame.source_fps > 0.1) ? frame.source_fps : cam_st_snap.source_fps;
            meta.extra_cards["SRCWIDTH"] = std::to_string(src_w);
            meta.extra_cards["SRCHEIGT"] = std::to_string(src_h);
            if (src_fps > 0.1) {
                meta.extra_cards["SRCFPS"] = fmt_num(src_fps, 2);
            }
            if (!cam_st_snap.source_pixel_format.empty()) {
                meta.extra_cards["SRCFMT"] = cam_st_snap.source_pixel_format.substr(0, 18);
            }
            meta.extra_cards["MOONALT"]  = fmt_num(phen.moon.altitude_deg, 4, true);
            meta.extra_cards["MOONAZ"]   = fmt_num(phen.moon.azimuth_deg, 4);
            meta.extra_cards["SUNALT"]   = fmt_num(phen.sun.altitude_deg, 4, true);
            meta.extra_cards["SUNAZ"]    = fmt_num(phen.sun.azimuth_deg, 4);
            meta.extra_cards["ELONGAT"]  = fmt_num(phen.elongation_deg, 3);
            meta.extra_cards["ARCV"]     = fmt_num(phen.arcv_deg, 3);
            meta.extra_cards["DAZ"]      = fmt_num(phen.daz_deg, 3, true);
            meta.extra_cards["FOCALLEN"] = fmt_num(optics_snap.focal_length_mm, 1);
            meta.extra_cards["XPIXSZ"]   = fmt_num(optics_snap.pixel_size_um, 2);
            meta.extra_cards["PIXSCALE"] = fmt_num(eff_pix_scale, 3);

            const auto mt_snap = mount_telemetry();
            if (mt_snap.connected && mt_snap.valid_coords && !mt_snap.is_st4_or_guider_only) {
                meta.extra_cards["MOUNT"]  = mt_snap.mount_name.substr(0, 18);
                meta.extra_cards["TELALT"] = fmt_num(mt_snap.altitude_deg, 4, true);
                meta.extra_cards["TELAZ"]  = fmt_num(mt_snap.azimuth_deg, 4);
                meta.extra_cards["TELRA"]  = fmt_num(mt_snap.ra_hours, 4);
                meta.extra_cards["TELDEC"] = fmt_num(mt_snap.dec_deg, 4, true);
            }

            if (best_det.has_value()) {
                meta.extra_cards["AIMODEL"] = best_det->ai_model.substr(0, 18);
                meta.extra_cards["AICONF"]  = fmt_num(static_cast<double>(best_det->confidence), 4);
                char bbox_buf[32];
                std::snprintf(bbox_buf, sizeof(bbox_buf), "%d,%d,%d,%d",
                    static_cast<int>(std::lround(best_det->x)),
                    static_cast<int>(std::lround(best_det->y)),
                    static_cast<int>(std::lround(best_det->width)),
                    static_cast<int>(std::lround(best_det->height)));
                meta.extra_cards["AIBBOX"] = std::string(bbox_buf).substr(0, 18);
                std::string fits_src = (best_det->coord_source == "Measured-PlateSolve")
                    ? "Meas-PlateSolve"
                    : best_det->coord_source.substr(0, 18);
                meta.extra_cards["AICRSRC"] = fits_src;
                if (best_det->has_measured_coords) {
                    meta.extra_cards["AIMEASAL"] = fmt_num(best_det->measured_alt_deg, 4, true);
                    meta.extra_cards["AIMEASAZ"] = fmt_num(best_det->measured_az_deg, 4);
                    meta.extra_cards["AIRESID"]  = fmt_num(best_det->ephem_residual_arcmin, 2);
                }
            }

            core::Result<void> res = core::Result<void>::ok();
            if (record_format_ == "avi") {
                std::lock_guard<std::mutex> lk(avi_mutex_);
                if (!avi_writer_) {
                    avi_writer_ = std::make_unique<imaging::io::AviWriter>();
                    std::string avi_path = session_.get_frame_filepath("avi", frame.seq);
                    double fps = measured_fps_.load();
                    if (fps <= 1.0) fps = 30.0;
                    res = avi_writer_->open(avi_path, frame.width, frame.height, fps);
                }
                if (res.is_ok() && avi_writer_ && avi_writer_->is_open()) {
                    res = avi_writer_->write_frame(frame);
                }
            } else if (record_format_ == "mp4") {
                std::lock_guard<std::mutex> lk(avi_mutex_);
                if (!mp4_writer_) {
                    mp4_writer_ = std::make_unique<imaging::io::Mp4Writer>();
                    std::string mp4_path = session_.get_frame_filepath("mp4", frame.seq);
                    double fps = measured_fps_.load();
                    if (fps <= 1.0) fps = 30.0;
                    res = mp4_writer_->open(mp4_path, frame.width, frame.height, fps);
                }
                if (res.is_ok() && mp4_writer_ && mp4_writer_->is_open()) {
                    res = mp4_writer_->write_frame(frame);
                }
            } else if (record_format_ == "tiff" || record_format_ == "tif") {
                res = imaging::io::ImageWriter::write_tiff_16bit(filepath, frame);
            } else if (record_format_ == "png") {
                res = imaging::io::ImageWriter::write_png(filepath, frame);
            } else if (record_format_ == "jpg" || record_format_ == "jpeg") {
                res = imaging::io::ImageWriter::write_jpg(filepath, frame, 95);
            } else {
                res = imaging::io::FitsWriter::write_fits_16bit(filepath, frame, meta);
            }

            if (res.is_ok()) {
                ++frames_recorded_;
                bytes_written_period += frame.byte_size();

                append_capture_metadata_csv(
                    session_.get_capture_metadata_csv_filepath(),
                    filepath,
                    frame,
                    site_snap,
                    optics_snap,
                    phen,
                    best_det
                );

                session_.update_counts(
                    frames_captured_.load(),
                    frames_recorded_.load(),
                    detection_logger_ ? detection_logger_->logged_count() : 0
                );
            }

            // Periodic manifest write every 5 seconds (FR-17)
            auto now = std::chrono::steady_clock::now();
            auto manifest_elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - last_manifest_write_time_).count();
            if (manifest_elapsed >= 5) {
                session_.write_manifest();
                last_manifest_write_time_ = now;
                check_disk_space();
            }

            // Calculate write speed
            auto speed_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_speed_check).count();
            if (speed_elapsed >= 1000) {
                disk_write_mb_s_.store((static_cast<double>(bytes_written_period) / 1024.0 / 1024.0) / (speed_elapsed / 1000.0));
                bytes_written_period = 0;
                last_speed_check = now;
            }

            // Target frame limit check
            int target = target_record_count_.load();
            if (target > 0 && static_cast<int>(frames_recorded_.load()) >= target) {
                stop_recording();
            }
        }
    }
}

std::optional<PreviewData> AppController::get_latest_preview() {
    if (!camera_connected_.load()) {
        return std::nullopt;
    }
    return preview_slot_.get_latest();
}

SystemStatus AppController::get_system_status() {
    SystemStatus st{};
    bool conn = camera_connected_.load();
    if (camera_) {
        auto cam_st = camera_->status();
        if (cam_st.is_connected || cam_st.is_streaming) conn = true;
        st.actual_fps = (cam_st.actual_fps > 0.1) ? cam_st.actual_fps : measured_fps_.load();
        st.frames_dropped = cam_st.frames_dropped_hw + record_ring_buffer_.dropped_count();
        st.camera_name = camera_caps_.model;
        if (st.camera_name.empty()) {
            st.camera_name = (camera_caps_.driver == "sim") ? "SIMULATOR" : "KAMERA";
        }
    } else {
        st.actual_fps = 0.0;
        st.camera_name = "";
    }
    st.camera_connected = conn;
    st.frames_captured = frames_captured_.load();
    st.frames_recorded = frames_recorded_.load();
    st.disk_write_mb_s = disk_write_mb_s_.load();
    st.disk_free_bytes = disk_free_bytes_.load();
    st.disk_low_space_warning = disk_low_space_warning_.load();
    st.is_recording = is_recording_.load();
    st.is_ai_active = ai_enabled_.load();
    st.active_session_name = session_.info().folder_name;

    const auto mt = mount_telemetry();
    st.mount_connected = mt.connected;
    st.mount_valid_coords = mt.valid_coords;
    st.mount_slewing = mt.slewing;
    st.mount_tracking = mt.tracking;
    st.mount_st4_only = mt.is_st4_or_guider_only;
    st.mount_alt_deg = mt.altitude_deg;
    st.mount_az_deg = mt.azimuth_deg;
    st.mount_name = mt.mount_name;

    return st;
}

void AppController::append_capture_metadata_csv(
    const std::string& csv_path,
    const std::string& media_filepath,
    const core::Frame& frame,
    const astro::Site& site,
    const astro::OpticsConfig& optics,
    const astro::MoonPhenomena& phen,
    const std::optional<detect::Detection>& best_det) {

    if (csv_path.empty()) return;
    std::lock_guard<std::mutex> lk(capture_meta_mutex_);

    std::error_code ec;
    const std::filesystem::path p(csv_path);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path(), ec);
    }

    const bool write_header = !std::filesystem::exists(p, ec) || (std::filesystem::file_size(p, ec) == 0);
    std::ofstream out(p, std::ios::app);
    if (!out.is_open()) return;

    if (write_header) {
        out << "timestamp_utc,frame_id,filename,format,width,height,source_width,source_height,source_fps,exposure_us,gain,sensor_temp_c,"
            << "site_lat_deg,site_lon_deg,site_elev_m,"
            << "ephem_moon_alt_deg,ephem_moon_az_deg,ephem_sun_alt_deg,ephem_sun_az_deg,"
            << "elongation_deg,arcv_deg,daz_deg,"
            << "focal_length_mm,pixel_size_um,pixel_scale_arcsec,"
            << "ai_detected,ai_model,ai_confidence,bbox_x,bbox_y,bbox_w,bbox_h,"
            << "coord_source,bbox_measured_alt_deg,bbox_measured_az_deg,ephem_residual_arcmin\n";
    }

    const std::string ts = core::Clock::to_iso8601(
        frame.timestamp_utc.time_since_epoch().count() != 0 ? frame.timestamp_utc : core::Clock::now_utc()
    );
    const std::string fname = std::filesystem::path(media_filepath).filename().string();
    const double eff_scale = (best_det && best_det->pixel_scale_arcsec > 0.0)
        ? best_det->pixel_scale_arcsec
        : optics.pixel_scale_arcsec(std::max(1, frame.binning));
    const int src_w = frame.effective_source_width();
    const int src_h = frame.effective_source_height();
    const double src_fps = (frame.source_fps > 0.1) ? frame.source_fps : camera_status().source_fps;

    out << ts << ","
        << frame.seq << ","
        << fname << ","
        << record_format_ << ","
        << frame.width << ","
        << frame.height << ","
        << src_w << ","
        << src_h << ","
        << std::fixed << std::setprecision(2) << src_fps << ","
        << frame.exposure_us << ","
        << std::fixed << std::setprecision(2) << frame.gain << ","
        << std::fixed << std::setprecision(2) << frame.sensor_temp_c << ","
        << std::fixed << std::setprecision(6) << site.latitude << ","
        << std::fixed << std::setprecision(6) << site.longitude << ","
        << std::fixed << std::setprecision(1) << site.elevation_m << ","
        << std::fixed << std::setprecision(4) << phen.moon.altitude_deg << ","
        << std::fixed << std::setprecision(4) << phen.moon.azimuth_deg << ","
        << std::fixed << std::setprecision(4) << phen.sun.altitude_deg << ","
        << std::fixed << std::setprecision(4) << phen.sun.azimuth_deg << ","
        << std::fixed << std::setprecision(3) << phen.elongation_deg << ","
        << std::fixed << std::setprecision(3) << phen.arcv_deg << ","
        << std::fixed << std::setprecision(3) << phen.daz_deg << ","
        << std::fixed << std::setprecision(1) << optics.focal_length_mm << ","
        << std::fixed << std::setprecision(2) << optics.pixel_size_um << ","
        << std::fixed << std::setprecision(3) << eff_scale << ",";

    if (best_det.has_value()) {
        out << "1,"
            << best_det->ai_model << ","
            << std::fixed << std::setprecision(4) << best_det->confidence << ","
            << std::fixed << std::setprecision(2) << best_det->x << ","
            << std::fixed << std::setprecision(2) << best_det->y << ","
            << std::fixed << std::setprecision(2) << best_det->width << ","
            << std::fixed << std::setprecision(2) << best_det->height << ","
            << best_det->coord_source << ",";
        if (best_det->has_measured_coords) {
            out << std::fixed << std::setprecision(4) << best_det->measured_alt_deg << ","
                << std::fixed << std::setprecision(4) << best_det->measured_az_deg << ","
                << std::fixed << std::setprecision(2) << best_det->ephem_residual_arcmin;
        } else {
            out << ",,";
        }
    } else {
        out << "0,,,,,,,Ephem-Sync,,,";
    }
    out << "\n";
    out.flush();
}

void AppController::set_observer_site(const astro::Site& site) {
    {
        std::lock_guard<std::mutex> lk(astro_mutex_);
        site_ = site;
    }
    std::shared_ptr<mount::IMount> m;
    {
        std::lock_guard<std::mutex> mlk(mount_mutex_);
        m = mount_;
    }
    if (m && m->is_connected()) {
        m->update_observer_site(site);
    }
}

astro::Site AppController::observer_site() const {
    std::lock_guard<std::mutex> lk(astro_mutex_);
    return site_;
}

void AppController::set_optics_config(const astro::OpticsConfig& optics) {
    std::lock_guard<std::mutex> lk(astro_mutex_);
    optics_config_ = optics;
}

astro::OpticsConfig AppController::optics_config() const {
    std::lock_guard<std::mutex> lk(astro_mutex_);
    return optics_config_;
}

void AppController::set_plate_solve_reference(const astro::PlateSolveResult& sol, core::Clock::TimePoint solved_utc) {
    if (!sol.solved) return;
    {
        std::lock_guard<std::mutex> lk(astro_mutex_);
        plate_solve_ref_ = sol;
        plate_solve_time_utc_ = solved_utc;
    }
    if (session_.is_active()) {
        char buf[256];
        std::snprintf(buf, sizeof(buf),
            "PlateSolve Astrometric Reference locked: RA=%.4f deg, Dec=%+.4f deg, Scale=%.3f\"/px, PA=%.2f deg (Matched %d stars)",
            sol.center_ra_deg, sol.center_dec_deg, sol.pixel_scale_arcsec, sol.position_angle_deg, sol.stars_matched);
        session_.log_event(buf);
    }
}

void AppController::clear_plate_solve_reference() {
    std::lock_guard<std::mutex> lk(astro_mutex_);
    plate_solve_ref_.reset();
    plate_solve_time_utc_ = core::Clock::TimePoint{};
}

std::optional<astro::PlateSolveResult> AppController::latest_plate_solve() const {
    std::lock_guard<std::mutex> lk(astro_mutex_);
    return plate_solve_ref_;
}

void AppController::enrich_detections(const core::Frame& f, std::vector<detect::Detection>& dets) const {
    if (dets.empty()) return;

    astro::Site site_snap;
    astro::OpticsConfig optics_snap;
    std::optional<astro::PlateSolveResult> ps_snap;
    core::Clock::TimePoint ps_tp{};
    {
        std::lock_guard<std::mutex> lk(astro_mutex_);
        site_snap = site_;
        optics_snap = optics_config_;
        ps_snap = plate_solve_ref_;
        ps_tp = plate_solve_time_utc_;
    }

    const core::Clock::TimePoint frame_tp = (f.timestamp_utc.time_since_epoch().count() != 0)
        ? f.timestamp_utc
        : core::Clock::now_utc();
    const auto phen = astro::EphemerisCalculator::compute_phenomena(site_snap, frame_tp);

    double eff_scale = optics_snap.pixel_scale_arcsec(std::max(1, f.binning));
    double eff_pa_deg = optics_snap.position_angle_deg;
    bool has_pointing_ref = false;
    double ref_center_alt = 0.0;
    double ref_center_az = 0.0;
    std::string ref_source = "Ephem-Sync";

    if (ps_snap.has_value() && ps_snap->solved) {
        const auto age_s = std::abs(
            std::chrono::duration_cast<std::chrono::seconds>(frame_tp - ps_tp).count()
        );
        if (age_s <= 1800) { // Priority 1: PlateSolve valid up to 30 minutes
            astro::EphemerisCalculator::equatorial_to_horizontal(
                site_snap, frame_tp,
                ps_snap->center_ra_deg, ps_snap->center_dec_deg,
                ref_center_alt, ref_center_az
            );
            if (ps_snap->pixel_scale_arcsec > 0.01) {
                eff_scale = ps_snap->pixel_scale_arcsec;
            }
            eff_pa_deg = ps_snap->position_angle_deg;
            has_pointing_ref = true;
            ref_source = "Measured-PlateSolve";
        }
    }

    if (!has_pointing_ref) {
        // Priority 2: Connected Telescope Mount with valid live Alt/Az readback (non-ST4, not slewing, fresh <= 5 s)
        const auto mt = mount_telemetry();
        if (mt.connected && mt.valid_coords && !mt.is_st4_or_guider_only && !mt.slewing) {
            const auto age_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - mt.updated_steady
            ).count();
            if (age_ms >= 0 && age_ms <= 5000) {
                ref_center_alt = mt.altitude_deg;
                ref_center_az = mt.azimuth_deg;
                has_pointing_ref = true;
                ref_source = "Measured-Mount";
            }
        }
    }

    const std::string fallback_model = detector_.active_model_id();

    for (auto& det : dets) {
        if (det.ai_model.empty()) {
            det.ai_model = fallback_model;
        }
        det.has_ephemeris = true;
        det.site_lat_deg = site_snap.latitude;
        det.site_lon_deg = site_snap.longitude;
        det.site_elev_m = site_snap.elevation_m;
        det.ephem_moon_alt_deg = phen.moon.altitude_deg;
        det.ephem_moon_az_deg = phen.moon.azimuth_deg;
        det.ephem_sun_alt_deg = phen.sun.altitude_deg;
        det.ephem_sun_az_deg = phen.sun.azimuth_deg;
        det.elongation_deg = phen.elongation_deg;
        det.arcv_deg = phen.arcv_deg;
        det.daz_deg = phen.daz_deg;
        det.pixel_scale_arcsec = eff_scale;

        const double cx_px = static_cast<double>(det.x) + static_cast<double>(det.width) * 0.5;
        const double cy_px = static_cast<double>(det.y) + static_cast<double>(det.height) * 0.5;

        if (has_pointing_ref && f.width > 0 && f.height > 0) {
            astro::EphemerisCalculator::project_pixel_to_alt_az(
                cx_px, cy_px, f.width, f.height,
                ref_center_alt, ref_center_az,
                eff_scale, eff_pa_deg,
                det.measured_alt_deg, det.measured_az_deg,
                &det.offset_x_arcmin, &det.offset_y_arcmin
            );
            det.has_measured_coords = true;
            det.coord_source = ref_source;
            det.ref_center_alt_deg = ref_center_alt;
            det.ref_center_az_deg = ref_center_az;
            det.ephem_residual_arcmin = astro::EphemerisCalculator::angular_separation_deg(
                det.measured_alt_deg, det.measured_az_deg,
                phen.moon.altitude_deg, phen.moon.azimuth_deg
            ) * 60.0;
        } else {
            double dummy_alt = 0.0;
            double dummy_az = 0.0;
            if (f.width > 0 && f.height > 0) {
                astro::EphemerisCalculator::project_pixel_to_alt_az(
                    cx_px, cy_px, f.width, f.height,
                    phen.moon.altitude_deg, phen.moon.azimuth_deg,
                    eff_scale, optics_snap.position_angle_deg,
                    dummy_alt, dummy_az,
                    &det.offset_x_arcmin, &det.offset_y_arcmin
                );
            }
            det.has_measured_coords = false;
            det.coord_source = "Ephem-Sync";
            det.ref_center_alt_deg = 0.0;
            det.ref_center_az_deg = 0.0;
            det.measured_alt_deg = 0.0;
            det.measured_az_deg = 0.0;
            det.ephem_residual_arcmin = 0.0;
        }
    }
}

astro::MoonPhenomena AppController::calculate_ephemeris(const core::Clock::TimePoint& tp) const {
    return astro::EphemerisCalculator::compute_phenomena(observer_site(), tp);
}

astro::EphemerisTimes AppController::calculate_ephemeris_times(int year, int month, int day) const {
    return astro::EphemerisCalculator::compute_times(observer_site(), year, month, day);
}

astro::EphemerisTimes AppController::calculate_ephemeris_times(const core::Clock::TimePoint& tp) const {
    return astro::EphemerisCalculator::compute_times(observer_site(), tp);
}

std::string AppController::active_bbox_coord_source() const {
    {
        std::lock_guard<std::mutex> lk(astro_mutex_);
        if (plate_solve_ref_.has_value() && plate_solve_ref_->solved) {
            const auto age_s = std::abs(
                std::chrono::duration_cast<std::chrono::seconds>(
                    core::Clock::now_utc() - plate_solve_time_utc_
                ).count()
            );
            if (age_s <= 1800) {
                return "Measured-PlateSolve";
            }
        }
    }
    const auto mt = mount_telemetry();
    if (mt.connected && mt.valid_coords && !mt.is_st4_or_guider_only && !mt.slewing) {
        const auto age_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - mt.updated_steady
        ).count();
        if (age_ms >= 0 && age_ms <= 5000) {
            return "Measured-Mount";
        }
    }
    return "Ephem-Sync";
}

std::vector<mount::MountId> AppController::enumerate_mounts(bool force_rescan) {
    std::lock_guard<std::mutex> lk(mount_mutex_);
    if (!force_rescan && !cached_mounts_.empty()) {
        return cached_mounts_;
    }

    std::vector<mount::MountId> list;
    auto ascom_list = mount::AscomMount::enumerate_mounts();
    list.insert(list.end(), ascom_list.begin(), ascom_list.end());

    auto sim_list = mount::SimulatorMount::enumerate_mounts();
    list.insert(list.end(), sim_list.begin(), sim_list.end());

    cached_mounts_ = list;
    return list;
}

core::Result<mount::MountCapabilities> AppController::connect_mount(const mount::MountId& id) {
    disconnect_mount();

    std::shared_ptr<mount::IMount> new_mount;
    if (id.driver == "sim") {
        new_mount = std::make_shared<mount::SimulatorMount>();
    } else {
        new_mount = std::make_shared<mount::AscomMount>();
    }

    const auto site_snap = observer_site();
    auto res = new_mount->connect(id, site_snap);
    if (!res.is_ok()) {
        return res;
    }

    {
        std::lock_guard<std::mutex> lk(mount_mutex_);
        mount_ = new_mount;
        last_connected_mount_ = id;
    }

    const auto& caps = res.value();
    if (session_.is_active()) {
        session_.set_mount_info(id.driver, caps.driver_name, id.id);
        session_.log_event("[Mount] Connected: " + caps.driver_name + " (" + id.driver + ":" + id.id + ")" +
                           (caps.is_st4_or_guider_only ? " [ST4-ONLY WARNING]" : ""));
    }
    return res;
}

void AppController::disconnect_mount() {
    std::shared_ptr<mount::IMount> old_mount;
    {
        std::lock_guard<std::mutex> lk(mount_mutex_);
        old_mount = std::move(mount_);
    }
    if (old_mount) {
        const auto mt = old_mount->telemetry();
        old_mount->disconnect();
        if (session_.is_active()) {
            session_.log_event("[Mount] Disconnected: " + mt.mount_name);
        }
    }
}

bool AppController::is_mount_connected() const {
    std::shared_ptr<mount::IMount> m;
    {
        std::lock_guard<std::mutex> lk(mount_mutex_);
        m = mount_;
    }
    return m && m->is_connected();
}

mount::MountCapabilities AppController::mount_capabilities() const {
    std::shared_ptr<mount::IMount> m;
    {
        std::lock_guard<std::mutex> lk(mount_mutex_);
        m = mount_;
    }
    return m ? m->capabilities() : mount::MountCapabilities{};
}

mount::MountTelemetry AppController::mount_telemetry() const {
    std::shared_ptr<mount::IMount> m;
    {
        std::lock_guard<std::mutex> lk(mount_mutex_);
        m = mount_;
    }
    return m ? m->telemetry() : mount::MountTelemetry{};
}

std::optional<mount::MountId> AppController::last_connected_mount() const {
    std::lock_guard<std::mutex> lk(mount_mutex_);
    return last_connected_mount_;
}

core::Result<void> AppController::slew_mount_to_alt_az(double alt_deg, double az_deg) {
    std::shared_ptr<mount::IMount> m;
    {
        std::lock_guard<std::mutex> lk(mount_mutex_);
        m = mount_;
    }
    if (!m || !m->is_connected()) {
        return core::Result<void>::err(core::ErrorCode::InvalidState, "Mount is not connected");
    }
    auto res = m->slew_to_alt_az(alt_deg, az_deg);
    if (res.is_ok() && session_.is_active()) {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "[Mount] Slew Alt/Az initiated -> Alt %+.3f deg, Az %.3f deg", alt_deg, az_deg);
        session_.log_event(buf);
    }
    return res;
}

core::Result<void> AppController::slew_mount_to_moon() {
    std::shared_ptr<mount::IMount> m;
    {
        std::lock_guard<std::mutex> lk(mount_mutex_);
        m = mount_;
    }
    if (!m || !m->is_connected()) {
        return core::Result<void>::err(core::ErrorCode::InvalidState, "Mount is not connected");
    }
    const auto caps = m->capabilities();
    if (caps.is_st4_or_guider_only) {
        return core::Result<void>::err(core::ErrorCode::Unsupported,
            "ST4-only guider cannot perform GoTo; connect an ASCOM Telescope mount driver");
    }
    const auto phen = calculate_ephemeris(core::Clock::now_utc());
    core::Result<void> res = core::Result<void>::err(core::ErrorCode::Unsupported, "Mount does not support GoTo slewing");
    if (caps.can_slew || caps.can_slew_async) {
        res = m->slew_to_equatorial(phen.moon.ra_hours, phen.moon.dec_deg);
    } else if (caps.can_slew_alt_az || caps.can_slew_alt_az_async) {
        res = m->slew_to_alt_az(phen.moon.altitude_deg, phen.moon.azimuth_deg);
    }
    if (res.is_ok()) {
        char buf[192];
        std::snprintf(buf, sizeof(buf),
            "[Mount] GoTo Moon initiated -> Alt %+.3f deg, Az %.3f deg (RA %.3fh, Dec %+.3f deg)",
            phen.moon.altitude_deg, phen.moon.azimuth_deg, phen.moon.ra_hours, phen.moon.dec_deg);
        SABIT_LOG_INFO(buf);
        if (session_.is_active()) session_.log_event(buf);
    }
    return res;
}

core::Result<void> AppController::sync_mount_to_moon() {
    std::shared_ptr<mount::IMount> m;
    {
        std::lock_guard<std::mutex> lk(mount_mutex_);
        m = mount_;
    }
    if (!m || !m->is_connected()) {
        return core::Result<void>::err(core::ErrorCode::InvalidState, "Mount is not connected");
    }
    const auto caps = m->capabilities();
    if (caps.is_st4_or_guider_only) {
        return core::Result<void>::err(core::ErrorCode::Unsupported, "ST4-only guider does not support Sync");
    }
    const auto phen = calculate_ephemeris(core::Clock::now_utc());
    core::Result<void> res = core::Result<void>::err(core::ErrorCode::Unsupported, "Mount does not support Sync");
    if (caps.can_sync) {
        res = m->sync_to_equatorial(phen.moon.ra_hours, phen.moon.dec_deg);
    } else if (caps.can_sync_alt_az) {
        res = m->sync_to_alt_az(phen.moon.altitude_deg, phen.moon.azimuth_deg);
    }
    if (res.is_ok()) {
        char buf[192];
        std::snprintf(buf, sizeof(buf),
            "[Mount] Synced to Moon Ephemeris -> Alt %+.3f deg, Az %.3f deg (RA %.3fh, Dec %+.3f deg)",
            phen.moon.altitude_deg, phen.moon.azimuth_deg, phen.moon.ra_hours, phen.moon.dec_deg);
        SABIT_LOG_INFO(buf);
        if (session_.is_active()) session_.log_event(buf);
    }
    return res;
}

core::Result<void> AppController::abort_mount_slew() {
    std::shared_ptr<mount::IMount> m;
    {
        std::lock_guard<std::mutex> lk(mount_mutex_);
        m = mount_;
    }
    if (!m || !m->is_connected()) {
        return core::Result<void>::err(core::ErrorCode::InvalidState, "Mount is not connected");
    }
    auto res = m->abort_slew();
    if (res.is_ok()) {
        SABIT_LOG_WARN("[Mount] Slew ABORTED by observer");
        if (session_.is_active()) session_.log_event("[Mount] Slew ABORTED by observer");
    }
    return res;
}

core::Result<void> AppController::set_mount_tracking(bool enabled) {
    std::shared_ptr<mount::IMount> m;
    {
        std::lock_guard<std::mutex> lk(mount_mutex_);
        m = mount_;
    }
    if (!m || !m->is_connected()) {
        return core::Result<void>::err(core::ErrorCode::InvalidState, "Mount is not connected");
    }
    return m->set_tracking(enabled);
}

core::Result<void> AppController::set_mount_park(bool park) {
    std::shared_ptr<mount::IMount> m;
    {
        std::lock_guard<std::mutex> lk(mount_mutex_);
        m = mount_;
    }
    if (!m || !m->is_connected()) {
        return core::Result<void>::err(core::ErrorCode::InvalidState, "Mount is not connected");
    }
    return m->set_park(park);
}

core::Result<void> AppController::open_mount_setup_dialog(const std::string& prog_id) {
    return mount::AscomMount::show_driver_setup(prog_id);
}

} // namespace sabit::app
