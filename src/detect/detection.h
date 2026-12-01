#ifndef SABIT_DETECT_DETECTION_H
#define SABIT_DETECT_DETECTION_H

#include <string>
#include <vector>
#include <cstdint>

namespace sabit::detect {

struct Detection {
    std::string label{"Hilal"};
    float confidence{0.0f};
    float x{0.0f};       // top-left x in frame coordinates
    float y{0.0f};       // top-left y in frame coordinates
    float width{0.0f};   // width in pixels
    float height{0.0f};  // height in pixels
    int64_t timestamp_utc_ms{0};

    // Enriched astronomical, optical, and verification metadata (Stage 1)
    std::string ai_model;
    std::string coord_source{"Ephem-Sync"}; // "Ephem-Sync", "Measured-PlateSolve", "Measured-Mount"

    bool has_ephemeris{false};
    double site_lat_deg{0.0};
    double site_lon_deg{0.0};
    double site_elev_m{0.0};
    double ephem_moon_alt_deg{0.0};
    double ephem_moon_az_deg{0.0};
    double ephem_sun_alt_deg{0.0};
    double ephem_sun_az_deg{0.0};
    double elongation_deg{0.0};
    double arcv_deg{0.0};
    double daz_deg{0.0};

    double pixel_scale_arcsec{0.0};
    double offset_x_arcmin{0.0};
    double offset_y_arcmin{0.0};

    bool has_measured_coords{false};
    double ref_center_alt_deg{0.0};
    double ref_center_az_deg{0.0};
    double measured_alt_deg{0.0};
    double measured_az_deg{0.0};
    double ephem_residual_arcmin{0.0};
};

struct DetectionResult {
    std::vector<Detection> detections;
    int64_t frame_index{0};
    int64_t timestamp_utc_ms{0};
    double inference_time_ms{0.0};
    bool is_valid{false};
    // Internal frame scaling telemetry (captured frame -> YOLOv8 input tensor)
    int input_frame_width{0};
    int input_frame_height{0};
    int model_input_width{640};
    int model_input_height{640};
    float letterbox_scale{1.0f};
};

} // namespace sabit::detect

#endif // SABIT_DETECT_DETECTION_H
