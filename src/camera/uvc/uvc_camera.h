#ifndef SABIT_CAMERA_UVC_CAMERA_H
#define SABIT_CAMERA_UVC_CAMERA_H

#include <thread>
#include <atomic>
#include <mutex>
#include <queue>
#include <functional>
#include <future>
#include <string>
#include <vector>
#include "src/camera/icamera.h"

// Forward declaration of Windows / Media Foundation structures
struct IMFMediaSource;
struct IMFSourceReader;

namespace sabit::camera {

class UvcCamera : public ICamera {
public:
    UvcCamera();
    ~UvcCamera() override;

    core::Result<CameraCaps> open(const CameraId& id) override;
    void close() override;

    [[nodiscard]] CameraCaps caps() const override;
    [[nodiscard]] CameraStatus status() const override;

    core::Result<CameraSettings> apply(const CameraSettings& settings) override;

    core::Result<void> start(FrameCallback on_frame) override;
    void stop() override;

    void set_disconnected_callback(std::function<void()> cb) { on_disconnected_ = std::move(cb); }
    void set_auto_reconnect(bool enable) { auto_reconnect_ = enable; }
    void set_crop_dslr_pillarbox(bool enable) { crop_dslr_pillarbox_ = enable; }
    [[nodiscard]] bool is_crop_dslr_pillarbox() const noexcept { return crop_dslr_pillarbox_; }

    static std::vector<CameraId> enumerate_cameras();

    // Pure helpers for HDMI/UVC capability detection and automatic resolution fallback (unit-testable)
    [[nodiscard]] static std::vector<VideoMode> deduplicate_modes(const std::vector<VideoMode>& raw_modes);
    [[nodiscard]] static std::vector<VideoMode> build_resolution_fallback_order(
        const std::vector<VideoMode>& native_modes,
        int preferred_w = 0,
        int preferred_h = 0,
        double preferred_fps = 0.0
    );

private:
    struct Command {
        CameraSettings settings;
        bool has_mode_request{false};
        std::shared_ptr<std::promise<core::Result<CameraSettings>>> promise;
    };

    void worker_loop();
    core::Result<CameraSettings> execute_apply_hardware(const CameraSettings& req, bool apply_mode = false);
    bool enumerate_native_modes(IMFSourceReader* pReader, std::vector<VideoMode>& out_raw_modes);
    bool negotiate_media_type(
        IMFSourceReader* pReader,
        const std::vector<VideoMode>& fallback_order,
        int requested_w,
        int requested_h,
        bool& out_fallback_used
    );
    bool read_current_media_type(IMFSourceReader* pReader);
    void update_caps_from_active_mode();
    bool try_reconnect();
    void release_mf_resources();

    int device_index_{-1};
    std::string device_name_;
    std::string device_sym_link_;

    // Media Foundation pointers stored as void* to keep header clean
    void* mf_source_{nullptr};        // IMFMediaSource*
    void* mf_reader_{nullptr};        // IMFSourceReader*
    bool com_owned_{false};
    bool mf_started_{false};
    int video_format_{0};             // 0=Auto, 1=RGB32, 2=RGB24, 3=YUY2, 4=NV12
    int default_stride_{0};
    bool hw_exp_supported_{false};
    bool hw_gain_supported_{false};
    bool crop_dslr_pillarbox_{false};

    // Detected native modes & separate source vs capture dimensions
    std::vector<VideoMode> raw_native_modes_;
    int source_width_{0};
    int source_height_{0};
    double source_fps_{0.0};
    std::string source_pixel_format_;
    int capture_width_{0};
    int capture_height_{0};
    bool resolution_fallback_used_{false};

    CameraCaps caps_{};
    CameraSettings active_settings_{};
    bool is_open_{false};
    std::atomic<bool> is_streaming_{false};
    std::atomic<bool> is_disconnected_{false};
    bool auto_reconnect_{true};

    // Threading & CMDQ
    std::thread worker_thread_;
    std::queue<Command> cmd_queue_;
    std::mutex cmd_mutex_;
    mutable std::mutex state_mutex_;
    FrameCallback frame_callback_;
    std::function<void()> on_disconnected_;

    // Metrics
    uint64_t frames_captured_{0};
    uint64_t frames_dropped_hw_{0};
    double actual_fps_{0.0};
};

} // namespace sabit::camera

#endif // SABIT_CAMERA_UVC_CAMERA_H
