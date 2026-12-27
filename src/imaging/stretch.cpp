#include "src/imaging/stretch.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>

namespace sabit::imaging {

namespace {

// Solve small NxN linear system A*x = b via Gaussian elimination with partial pivoting.
bool solve_linear_system(std::vector<std::vector<double>>& a, std::vector<double>& b, std::vector<double>& x) {
    const size_t n = b.size();
    x.assign(n, 0.0);
    for (size_t col = 0; col < n; ++col) {
        size_t pivot = col;
        double max_abs = std::abs(a[col][col]);
        for (size_t row = col + 1; row < n; ++row) {
            double v = std::abs(a[row][col]);
            if (v > max_abs) {
                max_abs = v;
                pivot = row;
            }
        }
        if (max_abs < 1e-12) return false;
        if (pivot != col) {
            std::swap(a[col], a[pivot]);
            std::swap(b[col], b[pivot]);
        }
        const double diag = a[col][col];
        for (size_t row = col + 1; row < n; ++row) {
            const double factor = a[row][col] / diag;
            if (factor == 0.0) continue;
            for (size_t k = col; k < n; ++k) {
                a[row][k] -= factor * a[col][k];
            }
            b[row] -= factor * b[col];
        }
    }
    for (int i = static_cast<int>(n) - 1; i >= 0; --i) {
        double sum = b[i];
        for (size_t k = static_cast<size_t>(i) + 1; k < n; ++k) {
            sum -= a[i][k] * x[k];
        }
        x[i] = sum / a[i][i];
    }
    return true;
}

} // namespace

ImageStretcher::ImageStretcher(StretchConfig config) : config_(config) {}

void ImageStretcher::set_config(const StretchConfig& config) {
    if (config.auto_stretch != config_.auto_stretch ||
        config.auto_stretch_mode != config_.auto_stretch_mode ||
        config.unlinked_rgb != config_.unlinked_rgb) {
        smooth_initialized_ = false;
    }
    config_ = config;
    ++config_generation_;
}

void ImageStretcher::reset_temporal_smoothing() {
    smooth_initialized_ = false;
    smooth_black_ = 0.0f;
    smooth_white_ = 65535.0f;
    smooth_gamma_ = 1.0f;
    ref_centroid_x_ = -1.0f;
    ref_centroid_y_ = -1.0f;
    ++config_generation_;
}

ImageStretcher::TemporalState ImageStretcher::get_temporal_state() const noexcept {
    TemporalState st{};
    st.smooth_black = smooth_black_;
    st.smooth_white = smooth_white_;
    st.smooth_gamma = smooth_gamma_;
    st.smooth_ch = smooth_ch_;
    st.smooth_initialized = smooth_initialized_;
    st.last_auto_mode = last_auto_mode_;
    st.last_unlinked_rgb = last_unlinked_rgb_;
    st.last_unlinked_active = last_unlinked_active_;
    st.ref_centroid_x = ref_centroid_x_;
    st.ref_centroid_y = ref_centroid_y_;
    st.last_stab_w = last_stab_w_;
    st.last_stab_h = last_stab_h_;
    return st;
}

void ImageStretcher::set_temporal_state(const TemporalState& st) noexcept {
    smooth_black_ = st.smooth_black;
    smooth_white_ = st.smooth_white;
    smooth_gamma_ = st.smooth_gamma;
    smooth_ch_ = st.smooth_ch;
    smooth_initialized_ = st.smooth_initialized;
    last_auto_mode_ = st.last_auto_mode;
    last_unlinked_rgb_ = st.last_unlinked_rgb;
    last_unlinked_active_ = st.last_unlinked_active;
    ref_centroid_x_ = st.ref_centroid_x;
    ref_centroid_y_ = st.ref_centroid_y;
    last_stab_w_ = st.last_stab_w;
    last_stab_h_ = st.last_stab_h;
}

float ImageStretcher::eval_mtf(float x, float m) noexcept {
    if (x <= 0.0f) return 0.0f;
    if (x >= 1.0f) return 1.0f;
    m = std::clamp(m, 0.0005f, 0.9995f);
    if (std::abs(m - 0.5f) < 1e-4f) return x;
    const float num = (m - 1.0f) * x;
    const float den = (2.0f * m - 1.0f) * x - m;
    if (std::abs(den) < 1e-7f) return x;
    return std::clamp(num / den, 0.0f, 1.0f);
}

float ImageStretcher::solve_mtf_midtone(float x, float target_y) noexcept {
    x = std::clamp(x, 0.0005f, 0.9995f);
    target_y = std::clamp(target_y, 0.01f, 0.99f);
    // From y = (m-1)*x / ((2m-1)*x - m) => m = x*(y - 1) / (2*x*y - x - y)
    const float num = x * (target_y - 1.0f);
    const float den = 2.0f * x * target_y - x - target_y;
    if (std::abs(den) < 1e-7f) return 0.5f;
    return std::clamp(num / den, 0.01f, 0.99f);
}

void ImageStretcher::apply_flip_16bit(core::Frame& frame, int flip_mode) {
    if (!frame.is_valid() || flip_mode <= 0 || frame.width < 2 || frame.height < 2) return;
    const int w = frame.width;
    const int h = frame.height;
    const int ch = std::max(1, frame.channels);
    const size_t count = frame.pixel_count();
    const bool flip_h = (flip_mode == 1 || flip_mode == 3);
    const bool flip_v = (flip_mode == 2 || flip_mode == 3);
    uint16_t* dst16 = frame.pixels.get();
    std::vector<uint16_t> flipped16(count);
    for (int y = 0; y < h; ++y) {
        const int sy = flip_v ? (h - 1 - y) : y;
        for (int x = 0; x < w; ++x) {
            const int sx = flip_h ? (w - 1 - x) : x;
            const size_t dst_i = (static_cast<size_t>(y) * w + x) * ch;
            const size_t src_i = (static_cast<size_t>(sy) * w + sx) * ch;
            for (int c_idx = 0; c_idx < ch; ++c_idx) {
                flipped16[dst_i + c_idx] = dst16[src_i + c_idx];
            }
        }
    }
    std::memcpy(dst16, flipped16.data(), count * sizeof(uint16_t));
}

Histogram ImageStretcher::compute_histogram(const core::Frame& frame) {
    if (!frame.is_valid()) {
        Histogram h;
        h.bins65k.assign(65536, 0);
        h.bins256.fill(0);
        h.bins256_r.fill(0);
        h.bins256_g.fill(0);
        h.bins256_b.fill(0);
        return h;
    }
    return compute_histogram(frame.pixels.get(), frame.width, frame.height, frame.channels);
}

Histogram ImageStretcher::compute_histogram(const uint16_t* px, int width, int height, int channels) {
    Histogram h;
    h.bins65k.assign(65536, 0);
    h.bins256.fill(0);
    h.bins256_r.fill(0);
    h.bins256_g.fill(0);
    h.bins256_b.fill(0);

    if (!px || width <= 0 || height <= 0 || channels <= 0) return h;

    const size_t num_px = static_cast<size_t>(width) * static_cast<size_t>(height);
    const size_t count = num_px * static_cast<size_t>(channels);
    h.total_pixels = count;
    if (count == 0) return h;

    uint16_t min_v = 65535;
    uint16_t max_v = 0;
    double sum = 0.0;
    uint64_t sat_counts[3] = {0, 0, 0};

    if (channels >= 3) {
        const int ch = channels;
        h.is_color = true;
        h.total_pixels = num_px;
        for (size_t p = 0; p < num_px; ++p) {
            const size_t base = p * ch;
            const uint16_t r = px[base + 0];
            const uint16_t g = px[base + 1];
            const uint16_t b = px[base + 2];
            ++h.bins256_r[r >> 8];
            ++h.bins256_g[g >> 8];
            ++h.bins256_b[b >> 8];
            if (r >= 65280u) ++sat_counts[0];
            if (g >= 65280u) ++sat_counts[1];
            if (b >= 65280u) ++sat_counts[2];

            // Compute Rec.601 16-bit luminance so RGB channels don't distort combined stats
            const uint16_t lum = static_cast<uint16_t>(
                (static_cast<uint32_t>(r) * 77u +
                 static_cast<uint32_t>(g) * 150u +
                 static_cast<uint32_t>(b) * 29u) >> 8);
            min_v = std::min(min_v, lum);
            max_v = std::max(max_v, lum);
            sum += lum;
            ++h.bins65k[lum];
            ++h.bins256[lum >> 8];
        }
    } else {
        h.is_color = false;
        for (size_t i = 0; i < count; ++i) {
            const uint16_t val = px[i];
            min_v = std::min(min_v, val);
            max_v = std::max(max_v, val);
            sum += val;
            if (val >= 65280u) ++sat_counts[0];
            ++h.bins65k[val];
            ++h.bins256[val >> 8];
        }
        h.bins256_r = h.bins256;
        h.bins256_g = h.bins256;
        h.bins256_b = h.bins256;
        sat_counts[1] = sat_counts[0];
        sat_counts[2] = sat_counts[0];
    }

    auto find_peak_pct = [](const std::array<uint32_t, 256>& bins) -> float {
        size_t best_i = 0;
        uint32_t best_v = 0;
        for (size_t i = 1; i < 255; ++i) {
            if (bins[i] > best_v) {
                best_v = bins[i];
                best_i = i;
            }
        }
        if (best_v == 0) {
            for (size_t i = 0; i < 256; ++i) {
                if (bins[i] >= best_v) {
                    best_v = bins[i];
                    best_i = i;
                }
            }
        }
        return static_cast<float>(best_i) * (100.0f / 255.0f);
    };

    const double inv_total_pct = 100.0 / static_cast<double>(std::max<uint64_t>(1, h.total_pixels));
    if (h.is_color) {
        h.channel_peak_pct[0] = find_peak_pct(h.bins256_r);
        h.channel_peak_pct[1] = find_peak_pct(h.bins256_g);
        h.channel_peak_pct[2] = find_peak_pct(h.bins256_b);
        for (int c = 0; c < 3; ++c) {
            h.channel_clip_pct[c] = static_cast<float>(static_cast<double>(sat_counts[c]) * inv_total_pct);
        }
    } else {
        const float lp = find_peak_pct(h.bins256);
        const float lc = static_cast<float>(static_cast<double>(sat_counts[0]) * inv_total_pct);
        h.channel_peak_pct = {lp, lp, lp};
        h.channel_clip_pct = {lc, lc, lc};
    }

    h.min_val = min_v;
    h.max_val = max_v;
    h.mean_val = sum / static_cast<double>(h.total_pixels);

    // Compute standard deviation and median from bins65k
    double var_sum = 0.0;
    const uint64_t median_threshold = h.total_pixels / 2;
    uint64_t accum = 0;
    bool found_median = false;

    for (size_t i = 0; i < 65536; ++i) {
        const uint32_t bin_c = h.bins65k[i];
        if (bin_c > 0) {
            const double diff = static_cast<double>(i) - h.mean_val;
            var_sum += bin_c * (diff * diff);

            accum += bin_c;
            if (!found_median && accum >= median_threshold) {
                h.median_val = static_cast<uint16_t>(i);
                found_median = true;
            }
        }
    }

    h.stddev_val = std::sqrt(var_sum / static_cast<double>(h.total_pixels));

    // Compute exact MAD (Median Absolute Deviation) outward from median_val in O(65536)
    const int med = static_cast<int>(h.median_val);
    uint64_t mad_accum = h.bins65k[med];
    int d = 0;
    while (mad_accum < median_threshold && d < 65535) {
        ++d;
        if (med - d >= 0) mad_accum += h.bins65k[med - d];
        if (med + d <= 65535) mad_accum += h.bins65k[med + d];
    }
    h.mad_val = static_cast<double>(d);

    return h;
}

ImageStretcher::ChannelStats ImageStretcher::compute_channel_stats_16bit(
    const uint16_t* src, int w, int h, int ch, int target_ch) const {

    ChannelStats st{};
    const size_t num_px = static_cast<size_t>(w) * static_cast<size_t>(h);
    if (!src || num_px == 0 || target_ch >= ch) return st;

    // Subsample large frames by 2x2 for fast real-time per-channel stats (< 0.4 ms at 1080p)
    const int step = (num_px > 400000) ? 2 : 1;
    std::vector<uint32_t> bins(65536, 0);
    uint64_t total = 0;

    for (int y = 0; y < h; y += step) {
        const size_t row = static_cast<size_t>(y) * w;
        for (int x = 0; x < w; x += step) {
            ++bins[src[(row + x) * ch + target_ch]];
            ++total;
        }
    }
    if (total == 0) return st;

    const uint64_t low_t = static_cast<uint64_t>(total * config_.auto_black_percentile);
    const uint64_t med_t = total / 2;
    const uint64_t high_t = static_cast<uint64_t>(total * config_.auto_white_percentile);

    uint64_t accum = 0;
    bool got_low = false;
    bool got_med = false;
    bool got_high = false;
    int med_idx = 0;

    for (int i = 0; i < 65536; ++i) {
        accum += bins[i];
        if (!got_low && accum >= low_t) {
            st.p_low = static_cast<float>(i);
            got_low = true;
        }
        if (!got_med && accum >= med_t) {
            med_idx = i;
            st.median = static_cast<float>(i);
            got_med = true;
        }
        if (!got_high && accum >= high_t) {
            st.p_high = static_cast<float>(i);
            got_high = true;
            break;
        }
    }

    uint64_t mad_accum = bins[med_idx];
    int d = 0;
    while (mad_accum < med_t && d < 65535) {
        ++d;
        if (med_idx - d >= 0) mad_accum += bins[med_idx - d];
        if (med_idx + d <= 65535) mad_accum += bins[med_idx + d];
    }
    st.mad = static_cast<float>(d);
    return st;
}

ImageStretcher::ChannelStretch ImageStretcher::solve_stf_from_stats(const ChannelStats& st) const {
    ChannelStretch cs{};

    if (config_.auto_stretch_mode == AutoStretchMode::PercentileLinear) {
        cs.bp = st.p_low;
        cs.wp = std::max(st.p_low + 1.0f, st.p_high);
        cs.mtf_m = 0.5f;
        cs.use_mtf = false;
        return cs;
    }

    // Robust sigma estimator from MAD (1.4826 * MAD == Gaussian stddev)
    const float sigma = std::max(1.0f, 1.4826f * st.mad);
    const bool aggressive = (config_.auto_stretch_mode == AutoStretchMode::StfAggressive);

    // Tuned for Rukyat Hilal: tight shadow clip near sky background, generous highlight headroom
    // without letting small bright cloud/glint outliers flatten the crescent contrast.
    const float k_shadow = aggressive ? 1.8f : 2.5f;
    const float k_high = aggressive ? 6.5f : 11.0f;
    const float target_bg = aggressive ? 0.16f : 0.22f;

    float bp = std::max(st.p_low, st.median - k_shadow * sigma);
    // Cap bright outliers (e.g. cloud/glint) at median + k_high*sigma without exceeding actual p_high on wide-DR scenes
    float wp = std::min(st.p_high, st.median + k_high * sigma);

    // Guard minimum span so flat/near-constant sky doesn't blow up pure noise
    const float min_span = aggressive ? 64.0f : 128.0f;
    if (wp - bp < min_span) {
        const float center = std::clamp(st.median, min_span * 0.5f, 65535.0f - min_span * 0.5f);
        bp = std::max(0.0f, center - min_span * 0.4f);
        wp = std::min(65535.0f, bp + min_span);
    }

    const float med_norm = std::clamp((st.median - bp) / std::max(1.0f, wp - bp), 0.002f, 0.98f);
    cs.bp = bp;
    cs.wp = wp;
    cs.mtf_m = solve_mtf_midtone(med_norm, target_bg);
    cs.use_mtf = true;
    return cs;
}

void ImageStretcher::update_auto_points(const Histogram& hist, const uint16_t* src, int w, int h, int ch) {
    if (hist.total_pixels == 0) return;

    // Build combined luminance stats from already-computed Histogram
    ChannelStats lum_st{};
    lum_st.median = static_cast<float>(hist.median_val);
    lum_st.mad = static_cast<float>(hist.mad_val);

    const uint64_t low_t = static_cast<uint64_t>(hist.total_pixels * config_.auto_black_percentile);
    const uint64_t high_t = static_cast<uint64_t>(hist.total_pixels * config_.auto_white_percentile);
    uint64_t accum = 0;
    bool got_low = false;
    lum_st.p_low = 0.0f;
    lum_st.p_high = 65535.0f;
    for (size_t i = 0; i < 65536; ++i) {
        accum += hist.bins65k[i];
        if (!got_low && accum >= low_t) {
            lum_st.p_low = static_cast<float>(i);
            got_low = true;
        }
        if (accum >= high_t) {
            lum_st.p_high = static_cast<float>(i);
            break;
        }
    }

    ChannelStretch raw_lum = solve_stf_from_stats(lum_st);
    std::array<ChannelStretch, 3> raw_ch = {raw_lum, raw_lum, raw_lum};

    if (ch >= 3 && config_.unlinked_rgb) {
        for (int c = 0; c < 3; ++c) {
            ChannelStats cst = compute_channel_stats_16bit(src, w, h, ch, c);
            raw_ch[c] = solve_stf_from_stats(cst);
        }
    }

    // Equivalent display gamma for HistogramWidget curve preview (m^(1/gamma) == 0.5)
    auto mtf_to_display_gamma = [](const ChannelStretch& cs) -> float {
        if (!cs.use_mtf) return 1.0f;
        const float m = std::clamp(cs.mtf_m, 0.05f, 0.95f);
        return std::clamp(std::log(m) / std::log(0.5f), 0.15f, 3.0f);
    };
    const float raw_gamma = mtf_to_display_gamma(raw_lum);

    // Temporal smoothing (EMA) to prevent flickering on static scenes (TC-022)
    if (!smooth_initialized_ ||
        last_auto_mode_ != config_.auto_stretch_mode ||
        last_unlinked_rgb_ != config_.unlinked_rgb) {
        smooth_black_ = raw_lum.bp;
        smooth_white_ = raw_lum.wp;
        smooth_gamma_ = raw_gamma;
        smooth_ch_ = raw_ch;
        smooth_initialized_ = true;
        last_auto_mode_ = config_.auto_stretch_mode;
        last_unlinked_rgb_ = config_.unlinked_rgb;
    } else {
        const float alpha = std::clamp(config_.ema_alpha, 0.02f, 1.0f);
        smooth_black_ = alpha * raw_lum.bp + (1.0f - alpha) * smooth_black_;
        smooth_white_ = alpha * raw_lum.wp + (1.0f - alpha) * smooth_white_;
        smooth_gamma_ = alpha * raw_gamma + (1.0f - alpha) * smooth_gamma_;
        for (int c = 0; c < 3; ++c) {
            smooth_ch_[c].bp = alpha * raw_ch[c].bp + (1.0f - alpha) * smooth_ch_[c].bp;
            smooth_ch_[c].wp = alpha * raw_ch[c].wp + (1.0f - alpha) * smooth_ch_[c].wp;
            smooth_ch_[c].mtf_m = alpha * raw_ch[c].mtf_m + (1.0f - alpha) * smooth_ch_[c].mtf_m;
            smooth_ch_[c].use_mtf = raw_ch[c].use_mtf;
        }
    }
}

void ImageStretcher::apply_background_subtraction_2d(
    std::vector<uint16_t>& work16, int w, int h, int ch, bool quadratic) const {

    if (w < 16 || h < 16) return;

    // Sample a 12x9 grid of local cell medians so stars, crescent, and hot pixels don't bias the sky model
    constexpr int kGridX = 12;
    constexpr int kGridY = 9;
    const int cell_w = std::max(2, w / kGridX);
    const int cell_h = std::max(2, h / kGridY);
    const size_t n_terms = quadratic ? 6u : 3u;

    struct SamplePt {
        double nx; // -1..1
        double ny; // -1..1
        double val;
        bool active{true};
    };

    std::vector<uint16_t> cell_buf;
    cell_buf.reserve(256);

    for (int c_idx = 0; c_idx < ch; ++c_idx) {
        std::vector<SamplePt> samples;
        samples.reserve(kGridX * kGridY);

        for (int gy = 0; gy < kGridY; ++gy) {
            const int y0 = gy * cell_h;
            const int y1 = (gy == kGridY - 1) ? h : std::min(h, (gy + 1) * cell_h);
            const int cy = (y0 + y1) / 2;
            const double ny = (2.0 * cy) / std::max(1, h - 1) - 1.0;

            for (int gx = 0; gx < kGridX; ++gx) {
                const int x0 = gx * cell_w;
                const int x1 = (gx == kGridX - 1) ? w : std::min(w, (gx + 1) * cell_w);
                const int cx = (x0 + x1) / 2;
                const double nx = (2.0 * cx) / std::max(1, w - 1) - 1.0;

                // Strided sample up to ~64 pixels per cell for speed
                const int sx_step = std::max(1, (x1 - x0) / 8);
                const int sy_step = std::max(1, (y1 - y0) / 8);
                cell_buf.clear();
                for (int y = y0; y < y1; y += sy_step) {
                    const size_t row = static_cast<size_t>(y) * w;
                    for (int x = x0; x < x1; x += sx_step) {
                        cell_buf.push_back(work16[(row + x) * ch + c_idx]);
                    }
                }
                if (cell_buf.empty()) continue;
                const size_t mid = cell_buf.size() / 2;
                std::nth_element(cell_buf.begin(), cell_buf.begin() + mid, cell_buf.end());
                samples.push_back(SamplePt{nx, ny, static_cast<double>(cell_buf[mid]), true});
            }
        }

        if (samples.size() < n_terms + 2) continue;

        auto eval_basis = [quadratic](double nx, double ny, double out[6]) {
            out[0] = 1.0;
            out[1] = nx;
            out[2] = ny;
            if (quadratic) {
                out[3] = nx * nx;
                out[4] = nx * ny;
                out[5] = ny * ny;
            }
        };

        std::vector<double> coeffs(n_terms, 0.0);
        bool solved = false;

        // 2-pass sigma-clipped least squares (rejects bright clouds, horizon obstacles, or Moon)
        for (int iter = 0; iter < 3; ++iter) {
            std::vector<std::vector<double>> ata(n_terms, std::vector<double>(n_terms, 0.0));
            std::vector<double> atb(n_terms, 0.0);
            int active_cnt = 0;
            double basis[6];

            for (const auto& s : samples) {
                if (!s.active) continue;
                ++active_cnt;
                eval_basis(s.nx, s.ny, basis);
                for (size_t r = 0; r < n_terms; ++r) {
                    atb[r] += basis[r] * s.val;
                    for (size_t c = 0; c < n_terms; ++c) {
                        ata[r][c] += basis[r] * basis[c];
                    }
                }
            }
            if (active_cnt < static_cast<int>(n_terms) + 1) break;
            // Mild Tikhonov regularization for numerical stability
            for (size_t r = 0; r < n_terms; ++r) {
                ata[r][r] += 1e-6;
            }
            if (!solve_linear_system(ata, atb, coeffs)) break;
            solved = true;

            if (iter < 2) {
                std::vector<double> residuals;
                residuals.reserve(active_cnt);
                for (const auto& s : samples) {
                    if (!s.active) continue;
                    eval_basis(s.nx, s.ny, basis);
                    double pred = 0.0;
                    for (size_t k = 0; k < n_terms; ++k) pred += coeffs[k] * basis[k];
                    residuals.push_back(std::abs(s.val - pred));
                }
                if (residuals.size() <= n_terms + 2) break;
                const size_t rmid = residuals.size() / 2;
                std::nth_element(residuals.begin(), residuals.begin() + rmid, residuals.end());
                const double mad_r = std::max(10.0, residuals[rmid] * 1.4826);
                const double thresh = 2.5 * mad_r;
                for (auto& s : samples) {
                    if (!s.active) continue;
                    eval_basis(s.nx, s.ny, basis);
                    double pred = 0.0;
                    for (size_t k = 0; k < n_terms; ++k) pred += coeffs[k] * basis[k];
                    if (std::abs(s.val - pred) > thresh) {
                        s.active = false;
                    }
                }
            }
        }

        if (!solved) continue;

        // Preserve a gentle positive sky pedestal (~12% of center sky, capped at 4096 ADU)
        // so background noise isn't hard-clipped to 0 before Auto-STF runs.
        const double pedestal = std::clamp(coeffs[0] * 0.12, 256.0, 4096.0);
        const double inv_wm1 = 2.0 / std::max(1, w - 1);
        const double inv_hm1 = 2.0 / std::max(1, h - 1);

        for (int y = 0; y < h; ++y) {
            const double ny = y * inv_hm1 - 1.0;
            const double ny2 = ny * ny;
            const size_t row = static_cast<size_t>(y) * w;
            for (int x = 0; x < w; ++x) {
                const double nx = x * inv_wm1 - 1.0;
                double bg = coeffs[0] + coeffs[1] * nx + coeffs[2] * ny;
                if (quadratic) {
                    bg += coeffs[3] * (nx * nx) + coeffs[4] * (nx * ny) + coeffs[5] * ny2;
                }
                const size_t idx = (row + x) * ch + c_idx;
                const double corrected = static_cast<double>(work16[idx]) - bg + pedestal;
                work16[idx] = static_cast<uint16_t>(std::clamp(corrected, 0.0, 65535.0));
            }
        }
    }
}

std::vector<uint8_t> ImageStretcher::convert_to_preview_8bit(
    const core::Frame& frame,
    Histogram* out_hist,
    core::Frame* out_proc16
) {
    if (!frame.is_valid()) return {};

    const int w = frame.width;
    const int h = frame.height;
    const int ch = std::max(1, frame.channels);
    const size_t count = frame.pixel_count();
    const size_t num_px = static_cast<size_t>(w) * static_cast<size_t>(h);
    const uint16_t* raw_src = frame.pixels.get();

    // Create mutable 16-bit working buffer if any 16-bit preprocessing / EV shift is active
    const bool has_ev_shift = (std::abs(config_.exp_gain_shift) > 0.01f);
    const bool need_preproc = has_ev_shift ||
                              (config_.background_subtraction > 0) ||
                              (config_.banding_suppression > 0) ||
                              config_.remove_satellite_trails ||
                              config_.planet_stabilization ||
                              config_.ca_reduction;

    std::vector<uint16_t> work16;
    const uint16_t* src = raw_src;

    if (need_preproc) {
        work16.assign(raw_src, raw_src + count);

        // 1. Exposure/Gain Shift (EV stops: multiplier = 2^shift)
        if (has_ev_shift) {
            const float ev_mult = std::pow(2.0f, std::clamp(config_.exp_gain_shift, -5.0f, 5.0f));
            for (size_t i = 0; i < count; ++i) {
                const float v = static_cast<float>(work16[i]) * ev_mult;
                work16[i] = static_cast<uint16_t>(std::clamp(v, 0.0f, 65535.0f));
            }
        }

        // 2. Background Subtraction (1=Simple, 2=Blended, 3=2D Linear Plane, 4=Twilight 2D Quadratic Sky-Flat)
        if (config_.background_subtraction > 0 && w >= 4 && h >= 4) {
            if (config_.background_subtraction == 3 || config_.background_subtraction == 4) {
                apply_background_subtraction_2d(work16, w, h, ch, config_.background_subtraction == 4);
            } else {
                const int cw = std::clamp(w / 10, 2, 32);
                const int ch_box = std::clamp(h / 10, 2, 32);
                auto corner_mean = [&](int x0, int y0, int c_idx) -> float {
                    double s = 0.0;
                    int n = 0;
                    for (int y = y0; y < y0 + ch_box && y < h; ++y) {
                        for (int x = x0; x < x0 + cw && x < w; ++x) {
                            s += work16[(static_cast<size_t>(y) * w + x) * ch + c_idx];
                            ++n;
                        }
                    }
                    return (n > 0) ? static_cast<float>(s / n) : 0.0f;
                };

                for (int c_idx = 0; c_idx < ch; ++c_idx) {
                    const float tl = corner_mean(0, 0, c_idx);
                    const float tr = corner_mean(w - cw, 0, c_idx);
                    const float bl = corner_mean(0, h - ch_box, c_idx);
                    const float br = corner_mean(w - cw, h - ch_box, c_idx);
                    const float min_bg = std::min({tl, tr, bl, br});

                    if (config_.background_subtraction == 1) {
                        const uint16_t offset = static_cast<uint16_t>(min_bg * 0.85f);
                        for (int y = 0; y < h; ++y) {
                            for (int x = 0; x < w; ++x) {
                                const size_t idx = (static_cast<size_t>(y) * w + x) * ch + c_idx;
                                work16[idx] = (work16[idx] > offset) ? (work16[idx] - offset) : 0;
                            }
                        }
                    } else if (config_.background_subtraction == 2) {
                        const float bg_floor = min_bg * 0.90f;
                        for (int y = 0; y < h; ++y) {
                            for (int x = 0; x < w; ++x) {
                                const size_t idx = (static_cast<size_t>(y) * w + x) * ch + c_idx;
                                const float val = static_cast<float>(work16[idx]);
                                const float sub = std::max(0.0f, val - bg_floor);
                                work16[idx] = static_cast<uint16_t>(std::clamp(sub * 1.15f, 0.0f, 65535.0f));
                            }
                        }
                    }
                }
            }
        }

        // 3. Horizontal CMOS/CCD Banding Suppression (0..100) - computed independently per channel to prevent RGB color cast
        if (config_.banding_suppression > 0 && h >= 8) {
            const float strength = std::clamp(config_.banding_suppression / 100.0f, 0.0f, 1.0f);
            std::vector<float> row_means(static_cast<size_t>(h) * static_cast<size_t>(ch), 0.0f);
            for (int y = 0; y < h; ++y) {
                const size_t row_px_start = static_cast<size_t>(y) * static_cast<size_t>(w) * static_cast<size_t>(ch);
                for (int c_idx = 0; c_idx < ch; ++c_idx) {
                    double sum = 0.0;
                    for (int x = 0; x < w; ++x) {
                        sum += work16[row_px_start + static_cast<size_t>(x) * static_cast<size_t>(ch) + c_idx];
                    }
                    row_means[static_cast<size_t>(y) * static_cast<size_t>(ch) + c_idx] =
                        static_cast<float>(sum / static_cast<double>(std::max(1, w)));
                }
            }
            for (int y = 0; y < h; ++y) {
                const size_t row_px_start = static_cast<size_t>(y) * static_cast<size_t>(w) * static_cast<size_t>(ch);
                for (int c_idx = 0; c_idx < ch; ++c_idx) {
                    float local_sum = 0.0f;
                    int local_cnt = 0;
                    for (int dy = -6; dy <= 6; ++dy) {
                        const int ny = std::clamp(y + dy, 0, h - 1);
                        local_sum += row_means[static_cast<size_t>(ny) * static_cast<size_t>(ch) + c_idx];
                        ++local_cnt;
                    }
                    const float local_avg = local_sum / static_cast<float>(local_cnt);
                    const float delta = (row_means[static_cast<size_t>(y) * static_cast<size_t>(ch) + c_idx] - local_avg) * strength;
                    for (int x = 0; x < w; ++x) {
                        const size_t idx = row_px_start + static_cast<size_t>(x) * static_cast<size_t>(ch) + c_idx;
                        const float v = static_cast<float>(work16[idx]) - delta;
                        work16[idx] = static_cast<uint16_t>(std::clamp(v, 0.0f, 65535.0f));
                    }
                }
            }
        }

        // 4. Remove Satellite Trails / Hot Line Outliers
        if (config_.remove_satellite_trails && h >= 3 && w >= 3) {
            std::vector<uint16_t> cleaned = work16;
            for (int y = 1; y + 1 < h; ++y) {
                for (int x = 1; x + 1 < w; ++x) {
                    for (int c_idx = 0; c_idx < ch; ++c_idx) {
                        const size_t idx = (static_cast<size_t>(y) * w + x) * ch + c_idx;
                        const uint16_t up = work16[(static_cast<size_t>(y - 1) * w + x) * ch + c_idx];
                        const uint16_t dn = work16[(static_cast<size_t>(y + 1) * w + x) * ch + c_idx];
                        const uint16_t lf = work16[(static_cast<size_t>(y) * w + (x - 1)) * ch + c_idx];
                        const uint16_t rt = work16[(static_cast<size_t>(y) * w + (x + 1)) * ch + c_idx];
                        const uint32_t avg_nb = (static_cast<uint32_t>(up) + dn + lf + rt) / 4;
                        if (work16[idx] > avg_nb + 12000 && std::abs(static_cast<int>(up) - static_cast<int>(dn)) < 4000) {
                            cleaned[idx] = static_cast<uint16_t>(avg_nb);
                        }
                    }
                }
            }
            work16.swap(cleaned);
        }

        // 5. CA Reduction / Synthetic Blue (reduces atmospheric dispersion blue halo)
        if (config_.ca_reduction && ch >= 3) {
            for (size_t p = 0; p < num_px; ++p) {
                const size_t base = p * ch;
                const float r = static_cast<float>(work16[base + 0]);
                const float g = static_cast<float>(work16[base + 1]);
                const float b = static_cast<float>(work16[base + 2]);
                const float synth_b = std::clamp(2.0f * g - r, 0.0f, 65535.0f);
                work16[base + 2] = static_cast<uint16_t>(std::clamp(0.55f * b + 0.45f * synth_b, 0.0f, 65535.0f));
            }
        }

        // 6. Adaptive Planet / Crescent Stabilization (Sky-Background-Aware Centroid Lock)
        if (config_.planet_stabilization && w >= 16 && h >= 16) {
            if (last_stab_w_ != w || last_stab_h_ != h) {
                ref_centroid_x_ = -1.0f;
                ref_centroid_y_ = -1.0f;
                last_stab_w_ = w;
                last_stab_h_ = h;
            }
            // Estimate sky floor (median + 3.5*sigma) so bright twilight skies don't pull the centroid
            ChannelStats stab_st = compute_channel_stats_16bit(work16.data(), w, h, ch, (ch >= 3) ? 1 : 0);
            const double sky_sigma = std::max(50.0, 1.4826 * static_cast<double>(stab_st.mad));
            const double thresh = std::min(62000.0, static_cast<double>(stab_st.median) + 3.5 * sky_sigma);

            double sum_w = 0.0, sum_x = 0.0, sum_y = 0.0;
            for (int y = 0; y < h; y += 2) {
                for (int x = 0; x < w; x += 2) {
                    const size_t idx = (static_cast<size_t>(y) * w + x) * ch;
                    double val = work16[idx];
                    if (ch >= 3) {
                        val = 0.30 * work16[idx] + 0.59 * work16[idx + 1] + 0.11 * work16[idx + 2];
                    }
                    if (val > thresh) {
                        const double weight = val - thresh;
                        sum_w += weight;
                        sum_x += weight * x;
                        sum_y += weight * y;
                    }
                }
            }
            if (sum_w > 1000.0) {
                const float cx = static_cast<float>(sum_x / sum_w);
                const float cy = static_cast<float>(sum_y / sum_w);
                if (ref_centroid_x_ < 0.0f || ref_centroid_y_ < 0.0f) {
                    ref_centroid_x_ = cx;
                    ref_centroid_y_ = cy;
                } else {
                    const int dx = std::clamp(static_cast<int>(std::lround(cx - ref_centroid_x_)), -w / 4, w / 4);
                    const int dy = std::clamp(static_cast<int>(std::lround(cy - ref_centroid_y_)), -h / 4, h / 4);
                    if (std::abs(dx) >= 1 || std::abs(dy) >= 1) {
                        std::vector<uint16_t> shifted(count, 0);
                        for (int y = 0; y < h; ++y) {
                            const int sy = y + dy;
                            if (sy < 0 || sy >= h) continue;
                            for (int x = 0; x < w; ++x) {
                                const int sx = x + dx;
                                if (sx < 0 || sx >= w) continue;
                                const size_t dst_i = (static_cast<size_t>(y) * w + x) * ch;
                                const size_t src_i = (static_cast<size_t>(sy) * w + sx) * ch;
                                for (int c_idx = 0; c_idx < ch; ++c_idx) {
                                    shifted[dst_i + c_idx] = work16[src_i + c_idx];
                                }
                            }
                        }
                        work16.swap(shifted);
                    }
                }
            }
        } else {
            ref_centroid_x_ = -1.0f;
            ref_centroid_y_ = -1.0f;
        }

        src = work16.data();
    } else {
        ref_centroid_x_ = -1.0f;
        ref_centroid_y_ = -1.0f;
    }

    // Compute histogram directly on the active working buffer (zero 144 MB copy!)
    Histogram hist = compute_histogram(src, w, h, ch);
    if (out_hist) {
        *out_hist = hist;
    }

    // Determine effective per-channel or linked stretch parameters
    std::array<ChannelStretch, 3> active_ch{};
    float manual_gamma = 1.0f;
    bool use_unlinked = false;

    if (config_.stretch_enabled) {
        if (config_.auto_stretch) {
            update_auto_points(hist, src, w, h, ch);
            active_ch = smooth_ch_;
            use_unlinked = (ch >= 3 && config_.unlinked_rgb);
        } else {
            float bp = std::clamp(config_.black_point, 0.0f, 65534.0f);
            float wp = std::clamp(config_.white_point, bp + 1.0f, 65535.0f);
            manual_gamma = (config_.gamma > 0.05f) ? config_.gamma : 1.0f;
            for (int c = 0; c < 3; ++c) {
                active_ch[c] = ChannelStretch{bp, wp, 0.5f, false};
            }
        }
    } else {
        for (int c = 0; c < 3; ++c) {
            active_ch[c] = ChannelStretch{0.0f, 65535.0f, 0.5f, false};
        }
    }
    last_unlinked_active_ = use_unlinked;

    const bool need_manual_gamma = !config_.auto_stretch && config_.stretch_enabled && (std::abs(manual_gamma - 1.0f) > 0.01f);
    const float inv_gamma = 1.0f / std::max(0.05f, manual_gamma);

    // Build fast 65536-entry 10-bit (0..1023) LUTs per active channel for banding-free stretch & pre-8-bit CLAHE
    const int lut_channels = use_unlinked ? 3 : 1;
    std::vector<std::array<uint16_t, 65536>> lut10(lut_channels);
    for (int c = 0; c < lut_channels; ++c) {
        const auto& cs = active_ch[c];
        const float bp = cs.bp;
        const float wp = std::max(bp + 1.0f, cs.wp);
        const float inv_range = 1.0f / (wp - bp);
        auto& tbl = lut10[c];
        for (int v = 0; v < 65536; ++v) {
            float norm = std::clamp((static_cast<float>(v) - bp) * inv_range, 0.0f, 1.0f);
            if (cs.use_mtf) {
                norm = eval_mtf(norm, cs.mtf_m);
            } else if (need_manual_gamma) {
                norm = std::pow(norm, inv_gamma);
            }
            tbl[v] = static_cast<uint16_t>(std::clamp(norm * 1023.0f + 0.5f, 0.0f, 1023.0f));
        }
    }

    // Optional 16-bit processed output (only populated if caller explicitly requests out_proc16)
    if (out_proc16 && out_proc16->is_valid() && out_proc16->pixel_count() == count) {
        uint16_t* dst16 = out_proc16->pixels.get();
        const bool apply_16bit_lut = config_.stretch_enabled &&
                                     (config_.auto_stretch || active_ch[0].bp > 0.5f ||
                                      active_ch[0].wp < 65534.5f || need_manual_gamma || config_.invert_enabled);
        if (apply_16bit_lut) {
            for (size_t p = 0; p < num_px; ++p) {
                const size_t base = p * ch;
                for (int c = 0; c < ch; ++c) {
                    const int lc = (use_unlinked && c < 3) ? c : 0;
                    uint16_t v10 = lut10[lc][src[base + c]];
                    if (config_.invert_enabled) v10 = 1023u - v10;
                    dst16[base + c] = static_cast<uint16_t>((static_cast<uint32_t>(v10) * 65535u) / 1023u);
                }
            }
        } else if (!work16.empty()) {
            std::memcpy(dst16, work16.data(), count * sizeof(uint16_t));
        } else {
            std::memcpy(dst16, src, count * sizeof(uint16_t));
        }
        apply_flip_16bit(*out_proc16, config_.flip_mode);
    }

    // Produce 8-bit preview (running CLAHE in 10-bit domain BEFORE 8-bit quantization to prevent twilight banding!)
    std::vector<uint8_t> dst(count);
    if (config_.clahe_enabled) {
        if (ch >= 3) {
            std::vector<uint16_t> rgb10(count);
            std::vector<uint16_t> lum10(num_px);
            std::vector<uint16_t> lum_orig(num_px);
            for (size_t p = 0; p < num_px; ++p) {
                const size_t base = p * ch;
                const uint16_t r10 = lut10[use_unlinked ? 0 : 0][src[base + 0]];
                const uint16_t g10 = lut10[use_unlinked ? 1 : 0][src[base + 1]];
                const uint16_t b10 = lut10[use_unlinked ? 2 : 0][src[base + 2]];
                rgb10[base + 0] = r10;
                rgb10[base + 1] = g10;
                rgb10[base + 2] = b10;
                const uint16_t y10 = static_cast<uint16_t>(
                    (static_cast<uint32_t>(r10) * 77u +
                     static_cast<uint32_t>(g10) * 150u +
                     static_cast<uint32_t>(b10) * 29u) >> 8);
                lum10[p] = y10;
                lum_orig[p] = y10;
            }
            apply_clahe_10bit(lum10.data(), w, h);
            for (size_t p = 0; p < num_px; ++p) {
                const size_t base = p * ch;
                const float orig_y = static_cast<float>(lum_orig[p]);
                const float new_y = static_cast<float>(lum10[p]);
                // Chroma-safe scale clamp prevents rainbow noise explosion in dark shadows
                const float scale = (orig_y > 16.0f)
                    ? std::clamp(new_y / orig_y, 0.35f, 2.5f)
                    : 1.0f;
                const float delta_luma = (orig_y <= 16.0f) ? (new_y - orig_y) : 0.0f;
                for (int c = 0; c < 3; ++c) {
                    const float c10 = (orig_y > 16.0f)
                        ? (static_cast<float>(rgb10[base + c]) * scale)
                        : (static_cast<float>(rgb10[base + c]) + delta_luma);
                    const float c8 = std::clamp(c10 * (255.0f / 1023.0f), 0.0f, 255.0f);
                    dst[base + c] = static_cast<uint8_t>(c8 + 0.5f);
                }
            }
        } else {
            std::vector<uint16_t> lum10(count);
            for (size_t i = 0; i < count; ++i) {
                lum10[i] = lut10[0][src[i]];
            }
            apply_clahe_10bit(lum10.data(), w, h);
            for (size_t i = 0; i < count; ++i) {
                dst[i] = static_cast<uint8_t>((static_cast<uint32_t>(lum10[i]) * 255u + 511u) / 1023u);
            }
        }
    } else {
        if (use_unlinked && ch >= 3) {
            for (size_t p = 0; p < num_px; ++p) {
                const size_t base = p * ch;
                dst[base + 0] = static_cast<uint8_t>((static_cast<uint32_t>(lut10[0][src[base + 0]]) * 255u + 511u) / 1023u);
                dst[base + 1] = static_cast<uint8_t>((static_cast<uint32_t>(lut10[1][src[base + 1]]) * 255u + 511u) / 1023u);
                dst[base + 2] = static_cast<uint8_t>((static_cast<uint32_t>(lut10[2][src[base + 2]]) * 255u + 511u) / 1023u);
            }
        } else {
            for (size_t i = 0; i < count; ++i) {
                dst[i] = static_cast<uint8_t>((static_cast<uint32_t>(lut10[0][src[i]]) * 255u + 511u) / 1023u);
            }
        }
    }

    if (config_.sharpen_enabled) {
        apply_sharpen(dst.data(), w, h, ch);
    }

    if (config_.invert_enabled) {
        for (size_t i = 0; i < count; ++i) {
            dst[i] = static_cast<uint8_t>(255u - dst[i]);
        }
    }

    // Mask over-exposed pixels on RGB frames (mono frames are masked in AppController when expanding to RGB)
    if (config_.mask_over_exposed && ch >= 3) {
        for (size_t p = 0; p < num_px; ++p) {
            const size_t base = p * ch;
            if (src[base + 0] >= 64800 || src[base + 1] >= 64800 || src[base + 2] >= 64800) {
                dst[base + 0] = 255;
                dst[base + 1] = 0;
                dst[base + 2] = 220;
            }
        }
    }

    // Flip (after dark/flat): 1=Horizontal, 2=Vertical, 3=Both
    if (config_.flip_mode > 0 && w >= 2 && h >= 2) {
        const bool flip_h = (config_.flip_mode == 1 || config_.flip_mode == 3);
        const bool flip_v = (config_.flip_mode == 2 || config_.flip_mode == 3);
        std::vector<uint8_t> flipped(count);
        for (int y = 0; y < h; ++y) {
            const int sy = flip_v ? (h - 1 - y) : y;
            for (int x = 0; x < w; ++x) {
                const int sx = flip_h ? (w - 1 - x) : x;
                const size_t dst_i = (static_cast<size_t>(y) * w + x) * ch;
                const size_t src_i = (static_cast<size_t>(sy) * w + sx) * ch;
                for (int c_idx = 0; c_idx < ch; ++c_idx) {
                    flipped[dst_i + c_idx] = dst[src_i + c_idx];
                }
            }
        }
        dst.swap(flipped);
    }

    return dst;
}

void ImageStretcher::apply_clahe_10bit(uint16_t* lum10, int w, int h) const {
    constexpr int kBins = 1024;
    const int tiles_x = std::max(2, config_.clahe_tiles_x);
    const int tiles_y = std::max(2, config_.clahe_tiles_y);

    const int tile_w = w / tiles_x;
    const int tile_h = h / tiles_y;
    if (tile_w < 4 || tile_h < 4) return;

    const float clip_factor = std::clamp(config_.clahe_clip_limit, 1.0f, 6.0f);
    const int total_tiles = tiles_x * tiles_y;
    std::vector<std::array<uint16_t, kBins>> cdfs(total_tiles);

    for (int ty = 0; ty < tiles_y; ++ty) {
        const int y0 = ty * tile_h;
        const int y1 = (ty == tiles_y - 1) ? h : (ty + 1) * tile_h;

        for (int tx = 0; tx < tiles_x; ++tx) {
            const int x0 = tx * tile_w;
            const int x1 = (tx == tiles_x - 1) ? w : (tx + 1) * tile_w;
            const int tile_area = (x1 - x0) * (y1 - y0);

            std::array<uint32_t, kBins> hist{};
            for (int y = y0; y < y1; ++y) {
                const size_t row = static_cast<size_t>(y) * w;
                for (int x = x0; x < x1; ++x) {
                    const uint16_t v = std::min<uint16_t>(lum10[row + x], kBins - 1);
                    ++hist[v];
                }
            }

            // Clip histogram at scaled 10-bit density
            uint32_t clip_limit = static_cast<uint32_t>(clip_factor * (tile_area / static_cast<float>(kBins)));
            clip_limit = std::max(1u, clip_limit);

            uint32_t excess = 0;
            for (int i = 0; i < kBins; ++i) {
                if (hist[i] > clip_limit) {
                    excess += hist[i] - clip_limit;
                    hist[i] = clip_limit;
                }
            }

            const uint32_t bonus = excess / kBins;
            const uint32_t remainder = excess % kBins;
            for (int i = 0; i < kBins; ++i) {
                hist[i] += bonus;
                if (static_cast<uint32_t>(i) < remainder) {
                    ++hist[i];
                }
            }

            auto& cdf = cdfs[ty * tiles_x + tx];
            uint32_t cum = 0;
            const float scale = static_cast<float>(kBins - 1) / static_cast<float>(tile_area);
            for (int i = 0; i < kBins; ++i) {
                cum += hist[i];
                cdf[i] = static_cast<uint16_t>(std::clamp(cum * scale, 0.0f, static_cast<float>(kBins - 1)));
            }
        }
    }

    // Bilinear interpolation between tile centers
    std::vector<uint16_t> out(static_cast<size_t>(w) * static_cast<size_t>(h));
    for (int y = 0; y < h; ++y) {
        const float ty_f = (y - tile_h * 0.5f) / tile_h;
        int ty1 = static_cast<int>(std::floor(ty_f));
        int ty2 = ty1 + 1;
        const float dy = ty_f - ty1;

        ty1 = std::clamp(ty1, 0, tiles_y - 1);
        ty2 = std::clamp(ty2, 0, tiles_y - 1);

        const size_t row = static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
            const float tx_f = (x - tile_w * 0.5f) / tile_w;
            int tx1 = static_cast<int>(std::floor(tx_f));
            int tx2 = tx1 + 1;
            const float dx = tx_f - tx1;

            tx1 = std::clamp(tx1, 0, tiles_x - 1);
            tx2 = std::clamp(tx2, 0, tiles_x - 1);

            const uint16_t val = std::min<uint16_t>(lum10[row + x], kBins - 1);
            const float v11 = cdfs[ty1 * tiles_x + tx1][val];
            const float v12 = cdfs[ty1 * tiles_x + tx2][val];
            const float v21 = cdfs[ty2 * tiles_x + tx1][val];
            const float v22 = cdfs[ty2 * tiles_x + tx2][val];

            const float top = (1.0f - dx) * v11 + dx * v12;
            const float bot = (1.0f - dx) * v21 + dx * v22;
            const float interpolated = (1.0f - dy) * top + dy * bot;

            out[row + x] = static_cast<uint16_t>(std::clamp(interpolated + 0.5f, 0.0f, static_cast<float>(kBins - 1)));
        }
    }

    std::copy(out.begin(), out.end(), lum10);
}

void ImageStretcher::apply_sharpen(uint8_t* img, int w, int h, int channels) const {
    if (w < 5 || h < 5 || channels < 1) return;
    const float strength = std::clamp(config_.sharpen_strength, 0.0f, 3.0f);
    const float thresh = std::clamp(config_.sharpen_threshold, 0.0f, 40.0f);
    const size_t total_len = static_cast<size_t>(w) * static_cast<size_t>(h) * static_cast<size_t>(channels);

    // Separable 5-tap Gaussian blur [1, 4, 6, 4, 1] / 16 (radius ~2 px for crescent edge detail)
    std::vector<float> tmp(total_len, 0.0f);

    // Horizontal pass
    for (int y = 0; y < h; ++y) {
        const size_t row = static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
            const int xm2 = std::max(0, x - 2);
            const int xm1 = std::max(0, x - 1);
            const int xp1 = std::min(w - 1, x + 1);
            const int xp2 = std::min(w - 1, x + 2);
            const size_t dst_i = (row + x) * channels;
            for (int c = 0; c < channels; ++c) {
                tmp[dst_i + c] = (
                    1.0f * img[(row + xm2) * channels + c] +
                    4.0f * img[(row + xm1) * channels + c] +
                    6.0f * img[(row + x) * channels + c] +
                    4.0f * img[(row + xp1) * channels + c] +
                    1.0f * img[(row + xp2) * channels + c]) * (1.0f / 16.0f);
            }
        }
    }

    // Vertical pass + noise-gated Unsharp Mask
    for (int y = 0; y < h; ++y) {
        const int ym2 = std::max(0, y - 2);
        const int ym1 = std::max(0, y - 1);
        const int yp1 = std::min(h - 1, y + 1);
        const int yp2 = std::min(h - 1, y + 2);
        const size_t row = static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
            const size_t idx = (row + x) * channels;
            for (int c = 0; c < channels; ++c) {
                const float b = (
                    1.0f * tmp[(static_cast<size_t>(ym2) * w + x) * channels + c] +
                    4.0f * tmp[(static_cast<size_t>(ym1) * w + x) * channels + c] +
                    6.0f * tmp[(row + x) * channels + c] +
                    4.0f * tmp[(static_cast<size_t>(yp1) * w + x) * channels + c] +
                    1.0f * tmp[(static_cast<size_t>(yp2) * w + x) * channels + c]) * (1.0f / 16.0f);
                const float orig = static_cast<float>(img[idx + c]);
                const float diff = orig - b;
                const float abs_diff = std::abs(diff);
                if (abs_diff > thresh) {
                    // Soft-threshold ramp avoids hard ringing halos while rejecting sky noise
                    const float gated = (diff > 0.0f) ? (abs_diff - thresh) : -(abs_diff - thresh);
                    const float sharp = orig + strength * gated;
                    img[idx + c] = static_cast<uint8_t>(std::clamp(sharp + 0.5f, 0.0f, 255.0f));
                }
            }
        }
    }
}

} // namespace sabit::imaging
