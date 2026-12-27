#ifndef SABIT_IMAGING_STRETCH_H
#define SABIT_IMAGING_STRETCH_H

#include <vector>
#include <array>
#include <cstdint>
#include <memory>
#include "src/core/frame.h"

namespace sabit::imaging {

enum class AutoStretchMode {
    StfHilal = 0,        // Median + MAD Screen Transfer Function (MTF) tuned for twilight/hilal
    StfAggressive = 1,   // High-contrast STF for daylight / ultra-thin young lunar crescent
    PercentileLinear = 2 // Classic 0.2%..99.8% linear percentile stretch
};

struct Histogram {
    std::vector<uint32_t> bins65k;       // Full 16-bit resolution
    std::array<uint32_t, 256> bins256;   // 256-bin luminance/combined for UI graph (>= 5 Hz)
    std::array<uint32_t, 256> bins256_r; // 256-bin Red channel
    std::array<uint32_t, 256> bins256_g; // 256-bin Green channel
    std::array<uint32_t, 256> bins256_b; // 256-bin Blue channel
    uint16_t min_val{0};
    uint16_t max_val{65535};
    double mean_val{0.0};
    double stddev_val{0.0};
    uint16_t median_val{0};
    double mad_val{0.0};                 // Median Absolute Deviation (robust sky noise estimator)
    uint64_t total_pixels{0};
    bool is_color{false};                // True for 3-channel RGB frames, false for Mono
    std::array<float, 3> channel_peak_pct{0.0f, 0.0f, 0.0f}; // Modal peak position (0..100%) per channel
    std::array<float, 3> channel_clip_pct{0.0f, 0.0f, 0.0f}; // Saturated (>=65280) pixel percentage per channel
};

struct StretchConfig {
    bool stretch_enabled{true};
    bool auto_stretch{false};
    AutoStretchMode auto_stretch_mode{AutoStretchMode::StfHilal};
    bool unlinked_rgb{true};    // Per-channel RGB STF to neutralize colored twilight sky cast
    float black_point{0.0f};    // 0..65535 ADU
    float white_point{65535.0f};
    float gamma{1.0f};          // gamma exponent (> 1.0 brightens midtones)
    float exp_gain_shift{0.0f}; // EV shift (-5.0 to +5.0, multiplier = 2^shift)

    // Auto stretch parameters
    float auto_black_percentile{0.002f}; // 0.2% lowest (PercentileLinear mode / lower bound)
    float auto_white_percentile{0.998f}; // 99.8% highest (PercentileLinear mode / upper bound)
    float ema_alpha{0.18f};              // Temporal smoothing parameter (TC-022 anti-flicker)

    // Optional visual enhancements & SharpCap-style preprocessing (preview)
    bool clahe_enabled{false};
    float clahe_clip_limit{2.0f};        // 1.0..4.0 (gentle default for low-contrast hilal)
    int clahe_tiles_x{8};
    int clahe_tiles_y{8};

    bool sharpen_enabled{false};
    float sharpen_strength{0.65f};
    float sharpen_threshold{6.0f};       // Noise gate (8-bit units) to avoid amplifying sky grain

    bool invert_enabled{false};

    // SharpCap Reference Image 2 Preprocessing & Image Controls
    bool timestamp_frames{false};
    int banding_suppression{0};          // 0..100
    bool planet_stabilization{false};
    int background_subtraction{0};       // 0=Off, 1=Simple, 2=Blended, 3=2D Linear Plane, 4=Twilight 2D Quadratic Sky-Flat
    bool remove_satellite_trails{false};
    int flip_mode{0};                    // 0=None, 1=Horizontal, 2=Vertical, 3=Both
    bool mask_over_exposed{false};
    bool ca_reduction{false};
};

class ImageStretcher {
public:
    struct ChannelStretch {
        float bp{0.0f};
        float wp{65535.0f};
        float mtf_m{0.5f};   // 0.5 == linear identity
        bool use_mtf{false};
    };

    struct TemporalState {
        float smooth_black{0.0f};
        float smooth_white{65535.0f};
        float smooth_gamma{1.0f};
        std::array<ChannelStretch, 3> smooth_ch{};
        bool smooth_initialized{false};
        AutoStretchMode last_auto_mode{AutoStretchMode::StfHilal};
        bool last_unlinked_rgb{true};
        bool last_unlinked_active{false};
        float ref_centroid_x{-1.0f};
        float ref_centroid_y{-1.0f};
        int last_stab_w{0};
        int last_stab_h{0};
    };

    explicit ImageStretcher(StretchConfig config = {});
    ~ImageStretcher() = default;

    void set_config(const StretchConfig& config);
    [[nodiscard]] StretchConfig config() const noexcept { return config_; }
    [[nodiscard]] uint64_t generation() const noexcept { return config_generation_; }
    [[nodiscard]] TemporalState get_temporal_state() const noexcept;
    void set_temporal_state(const TemporalState& st) noexcept;

    void reset_temporal_smoothing();

    [[nodiscard]] float effective_black_norm() const noexcept {
        if (!config_.stretch_enabled) return 0.0f;
        float bp = config_.auto_stretch ? smooth_black_ : config_.black_point;
        return bp / 65535.0f;
    }
    [[nodiscard]] float effective_white_norm() const noexcept {
        if (!config_.stretch_enabled) return 1.0f;
        float wp = config_.auto_stretch ? smooth_white_ : config_.white_point;
        return wp / 65535.0f;
    }
    [[nodiscard]] float effective_gamma() const noexcept {
        if (!config_.stretch_enabled) return 1.0f;
        return config_.auto_stretch ? smooth_gamma_ : config_.gamma;
    }
    [[nodiscard]] bool is_unlinked_active() const noexcept {
        return last_unlinked_active_;
    }
    [[nodiscard]] std::array<float, 3> effective_black_norm_rgb() const noexcept {
        if (!config_.stretch_enabled) return {0.0f, 0.0f, 0.0f};
        if (last_unlinked_active_) {
            return {smooth_ch_[0].bp / 65535.0f, smooth_ch_[1].bp / 65535.0f, smooth_ch_[2].bp / 65535.0f};
        }
        const float b = effective_black_norm();
        return {b, b, b};
    }
    [[nodiscard]] std::array<float, 3> effective_white_norm_rgb() const noexcept {
        if (!config_.stretch_enabled) return {1.0f, 1.0f, 1.0f};
        if (last_unlinked_active_) {
            return {smooth_ch_[0].wp / 65535.0f, smooth_ch_[1].wp / 65535.0f, smooth_ch_[2].wp / 65535.0f};
        }
        const float w = effective_white_norm();
        return {w, w, w};
    }

    /**
     * PixInsight / Siril Midtone Transfer Function:
     * Maps x in [0,1] -> [0,1] with mtf(m, m) = 0.5.
     */
    static float eval_mtf(float x, float midtone) noexcept;

    /**
     * Solve midtone parameter m such that eval_mtf(x, m) == target_y.
     */
    static float solve_mtf_midtone(float x, float target_y) noexcept;

    /**
     * Compute 65k and 256-bin histograms + median & MAD from 16-bit frame or raw buffer.
     */
    static Histogram compute_histogram(const core::Frame& frame);
    static Histogram compute_histogram(const uint16_t* px, int w, int h, int channels);

    /**
     * Apply geometric flip (1=H, 2=V, 3=Both) in-place to a 16-bit frame.
     */
    static void apply_flip_16bit(core::Frame& frame, int flip_mode);

    /**
     * Convert 16-bit frame to 8-bit preview frame (LatestSlot consumer).
     * Applies stretch (manual or auto STF/EMA), pre-8bit 10-bit CLAHE, noise-gated
     * Gaussian Unsharp Mask, Invert, Over-Exposure Mask, and Flip.
     * Optionally outputs 16-bit processed frame into out_proc16 (leave nullptr to keep
     * scientific FITS/TIFF 16-bit frames strictly non-destructive!).
     */
    std::vector<uint8_t> convert_to_preview_8bit(
        const core::Frame& frame,
        Histogram* out_hist = nullptr,
        core::Frame* out_proc16 = nullptr
    );

private:
    struct ChannelStats {
        float median{0.0f};
        float mad{0.0f};
        float p_low{0.0f};
        float p_high{65535.0f};
    };

    ChannelStats compute_channel_stats_16bit(const uint16_t* src, int w, int h, int ch, int target_ch) const;
    ChannelStretch solve_stf_from_stats(const ChannelStats& st) const;
    void update_auto_points(const Histogram& hist, const uint16_t* src, int w, int h, int ch);
    void apply_background_subtraction_2d(std::vector<uint16_t>& work16, int w, int h, int ch, bool quadratic) const;
    void apply_clahe_10bit(uint16_t* lum10, int w, int h) const;
    void apply_sharpen(uint8_t* img, int w, int h, int channels = 1) const;

    StretchConfig config_;
    uint64_t config_generation_{0};
    float smooth_black_{0.0f};
    float smooth_white_{65535.0f};
    float smooth_gamma_{1.0f};
    std::array<ChannelStretch, 3> smooth_ch_{};
    bool smooth_initialized_{false};
    AutoStretchMode last_auto_mode_{AutoStretchMode::StfHilal};
    bool last_unlinked_rgb_{true};
    bool last_unlinked_active_{false};
    float ref_centroid_x_{-1.0f};
    float ref_centroid_y_{-1.0f};
    int last_stab_w_{0};
    int last_stab_h_{0};
};

} // namespace sabit::imaging

#endif // SABIT_IMAGING_STRETCH_H
