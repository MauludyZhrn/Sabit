#include "src/camera/zwo/zwo_camera.h"
#include "src/core/clock.h"
#include "src/core/logger.h"
#include "src/core/utf8_path.h"
#include <windows.h>
#include <iostream>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>

namespace sabit::camera {

ZwoCamera::ZwoCamera(const std::string& dll_path) : dll_path_(dll_path) {}

ZwoCamera::~ZwoCamera() {
    close();
    unload_sdk();
}

bool ZwoCamera::load_sdk() {
    if (dll_handle_) return true;

    wchar_t exe_buf[MAX_PATH] = {0};
    GetModuleFileNameW(NULL, exe_buf, MAX_PATH);
    std::filesystem::path exe_dir = std::filesystem::path(exe_buf).parent_path();

    // Always prioritize application directory (exe_dir) before any fallback to prevent CWD DLL preloading (HIGH-002)
    const std::vector<std::filesystem::path> candidates = {
        exe_dir / "ASICamera2.dll",
        exe_dir / "vendor" / "zwo" / "ASICamera2.dll",
        exe_dir.parent_path() / "vendor" / "zwo" / "ASICamera2.dll",
        core::utf8_to_path(dll_path_)
    };

    HMODULE mod = nullptr;
    for (const auto& cand : candidates) {
        if (cand.empty()) continue;
        std::error_code ec;
        if (std::filesystem::exists(cand, ec) && !ec) {
            auto abs_path = std::filesystem::absolute(cand, ec);
            if (!ec) {
                mod = LoadLibraryExW(abs_path.wstring().c_str(), NULL,
                                     LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
                if (mod) break;
            }
        }
    }
    if (!mod) {
        mod = LoadLibraryExW(L"ASICamera2.dll", NULL,
                             LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    }
    if (!mod) {
        SABIT_LOG_WARN("ZWO SDK DLL not found at: ", dll_path_);
        return false;
    }

    dll_handle_ = reinterpret_cast<void*>(mod);

    auto load_fn = [mod](const char* name) {
        return reinterpret_cast<void*>(GetProcAddress(mod, name));
    };

    p_ASIGetNumOfConnectedCameras = reinterpret_cast<Fn_ASIGetNumOfConnectedCameras>(load_fn("ASIGetNumOfConnectedCameras"));
    p_ASIGetCameraProperty = reinterpret_cast<Fn_ASIGetCameraProperty>(load_fn("ASIGetCameraProperty"));
    p_ASIOpenCamera = reinterpret_cast<Fn_ASIOpenCamera>(load_fn("ASIOpenCamera"));
    p_ASIInitCamera = reinterpret_cast<Fn_ASIInitCamera>(load_fn("ASIInitCamera"));
    p_ASICloseCamera = reinterpret_cast<Fn_ASICloseCamera>(load_fn("ASICloseCamera"));
    p_ASIGetNumOfControls = reinterpret_cast<Fn_ASIGetNumOfControls>(load_fn("ASIGetNumOfControls"));
    p_ASIGetControlCaps = reinterpret_cast<Fn_ASIGetControlCaps>(load_fn("ASIGetControlCaps"));
    p_ASIGetControlValue = reinterpret_cast<Fn_ASIGetControlValue>(load_fn("ASIGetControlValue"));
    p_ASISetControlValue = reinterpret_cast<Fn_ASISetControlValue>(load_fn("ASISetControlValue"));
    p_ASIGetROIFormat = reinterpret_cast<Fn_ASIGetROIFormat>(load_fn("ASIGetROIFormat"));
    p_ASISetROIFormat = reinterpret_cast<Fn_ASISetROIFormat>(load_fn("ASISetROIFormat"));
    p_ASIGetDroppedFrames = reinterpret_cast<Fn_ASIGetDroppedFrames>(load_fn("ASIGetDroppedFrames"));
    p_ASIStartVideoCapture = reinterpret_cast<Fn_ASIStartVideoCapture>(load_fn("ASIStartVideoCapture"));
    p_ASIStopVideoCapture = reinterpret_cast<Fn_ASIStopVideoCapture>(load_fn("ASIStopVideoCapture"));
    p_ASIGetVideoData = reinterpret_cast<Fn_ASIGetVideoData>(load_fn("ASIGetVideoData"));
    p_ASIGetSDKVersion = reinterpret_cast<Fn_ASIGetSDKVersion>(load_fn("ASIGetSDKVersion"));

    const bool ok = (p_ASIGetNumOfConnectedCameras && p_ASIGetCameraProperty &&
                     p_ASIOpenCamera && p_ASIInitCamera && p_ASICloseCamera &&
                     p_ASIGetControlValue && p_ASISetControlValue &&
                     p_ASIGetROIFormat && p_ASISetROIFormat &&
                     p_ASIStartVideoCapture && p_ASIStopVideoCapture && p_ASIGetVideoData);
    if (!ok) {
        unload_sdk();
    }
    return ok;
}

void ZwoCamera::unload_sdk() {
    if (dll_handle_) {
        FreeLibrary(reinterpret_cast<HMODULE>(dll_handle_));
        dll_handle_ = nullptr;
    }
}

int ZwoCamera::get_connected_camera_count(const std::string& dll_path) {
    ZwoCamera temp(dll_path);
    if (!temp.load_sdk() || !temp.p_ASIGetNumOfConnectedCameras) {
        return 0;
    }
    return temp.p_ASIGetNumOfConnectedCameras();
}

std::vector<CameraId> ZwoCamera::enumerate_cameras(const std::string& dll_path) {
    std::vector<CameraId> list;
    ZwoCamera temp(dll_path);
    if (!temp.load_sdk() || !temp.p_ASIGetNumOfConnectedCameras || !temp.p_ASIGetCameraProperty) {
        return list;
    }

    int count = temp.p_ASIGetNumOfConnectedCameras();
    for (int i = 0; i < count; ++i) {
        ASI_CAMERA_INFO prop{};
        if (temp.p_ASIGetCameraProperty(&prop, i) == ASI_SUCCESS) {
            CameraId cid;
            cid.driver = "zwo";
            cid.id = std::to_string(prop.CameraID);
            cid.name = std::string(prop.Name);
            list.push_back(cid);
        }
    }
    return list;
}

core::Result<CameraCaps> ZwoCamera::open(const CameraId& id) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (is_open_) {
        return core::Result<CameraCaps>::err(core::ErrorCode::Busy, "Camera already open");
    }

    if (!load_sdk()) {
        return core::Result<CameraCaps>::err(core::ErrorCode::DriverMissing, "ASICamera2.dll could not be loaded");
    }

    int num_cams = p_ASIGetNumOfConnectedCameras();
    if (num_cams <= 0) {
        return core::Result<CameraCaps>::err(core::ErrorCode::NotFound, "No ZWO cameras physically connected");
    }

    camera_index_ = 0;
    if (!id.id.empty() && id.id != "auto") {
        try {
            int target_id = std::stoi(id.id);
            for (int i = 0; i < num_cams; ++i) {
                ASI_CAMERA_INFO prop{};
                if (p_ASIGetCameraProperty(&prop, i) == ASI_SUCCESS) {
                    if (prop.CameraID == target_id || i == target_id) {
                        camera_index_ = i;
                        break;
                    }
                }
            }
        } catch (...) {
            camera_index_ = 0;
        }
    }

    if (p_ASIGetCameraProperty(&camera_info_, camera_index_) != ASI_SUCCESS) {
        return core::Result<CameraCaps>::err(core::ErrorCode::NotFound, "Failed to get camera property for index: " + std::to_string(camera_index_));
    }

    camera_id_ = camera_info_.CameraID;
    if (p_ASIOpenCamera(camera_id_) != ASI_SUCCESS) {
        return core::Result<CameraCaps>::err(core::ErrorCode::HardwareError, "ASIOpenCamera failed for ID: " + std::to_string(camera_id_));
    }

    if (p_ASIInitCamera(camera_id_) != ASI_SUCCESS) {
        p_ASICloseCamera(camera_id_);
        return core::Result<CameraCaps>::err(core::ErrorCode::HardwareError, "ASIInitCamera failed for ID: " + std::to_string(camera_id_));
    }

    is_open_ = true;
    is_disconnected_ = false;

    // Populate Caps
    caps_.model = camera_info_.Name;
    caps_.serial = "ZWO-" + std::to_string(camera_id_);
    caps_.driver = "zwo";
    if (p_ASIGetSDKVersion) {
        caps_.sdk_version = p_ASIGetSDKVersion();
    } else {
        caps_.sdk_version = "ZWO ASI SDK";
    }
    caps_.max_width = static_cast<int>(camera_info_.MaxWidth);
    caps_.max_height = static_cast<int>(camera_info_.MaxHeight);
    caps_.has_cooler = (camera_info_.IsCoolerCam == ASI_TRUE);
    caps_.is_color = (camera_info_.IsColorCam == ASI_TRUE);
    caps_.bayer = caps_.is_color ? static_cast<core::BayerPattern>(camera_info_.BayerPattern + 1) : core::BayerPattern::None;

    caps_.capabilities.can_control_exposure = true;
    caps_.capabilities.can_control_gain = true;
    caps_.capabilities.can_control_wb = caps_.is_color;
    caps_.capabilities.can_control_roi = true;
    caps_.capabilities.can_control_pixel_format = true;
    caps_.capabilities.has_hardware_exposure = true;
    caps_.capabilities.has_hardware_gain = true;
    caps_.capabilities.has_software_fallback = false;
    caps_.capabilities.can_auto_exposure = true;
    caps_.capabilities.can_auto_gain = true;
    caps_.capabilities.can_crop_dslr_aspect = false;

    // Query exact ASI_WB_R / ASI_WB_B hardware bounds if supported by SDK
    wb_r_min_ = 1; wb_r_max_ = 99;
    wb_b_min_ = 1; wb_b_max_ = 99;
    if (caps_.is_color && p_ASIGetNumOfControls && p_ASIGetControlCaps) {
        int num_ctrl = 0;
        if (p_ASIGetNumOfControls(camera_id_, &num_ctrl) == ASI_SUCCESS && num_ctrl > 0) {
            for (int c = 0; c < num_ctrl; ++c) {
                ASI_CONTROL_CAPS cc{};
                if (p_ASIGetControlCaps(camera_id_, c, &cc) == ASI_SUCCESS && cc.MaxValue > cc.MinValue) {
                    if (cc.ControlType == ASI_WB_R) {
                        wb_r_min_ = cc.MinValue;
                        wb_r_max_ = cc.MaxValue;
                    } else if (cc.ControlType == ASI_WB_B) {
                        wb_b_min_ = cc.MinValue;
                        wb_b_max_ = cc.MaxValue;
                    }
                }
            }
        }
    }

    // Initial default settings
    active_settings_.exposure_us = 100000;
    active_settings_.gain = 100.0;
    active_settings_.binning = 1;
    active_settings_.bit_depth = 16;

    // Apply baseline RAW16 format
    p_ASISetROIFormat(camera_id_, caps_.max_width, caps_.max_height, 1, ASI_IMG_RAW16);
    p_ASISetControlValue(camera_id_, ASI_EXPOSURE, 100000, ASI_FALSE);
    p_ASISetControlValue(camera_id_, ASI_GAIN, 100, ASI_FALSE);

    SABIT_LOG_INFO("Successfully opened ZWO Camera: ", caps_.model, " (ID: ", camera_id_, ")");
    return caps_;
}

void ZwoCamera::close() {
    stop();
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (is_open_) {
        if (p_ASICloseCamera && camera_id_ >= 0) {
            p_ASICloseCamera(camera_id_);
        }
        is_open_ = false;
        camera_id_ = -1;
    }
}

CameraCaps ZwoCamera::caps() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return caps_;
}

CameraStatus ZwoCamera::status() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    CameraStatus s;
    s.is_connected = is_open_ && !is_disconnected_.load();
    s.is_streaming = is_streaming_.load();
    s.actual_fps = actual_fps_;
    s.frames_captured = frames_captured_;
    s.frames_dropped_hw = frames_dropped_hw_;
    s.sensor_temp_c = sensor_temp_c_;
    return s;
}

core::Result<CameraSettings> ZwoCamera::apply(const CameraSettings& settings) {
    if (!is_open_) {
        return core::Result<CameraSettings>::err(core::ErrorCode::InvalidState, "Camera is not open");
    }

    if (is_streaming_.load()) {
        // Enqueue command to be executed in camera thread with coalescing (non-blocking UI)
        std::lock_guard<std::mutex> lock(cmd_mutex_);
        if (settings.auto_exposure.has_value()) active_settings_.auto_exposure = settings.auto_exposure;
        if (settings.exposure_us.has_value()) active_settings_.exposure_us = std::clamp<int64_t>(*settings.exposure_us, 32, 2147000000LL);
        if (settings.auto_gain.has_value()) active_settings_.auto_gain = settings.auto_gain;
        if (settings.gain.has_value()) active_settings_.gain = std::clamp(*settings.gain, 0.0, 600.0);
        if (settings.wb_red.has_value()) active_settings_.wb_red = settings.wb_red;
        if (settings.wb_blue.has_value()) active_settings_.wb_blue = settings.wb_blue;
        if (settings.binning.has_value()) active_settings_.binning = settings.binning;
        if (settings.bit_depth.has_value()) active_settings_.bit_depth = settings.bit_depth;
        if (settings.cooler.has_value()) active_settings_.cooler = settings.cooler;

        while (!cmd_queue_.empty()) {
            auto stale = std::move(cmd_queue_.front());
            cmd_queue_.pop();
            if (stale.promise) {
                stale.promise->set_value(core::Result<CameraSettings>::ok(active_settings_));
            }
        }
        cmd_queue_.push(Command{active_settings_, nullptr});
        return core::Result<CameraSettings>::ok(active_settings_);
    } else {
        std::lock_guard<std::mutex> lock(state_mutex_);
        return execute_apply_hardware(settings);
    }
}

core::Result<CameraSettings> ZwoCamera::execute_apply_hardware(const CameraSettings& req) {
    if (!is_open_ || camera_id_ < 0) {
        return core::Result<CameraSettings>::err(core::ErrorCode::InvalidState, "Hardware unavailable");
    }

    // 1. Exposure (Windows long is 32-bit signed: clamp <= 2147s to prevent overflow)
    ASI_BOOL exp_auto = (req.auto_exposure.value_or(active_settings_.auto_exposure.value_or(false))) ? ASI_TRUE : ASI_FALSE;
    if (req.exposure_us.has_value() || req.auto_exposure.has_value()) {
        int64_t exp = req.exposure_us.value_or(active_settings_.exposure_us.value_or(100000));
        if (exp < 32 || exp > 3600000000LL) {
            return core::Result<CameraSettings>::err(core::ErrorCode::OutOfRange, "Exposure out of valid range");
        }
        long exp_clamped = static_cast<long>(std::min<int64_t>(exp, 2147000000LL));
        p_ASISetControlValue(camera_id_, ASI_EXPOSURE, exp_clamped, exp_auto);
    }

    // 2. Gain
    ASI_BOOL gain_auto = (req.auto_gain.value_or(active_settings_.auto_gain.value_or(false))) ? ASI_TRUE : ASI_FALSE;
    if (req.gain.has_value() || req.auto_gain.has_value()) {
        double g = req.gain.value_or(active_settings_.gain.value_or(100.0));
        if (g < 0.0 || g > 600.0) {
            return core::Result<CameraSettings>::err(core::ErrorCode::OutOfRange, "Gain out of range [0, 600]");
        }
        p_ASISetControlValue(camera_id_, ASI_GAIN, static_cast<long>(g), gain_auto);
    }

    // 2b. White Balance (Red & Blue) - map UI 0..100 safely into hardware bounds (default 1..99)
    if (req.wb_red.has_value()) {
        const double pct = std::clamp(static_cast<double>(*req.wb_red), 0.0, 100.0) / 100.0;
        const long hw_r = std::clamp<long>(
            static_cast<long>(std::lround(static_cast<double>(wb_r_min_) + pct * static_cast<double>(wb_r_max_ - wb_r_min_))),
            wb_r_min_, wb_r_max_);
        p_ASISetControlValue(camera_id_, ASI_WB_R, hw_r, ASI_FALSE);
    }
    if (req.wb_blue.has_value()) {
        const double pct = std::clamp(static_cast<double>(*req.wb_blue), 0.0, 100.0) / 100.0;
        const long hw_b = std::clamp<long>(
            static_cast<long>(std::lround(static_cast<double>(wb_b_min_) + pct * static_cast<double>(wb_b_max_ - wb_b_min_))),
            wb_b_min_, wb_b_max_);
        p_ASISetControlValue(camera_id_, ASI_WB_B, hw_b, ASI_FALSE);
    }

    // 3. Binning & Bit depth (align width%8==0, height%2==0; pause video mode around SetROIFormat)
    int bin = std::max(1, req.binning.value_or(active_settings_.binning.value_or(1)));
    int bd = req.bit_depth.value_or(active_settings_.bit_depth.value_or(16));
    ASI_IMG_TYPE img_type = (bd == 8) ? ASI_IMG_RAW8 : ASI_IMG_RAW16;

    int cur_w = 0, cur_h = 0, cur_bin = 1;
    ASI_IMG_TYPE cur_type = ASI_IMG_RAW16;
    p_ASIGetROIFormat(camera_id_, &cur_w, &cur_h, &cur_bin, &cur_type);

    int target_w = std::max(8, (caps_.max_width / bin) & ~7);
    int target_h = std::max(2, (caps_.max_height / bin) & ~1);
    if (target_w != cur_w || target_h != cur_h || bin != cur_bin || img_type != cur_type) {
        const bool was_streaming = is_streaming_.load();
        if (was_streaming) p_ASIStopVideoCapture(camera_id_);
        p_ASISetROIFormat(camera_id_, target_w, target_h, bin, img_type);
        if (was_streaming) p_ASIStartVideoCapture(camera_id_);
    }

    // 4. Cooler
    if (caps_.has_cooler && req.cooler.has_value()) {
        const auto& c = *req.cooler;
        p_ASISetControlValue(camera_id_, ASI_COOLER_ON, c.enabled ? ASI_TRUE : ASI_FALSE, ASI_FALSE);
        if (c.enabled && c.target_c.has_value()) {
            p_ASISetControlValue(camera_id_, ASI_TARGET_TEMP, static_cast<long>(*c.target_c), ASI_FALSE);
        }
    }

    // Readback verification (FR-04)
    long exp_read = 0, gain_read = 0;
    ASI_BOOL b_auto = ASI_FALSE;
    p_ASIGetControlValue(camera_id_, ASI_EXPOSURE, &exp_read, &b_auto);
    p_ASIGetControlValue(camera_id_, ASI_GAIN, &gain_read, &b_auto);

    p_ASIGetROIFormat(camera_id_, &cur_w, &cur_h, &cur_bin, &cur_type);

    // Preserve non-readback settings (auto_exposure, auto_gain, wb_red, wb_blue, cooler)
    CameraSettings applied = active_settings_;
    applied.exposure_us = exp_read;
    applied.gain = static_cast<double>(gain_read);
    applied.binning = cur_bin;
    applied.bit_depth = (cur_type == ASI_IMG_RAW8 || cur_type == ASI_IMG_Y8) ? 8 : 16;
    if (req.auto_exposure.has_value()) applied.auto_exposure = req.auto_exposure;
    if (req.auto_gain.has_value()) applied.auto_gain = req.auto_gain;
    if (req.wb_red.has_value()) applied.wb_red = req.wb_red;
    if (req.wb_blue.has_value()) applied.wb_blue = req.wb_blue;
    if (req.cooler.has_value()) applied.cooler = req.cooler;
    active_settings_ = applied;

    return applied;
}

core::Result<void> ZwoCamera::start(FrameCallback on_frame) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!is_open_) {
        return core::Result<void>::err(core::ErrorCode::InvalidState, "Camera is not open");
    }
    if (is_streaming_.load()) {
        return core::Result<void>::err(core::ErrorCode::InvalidState, "Streaming already active");
    }
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }

    frame_callback_ = std::move(on_frame);
    is_streaming_.store(true);
    is_disconnected_.store(false);

    worker_thread_ = std::thread(&ZwoCamera::camera_worker_loop, this);
    return core::Result<void>::ok();
}

void ZwoCamera::stop() {
    is_streaming_.store(false);
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
}

bool ZwoCamera::try_reconnect() {
    // Exponential backoff: 1, 2, 4, 8 seconds (interruptible in 50ms slices)
    int delays_sec[] = {1, 2, 4, 8, 8};
    for (int attempt = 0; attempt < 5; ++attempt) {
        SABIT_LOG_INFO("[ZWO Reconnect] Attempt ", attempt + 1, " after ", delays_sec[attempt], "s...");
        const int slices = delays_sec[attempt] * 20;
        for (int s = 0; s < slices; ++s) {
            if (!is_streaming_.load()) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }

        if (!is_streaming_.load()) return false;

        int n = p_ASIGetNumOfConnectedCameras();
        if (n > 0) {
            if (p_ASIOpenCamera(camera_id_) == ASI_SUCCESS && p_ASIInitCamera(camera_id_) == ASI_SUCCESS) {
                // Reapply last active settings safely under cmd_mutex_
                {
                    std::lock_guard<std::mutex> clk(cmd_mutex_);
                    CameraSettings saved = active_settings_;
                    execute_apply_hardware(saved);
                }
                p_ASIStartVideoCapture(camera_id_);
                is_disconnected_.store(false);
                SABIT_LOG_INFO("[ZWO Reconnect] Successfully reconnected to camera ID: ", camera_id_);
                return true;
            }
        }
    }
    return false;
}

void ZwoCamera::camera_worker_loop() {
    if (p_ASIStartVideoCapture(camera_id_) != ASI_SUCCESS) {
        SABIT_LOG_ERROR("Failed to start video capture on ZWO camera");
        is_streaming_.store(false);
        return;
    }

    uint64_t seq = 0;
    auto last_fps_time = std::chrono::steady_clock::now();
    uint64_t frames_in_second = 0;
    std::vector<uint8_t> capture_buf;

    while (is_streaming_.load()) {
        // 1. Process CMDQ queue
        {
            std::lock_guard<std::mutex> lock(cmd_mutex_);
            while (!cmd_queue_.empty()) {
                auto cmd = std::move(cmd_queue_.front());
                cmd_queue_.pop();

                auto res = execute_apply_hardware(cmd.settings);
                if (cmd.promise) {
                    cmd.promise->set_value(res);
                }
            }
        }

        // 2. Query ROI format to know buffer size (guard errors & zero dimensions)
        int w = 0, h = 0, bin = 1;
        ASI_IMG_TYPE img_type = ASI_IMG_RAW16;
        if (p_ASIGetROIFormat(camera_id_, &w, &h, &bin, &img_type) != ASI_SUCCESS || w <= 0 || h <= 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }

        const int bytes_per_pixel = (img_type == ASI_IMG_RAW8 || img_type == ASI_IMG_Y8) ? 1
                                  : (img_type == ASI_IMG_RGB24) ? 3 : 2;
        const size_t req_bytes = static_cast<size_t>(w) * static_cast<size_t>(h) * static_cast<size_t>(bytes_per_pixel);
        if (req_bytes == 0 || req_bytes > 512ULL * 1024ULL * 1024ULL) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        if (capture_buf.size() < req_bytes) {
            capture_buf.resize(req_bytes);
        }

        // 3. Capture into reusable buffer (avoids 250-600 MB/s alloc thrashing during long exposures!)
        ASI_ERROR_CODE err = p_ASIGetVideoData(
            camera_id_,
            capture_buf.data(),
            static_cast<long>(req_bytes),
            200 // timeout in ms
        );

        if (err == ASI_SUCCESS) {
            const int out_ch = (img_type == ASI_IMG_RGB24) ? 3 : 1;
            core::Frame frame = core::Frame::create_allocated(w, h, out_ch, 16);
            if (!frame.is_valid()) continue;
            frame.seq = ++seq;
            frame.binning = bin;
            frame.bayer = (bin > 1 || out_ch == 3 || !caps_.is_color) ? core::BayerPattern::None : caps_.bayer;

            uint16_t* dst = frame.pixels.get();
            const size_t plane_px = static_cast<size_t>(w) * static_cast<size_t>(h);
            if (img_type == ASI_IMG_RAW8 || img_type == ASI_IMG_Y8) {
                for (size_t i = 0; i < plane_px; ++i) {
                    uint16_t v = capture_buf[i];
                    dst[i] = static_cast<uint16_t>((v << 8) | v);
                }
            } else if (img_type == ASI_IMG_RGB24) {
                // ZWO ASI_IMG_RGB24 is BGR24 -> convert to RGB 16-bit
                for (size_t i = 0; i < plane_px; ++i) {
                    uint16_t b = capture_buf[i * 3 + 0];
                    uint16_t g = capture_buf[i * 3 + 1];
                    uint16_t r = capture_buf[i * 3 + 2];
                    dst[i * 3 + 0] = static_cast<uint16_t>((r << 8) | r);
                    dst[i * 3 + 1] = static_cast<uint16_t>((g << 8) | g);
                    dst[i * 3 + 2] = static_cast<uint16_t>((b << 8) | b);
                }
            } else {
                std::memcpy(dst, capture_buf.data(), plane_px * sizeof(uint16_t));
            }
            // Read temperature periodically
            long temp_raw = 0;
            ASI_BOOL b_dummy = ASI_FALSE;
            if (p_ASIGetControlValue(camera_id_, ASI_TEMPERATURE, &temp_raw, &b_dummy) == ASI_SUCCESS) {
                sensor_temp_c_ = temp_raw / 10.0;
            }
            frame.sensor_temp_c = sensor_temp_c_;
            {
                std::lock_guard<std::mutex> clk(cmd_mutex_);
                frame.exposure_us = active_settings_.exposure_us.value_or(100000);
                frame.gain = active_settings_.gain.value_or(100.0);
            }
            frame.binning = bin;
            frame.timestamp_utc = core::Clock::now_utc();
            frame.clock_sync = core::Clock::get_sync();

            ++frames_captured_;
            ++frames_in_second;

            auto now = std::chrono::steady_clock::now();
            auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_fps_time).count();
            if (elapsed >= 1000) {
                actual_fps_ = (static_cast<double>(frames_in_second) * 1000.0) / elapsed;
                frames_in_second = 0;
                last_fps_time = now;
            }

            if (frame_callback_) {
                frame_callback_(frame);
            }
        } else if (err == ASI_ERROR_CAMERA_REMOVED || err == ASI_ERROR_CAMERA_CLOSED) {
            SABIT_LOG_ERROR("ZWO Camera disconnected! (Error: ", static_cast<int>(err), ")");
            is_disconnected_.store(true);
            if (on_disconnected_) {
                on_disconnected_();
            }

            if (auto_reconnect_) {
                if (!try_reconnect()) {
                    is_streaming_.store(false);
                    break;
                }
            } else {
                is_streaming_.store(false);
                break;
            }
        } else {
            // Drop or timeout
            int dropped = 0;
            if (p_ASIGetDroppedFrames(camera_id_, &dropped) == ASI_SUCCESS) {
                frames_dropped_hw_ = dropped;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

    p_ASIStopVideoCapture(camera_id_);
}

} // namespace sabit::camera
