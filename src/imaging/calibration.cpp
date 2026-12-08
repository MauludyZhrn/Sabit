#include "src/imaging/calibration.h"
#include <algorithm>
#include <numeric>

namespace sabit::imaging {

core::Result<MasterDark> CalibrationProcessor::create_master_dark(const std::vector<core::Frame>& dark_frames) {
    if (dark_frames.empty()) {
        return core::Result<MasterDark>::err(core::ErrorCode::OutOfRange, "No dark frames provided");
    }

    const auto& first = dark_frames[0];
    if (!first.is_valid()) {
        return core::Result<MasterDark>::err(core::ErrorCode::InvalidState, "Invalid initial dark frame");
    }

    int w = first.width;
    int h = first.height;
    int ch = first.channels;
    size_t count = first.pixel_count();

    MasterDark dark;
    dark.width = w;
    dark.height = h;
    dark.channels = ch;
    dark.frame_count = static_cast<int>(dark_frames.size());
    dark.data.assign(count, 0.0f);

    for (const auto& f : dark_frames) {
        if (f.width != w || f.height != h || f.channels != ch || !f.pixels) {
            return core::Result<MasterDark>::err(core::ErrorCode::InvalidState, "Mismatched dark frame dimension");
        }
        const uint16_t* px = f.pixels.get();
        for (size_t i = 0; i < count; ++i) {
            dark.data[i] += static_cast<float>(px[i]);
        }
    }

    float inv_n = 1.0f / static_cast<float>(dark.frame_count);
    for (size_t i = 0; i < count; ++i) {
        dark.data[i] *= inv_n;
    }

    return dark;
}

core::Result<MasterFlat> CalibrationProcessor::create_master_flat(const std::vector<core::Frame>& flat_frames, const MasterDark* dark) {
    if (flat_frames.empty()) {
        return core::Result<MasterFlat>::err(core::ErrorCode::OutOfRange, "No flat frames provided");
    }

    const auto& first = flat_frames[0];
    if (!first.is_valid()) {
        return core::Result<MasterFlat>::err(core::ErrorCode::InvalidState, "Invalid initial flat frame");
    }

    int w = first.width;
    int h = first.height;
    int ch = first.channels;
    size_t count = first.pixel_count();

    if (dark && dark->is_valid()) {
        if (dark->width != w || dark->height != h || dark->channels != ch) {
            return core::Result<MasterFlat>::err(core::ErrorCode::InvalidState, "Dark and Flat dimension mismatch");
        }
    }

    std::vector<float> accum(count, 0.0f);
    int valid_frames = 0;

    for (const auto& f : flat_frames) {
        if (f.width != w || f.height != h || f.channels != ch || !f.pixels) {
            return core::Result<MasterFlat>::err(core::ErrorCode::InvalidState, "Mismatched flat frame dimension");
        }
        const uint16_t* px = f.pixels.get();
        for (size_t i = 0; i < count; ++i) {
            float val = static_cast<float>(px[i]);
            if (dark && dark->is_valid()) {
                val -= dark->data[i];
                if (val < 0.0f) val = 0.0f;
            }
            accum[i] += val;
        }
        ++valid_frames;
    }

    float inv_n = 1.0f / static_cast<float>(valid_frames);
    double sum = 0.0;
    for (size_t i = 0; i < count; ++i) {
        accum[i] *= inv_n;
        sum += accum[i];
    }

    float mean_val = static_cast<float>(sum / static_cast<double>(count));
    if (mean_val <= 0.0f) {
        mean_val = 1.0f; // Prevent division by zero
    }

    MasterFlat flat;
    flat.width = w;
    flat.height = h;
    flat.channels = ch;
    flat.frame_count = valid_frames;
    flat.mean_val = mean_val;
    flat.norm_factors.resize(count);

    float inv_mean = 1.0f / mean_val;
    for (size_t i = 0; i < count; ++i) {
        float factor = accum[i] * inv_mean;
        flat.norm_factors[i] = (factor > 1e-4f) ? factor : 1e-4f;
    }

    return flat;
}

void CalibrationProcessor::set_master_dark(MasterDark dark) {
    auto ptr = std::make_shared<MasterDark>(std::move(dark));
    std::lock_guard<std::mutex> lock(mutex_);
    master_dark_ = ptr;
    dark_enabled_ = master_dark_->is_valid();
}

void CalibrationProcessor::set_master_flat(MasterFlat flat) {
    auto ptr = std::make_shared<MasterFlat>(std::move(flat));
    std::lock_guard<std::mutex> lock(mutex_);
    master_flat_ = ptr;
    flat_enabled_ = master_flat_->is_valid();
}

void CalibrationProcessor::clear_dark() {
    std::lock_guard<std::mutex> lock(mutex_);
    dark_enabled_ = false;
    master_dark_.reset();
}

void CalibrationProcessor::clear_flat() {
    std::lock_guard<std::mutex> lock(mutex_);
    flat_enabled_ = false;
    master_flat_.reset();
}

void CalibrationProcessor::apply(core::Frame& frame) const {
    if (!frame.is_valid()) return;

    // Snapshot immutable shared_ptrs under lock so apply() runs lock-free & use-after-free safe
    std::shared_ptr<const MasterDark> dark;
    std::shared_ptr<const MasterFlat> flat;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (dark_enabled_) dark = master_dark_;
        if (flat_enabled_) flat = master_flat_;
    }

    const size_t count = frame.pixel_count();
    const bool use_dark = dark && dark->is_valid() &&
        frame.width == dark->width && frame.height == dark->height &&
        frame.channels == dark->channels && dark->data.size() >= count;
    const bool use_flat = flat && flat->is_valid() &&
        frame.width == flat->width && frame.height == flat->height &&
        frame.channels == flat->channels && flat->norm_factors.size() >= count;

    if (!use_dark && !use_flat) return;

    uint16_t* px = frame.pixels.get();

    for (size_t i = 0; i < count; ++i) {
        float val = static_cast<float>(px[i]);

        // 1. Dark subtraction (TC-026: clamp to 0, no wrap-around underflow)
        if (use_dark) {
            val -= dark->data[i];
            if (val < 0.0f) val = 0.0f;
        }

        // 2. Flat field normalization (TC-025: flatten vignetting)
        if (use_flat) {
            float factor = flat->norm_factors[i];
            if (factor > 1e-4f) {
                val /= factor;
            }
        }

        // 3. Final 16-bit clamp
        if (val > 65535.0f) val = 65535.0f;
        px[i] = static_cast<uint16_t>(val + 0.5f);
    }
}

} // namespace sabit::imaging
