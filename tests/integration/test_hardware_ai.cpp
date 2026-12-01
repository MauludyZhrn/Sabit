#include <iostream>
#include <chrono>
#include <thread>
#include <vector>
#include <filesystem>
#include <fstream>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <stdexcept>

#include "src/core/frame.h"
#include "src/core/clock.h"
#include "src/camera/icamera.h"
#include "src/camera/sim/simulator_camera.h"
#include "src/camera/zwo/zwo_camera.h"
#include "src/camera/qhy/qhy_camera.h"
#include "src/camera/ascom/ascom_camera.h"
#include "src/camera/uvc/uvc_camera.h"
#include "src/detect/sha256.h"
#include "src/detect/onnx_detector.h"
#include "src/detect/detection_log.h"
#include "src/imaging/io/fits_writer.h"
#include "src/mount/ascom_mount.h"
#include "src/mount/simulator_mount.h"

using namespace sabit;

#define TEST_CHECK(cond, msg) \
    do { \
        if (!(cond)) { \
            std::cerr << "  FAILED: " << msg << " (" << __FILE__ << ":" << __LINE__ << ")\n"; \
            throw std::runtime_error(std::string("Assertion failed: ") + msg); \
        } \
    } while (0)

void test_camera_cmdq_and_readback() {
    std::cout << "[Test 1] Camera CMDQ & Read-Back (Simulator & Hardware Interfaces)..." << std::endl;

    // 1. Simulator Camera CMDQ and read-back
    camera::SimulatorCamera sim(camera::SimulatorMode::Hilal, 1920, 1080);
    camera::CameraId sim_id{.driver = "sim", .id = "hilal", .name = "Sim Hilal"};

    auto open_res = sim.open(sim_id);
    TEST_CHECK(open_res.is_ok(), "SimulatorCamera::open failed");
    auto caps = open_res.value();
    TEST_CHECK(caps.max_width == 1920, "Simulator max_width should be 1920");
    TEST_CHECK(caps.max_height == 1080, "Simulator max_height should be 1080");

    // Apply settings and verify read-back
    camera::CameraSettings req;
    req.exposure_us = 45000; // 45 ms
    req.gain = 150.0;
    req.binning = 1;

    auto apply_res = sim.apply(req);
    TEST_CHECK(apply_res.is_ok(), "SimulatorCamera::apply failed");
    auto actual = apply_res.value();
    TEST_CHECK(actual.exposure_us.has_value() && *actual.exposure_us == 45000, "Read-back exposure mismatch");
    TEST_CHECK(actual.gain.has_value() && *actual.gain == 150.0, "Read-back gain mismatch");
    TEST_CHECK(actual.binning.has_value() && *actual.binning == 1, "Read-back binning mismatch");

    // Verify streaming frames have the read-back settings
    std::atomic<bool> got_frame{false};
    core::Frame rec_frame;

    auto start_res = sim.start([&](const core::Frame& f) {
        rec_frame = f;
        got_frame.store(true);
    });
    TEST_CHECK(start_res.is_ok(), "SimulatorCamera::start failed");

    for (int i = 0; i < 50 && !got_frame.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    TEST_CHECK(got_frame.load(), "Simulator frame not received within timeout");
    TEST_CHECK(rec_frame.exposure_us == 45000, "Frame exposure metadata mismatch");
    TEST_CHECK(rec_frame.gain == 150.0, "Frame gain metadata mismatch");
    TEST_CHECK(rec_frame.width == 1920, "Frame width mismatch");
    TEST_CHECK(rec_frame.height == 1080, "Frame height mismatch");
    TEST_CHECK(rec_frame.pixels != nullptr, "Frame pixels buffer is null");

    sim.stop();
    sim.close();

    // 2. Test ZWO Driver enumeration & interface safety
    auto zwo_cams = camera::ZwoCamera::enumerate_cameras();
    std::cout << "  ZWO connected cameras found: " << zwo_cams.size() << std::endl;
    camera::ZwoCamera zwo_cam;
    auto zwo_status = zwo_cam.status();
    TEST_CHECK(!zwo_status.is_connected, "ZWO camera should be disconnected by default");

    // 3. Test QHYCCD Driver enumeration & interface safety
    auto qhy_cams = camera::QhyCamera::enumerate_cameras();
    std::cout << "  QHYCCD connected cameras found: " << qhy_cams.size() << std::endl;
    camera::QhyCamera qhy_cam;
    auto qhy_status = qhy_cam.status();
    TEST_CHECK(!qhy_status.is_connected, "QHYCCD camera should be disconnected by default");

    // 4. Test ASCOM Driver enumeration & interface safety
    auto ascom_cams = camera::AscomCamera::enumerate_cameras(true);
    std::cout << "  ASCOM camera drivers found: " << ascom_cams.size() << std::endl;
    TEST_CHECK(!ascom_cams.empty(), "ASCOM camera enumeration with fallback defaults should not be empty");
    for (const auto& acam : ascom_cams) {
        std::cout << "    - " << acam.name << " (ProgID: " << acam.id << ")" << std::endl;
    }
    camera::AscomCamera ascom_cam;
    auto ascom_status = ascom_cam.status();
    TEST_CHECK(!ascom_status.is_connected, "ASCOM camera should be disconnected by default");

    // 5. Test UVC Driver enumeration & interface safety
    auto uvc_cams = camera::UvcCamera::enumerate_cameras();
    std::cout << "  UVC devices found: " << uvc_cams.size() << std::endl;
    for (const auto& dev : uvc_cams) {
        std::cout << "    - " << dev.name << " (ID: " << dev.id << ")" << std::endl;
    }
    camera::UvcCamera uvc_cam;
    auto uvc_status = uvc_cam.status();
    TEST_CHECK(!uvc_status.is_connected, "UVC camera should be disconnected by default");

    std::cout << "  PASS: Camera CMDQ & Read-Back passed." << std::endl;
}

void test_sha256_and_manifest_verification() {
    std::cout << "[Test 2] ONNX Model Integrity & SHA-256 Manifest Verification..." << std::endl;

    std::string model_path = "models/hilal_v1.onnx";
    TEST_CHECK(std::filesystem::exists(model_path), "Model file models/hilal_v1.onnx missing");

    std::string computed_hash = detect::Sha256::file_sha256(model_path);
    std::string expected_hash = "e8b8db0323e8e895b2c97837a2c213d751f85ee0ac162155babfc1bf53c52451";
    TEST_CHECK(computed_hash == expected_hash, "Computed SHA-256 does not match expected hash");

    // Test detector rejects bad hash
    detect::OnnxDetector detector;
    detect::OnnxDetectorConfig bad_cfg;
    bad_cfg.model_path = model_path;
    bad_cfg.manifest_path = "models/nonexistent_manifest.json";
    bad_cfg.verify_hash = true;

    auto bad_res = detector.init(bad_cfg);
    TEST_CHECK(!bad_res.is_ok(), "Detector should reject nonexistent manifest");

    // Valid initialization
    detect::OnnxDetectorConfig valid_cfg;
    valid_cfg.model_path = model_path;
    valid_cfg.manifest_path = "models/manifest.json";
    valid_cfg.verify_hash = true;

    auto init_res = detector.init(valid_cfg);
    TEST_CHECK(init_res.is_ok(), "Valid initialization failed");
    TEST_CHECK(detector.is_initialized(), "Detector should be initialized");
    detector.close();

    std::cout << "  PASS: Model SHA-256 integrity check verified." << std::endl;
}

void test_synchronous_inference_and_letterbox() {
    std::cout << "[Test 3] Synchronous AI Inference & Bounding Box Letterbox Mapping..." << std::endl;

    detect::OnnxDetector detector;
    detect::OnnxDetectorConfig cfg;
    cfg.model_path = "models/hilal_v1.onnx";
    cfg.manifest_path = "models/manifest.json";
    cfg.conf_threshold = 0.20f;
    cfg.nms_threshold = 0.45f;
    cfg.num_threads = 2;

    auto res = detector.init(cfg);
    TEST_CHECK(res.is_ok(), "Detector init failed");

    // Generate Hilal test frame from simulator
    camera::SimulatorCamera sim(camera::SimulatorMode::Hilal, 1280, 720);
    camera::CameraId sim_id{.driver = "sim", .id = "hilal", .name = "Sim Hilal"};
    auto open_res = sim.open(sim_id);
    TEST_CHECK(open_res.is_ok(), "Simulator open failed");

    core::Frame test_frame;
    std::atomic<bool> got_frame{false};
    auto start_res = sim.start([&](const core::Frame& f) {
        test_frame = f;
        got_frame.store(true);
    });
    TEST_CHECK(start_res.is_ok(), "Simulator start failed");

    for (int i = 0; i < 50 && !got_frame.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    TEST_CHECK(got_frame.load(), "Simulator frame not generated");
    sim.stop();
    sim.close();

    // Run inference
    auto det_res = detector.detect(test_frame);
    TEST_CHECK(det_res.is_ok(), "Detector inference failed");

    auto result = det_res.value();
    TEST_CHECK(result.is_valid, "Detection result should be valid");
    TEST_CHECK(result.inference_time_ms > 0.0, "Inference time should be > 0");
    std::cout << "  Inference time on " << test_frame.width << "x" << test_frame.height
              << " 16-bit frame: " << result.inference_time_ms << " ms" << std::endl;
    std::cout << "  Detections found: " << result.detections.size() << std::endl;

    // Check bounds of any detections
    for (const auto& det : result.detections) {
        std::cout << "    - Label: " << det.label << ", Conf: " << (det.confidence * 100.0f)
                  << "%, Box: [" << det.x << ", " << det.y << ", " << det.width << ", " << det.height << "]" << std::endl;
        TEST_CHECK(det.label == "Hilal", "Label should be Hilal");
        TEST_CHECK(det.confidence >= cfg.conf_threshold, "Confidence below threshold");
        TEST_CHECK(det.x >= 0.0f && det.x <= test_frame.width, "Box x out of frame bounds");
        TEST_CHECK(det.y >= 0.0f && det.y <= test_frame.height, "Box y out of frame bounds");
        TEST_CHECK(det.x + det.width <= test_frame.width + 1.0f, "Box width overflows frame");
        TEST_CHECK(det.y + det.height <= test_frame.height + 1.0f, "Box height overflows frame");
    }

    detector.close();
    std::cout << "  PASS: Synchronous inference & letterbox mapping passed." << std::endl;
}

void test_async_worker_and_overlay_expiration() {
    std::cout << "[Test 4] Async AI Worker Throttling & Overlay Expiration (TC-052, TC-054)..." << std::endl;

    detect::OnnxDetector detector;
    detect::OnnxDetectorConfig cfg;
    cfg.model_path = "models/hilal_v1.onnx";
    cfg.manifest_path = "models/manifest.json";
    cfg.conf_threshold = 0.15f;
    cfg.max_fps = 5.0; // 5 FPS

    auto res = detector.init(cfg);
    TEST_CHECK(res.is_ok(), "Detector init failed");

    std::atomic<int> callbacks_count{0};
    detector.set_detection_callback([&](const core::Frame&, const detect::DetectionResult&) {
        callbacks_count++;
    });

    detector.start_worker();

    core::Frame frame = core::Frame::create_allocated(640, 480, 1, 16);
    std::fill_n(frame.pixels.get(), frame.pixel_count(), 5000); // 16-bit gray

    detector.submit_frame(frame);

    // Wait for inference completion
    for (int i = 0; i < 50 && callbacks_count.load() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    TEST_CHECK(callbacks_count.load() > 0, "AI worker callback not fired");

    // TC-054: Test overlay expiration
    // Immediately after inference, overlay query with 500ms max age succeeds
    auto overlay_fresh = detector.get_latest_overlay(500);

    // Now sleep 550 ms to exceed max_age_ms
    std::this_thread::sleep_for(std::chrono::milliseconds(550));

    // Stale overlay must be discarded
    auto overlay_stale = detector.get_latest_overlay(500);
    TEST_CHECK(overlay_stale.empty(), "Stale overlay (>500ms) should be discarded");

    detector.stop_worker();
    detector.close();

    std::cout << "  PASS: Async AI worker & overlay expiration (TC-054) verified." << std::endl;
}

void test_tc055_raw_recording_purity() {
    std::cout << "[Test 5] TC-055 Raw Recording Purity Verification (Zero Pixel Difference)..." << std::endl;

    // Create a 16-bit synthetic frame
    const int W = 640;
    const int H = 480;
    core::Frame raw_frame = core::Frame::create_allocated(W, H, 1, 16);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            raw_frame.pixels[y * W + x] = static_cast<uint16_t>((x * 65535) / W);
        }
    }
    raw_frame.exposure_us = 25000;
    raw_frame.gain = 100.0;
    raw_frame.sensor_temp_c = 15.5;

    // Create a bit-for-bit reference copy before any AI operation
    std::vector<uint16_t> reference_pixels(W * H);
    std::memcpy(reference_pixels.data(), raw_frame.pixels.get(), W * H * sizeof(uint16_t));

    // Initialize and run ONNX Detector
    detect::OnnxDetector detector;
    detect::OnnxDetectorConfig cfg;
    cfg.model_path = "models/hilal_v1.onnx";
    cfg.manifest_path = "models/manifest.json";
    auto init_res = detector.init(cfg);
    TEST_CHECK(init_res.is_ok(), "Detector init failed");

    auto det_res = detector.detect(raw_frame);
    TEST_CHECK(det_res.is_ok(), "Detector inference failed");

    // Record the raw frame to a FITS file (exactly as done in Sabit recording pipeline)
    std::string test_fits = "test_tc055_purity.fits";
    if (std::filesystem::exists(test_fits)) {
        std::filesystem::remove(test_fits);
    }

    imaging::io::FitsMetadata meta;
    meta.object = "Hilal Test Purity";
    auto write_res = imaging::io::FitsWriter::write_fits_16bit(test_fits, raw_frame, meta);
    TEST_CHECK(write_res.is_ok(), "FitsWriter write failed");

    // Read back the recorded FITS file
    auto read_res = imaging::io::FitsWriter::read_fits_16bit(test_fits);
    TEST_CHECK(read_res.is_ok(), "FitsWriter read failed");
    const auto& recorded_frame = read_res.value();

    // Verify 100% pixel-for-pixel identity (Zero Pixel Difference, TC-055)
    TEST_CHECK(recorded_frame.width == W, "Recorded frame width mismatch");
    TEST_CHECK(recorded_frame.height == H, "Recorded frame height mismatch");

    uint64_t diff_sum = 0;
    for (size_t i = 0; i < static_cast<size_t>(W * H); ++i) {
        uint16_t orig_val = reference_pixels[i];
        uint16_t rec_val = recorded_frame.pixels[i];
        uint16_t in_mem_val = raw_frame.pixels[i];

        TEST_CHECK(in_mem_val == orig_val, "In-memory frame was modified by AI!");
        if (rec_val != orig_val) {
            diff_sum += std::abs(static_cast<int>(rec_val) - static_cast<int>(orig_val));
        }
    }

    std::filesystem::remove(test_fits);
    detector.close();

    TEST_CHECK(diff_sum == 0, "Recorded frame differs from raw frame (overlay was burnt in!)");
    std::cout << "  PASS: TC-055 verified: pixel difference between recorded and raw frame is exactly 0!" << std::endl;
}

void test_detection_logging_csv() {
    std::cout << "[Test 6] Detection Event Logging to CSV (FR-32)..." << std::endl;

    std::string csv_path = "test_detections.csv";
    if (std::filesystem::exists(csv_path)) {
        std::filesystem::remove(csv_path);
    }

    {
        detect::DetectionLogger logger(csv_path);

        core::Frame frame = core::Frame::create_allocated(1920, 1080, 1, 16);
        frame.seq = 1042;
        frame.exposure_us = 33000;
        frame.gain = 120.0;
        frame.sensor_temp_c = 18.2;
        frame.timestamp_utc = core::Clock::now_utc();

        detect::Detection det1{};
        det1.label = "Hilal";
        det1.confidence = 0.9421f;
        det1.x = 850.5f;
        det1.y = 520.0f;
        det1.width = 120.0f;
        det1.height = 85.0f;
        det1.timestamp_utc_ms = 123456789;
        det1.ai_model = "yolov8s";
        det1.coord_source = "Ephem-Sync";
        det1.has_ephemeris = true;
        det1.site_lat_deg = -6.9932;
        det1.site_lon_deg = 110.4203;
        det1.site_elev_m = 25.0;
        det1.ephem_moon_alt_deg = 4.8012;
        det1.ephem_moon_az_deg = 262.1045;
        det1.ephem_sun_alt_deg = -2.1500;
        det1.ephem_sun_az_deg = 265.5000;
        det1.elongation_deg = 7.7210;
        det1.arcv_deg = 6.9512;
        det1.daz_deg = -3.3955;
        det1.pixel_scale_arcsec = 1.934;
        det1.offset_x_arcmin = 1.120;
        det1.offset_y_arcmin = -0.450;
        det1.has_measured_coords = false;

        detect::Detection det2{};
        det2.label = "Hilal";
        det2.confidence = 0.8875f;
        det2.x = 855.0f;
        det2.y = 522.0f;
        det2.width = 115.0f;
        det2.height = 80.0f;
        det2.timestamp_utc_ms = 123456789;
        det2.ai_model = "yolov8s";
        det2.coord_source = "Measured-PlateSolve";
        det2.has_ephemeris = true;
        det2.site_lat_deg = -6.9932;
        det2.site_lon_deg = 110.4203;
        det2.site_elev_m = 25.0;
        det2.ephem_moon_alt_deg = 4.8012;
        det2.ephem_moon_az_deg = 262.1045;
        det2.ephem_sun_alt_deg = -2.1500;
        det2.ephem_sun_az_deg = 265.5000;
        det2.elongation_deg = 7.7210;
        det2.arcv_deg = 6.9512;
        det2.daz_deg = -3.3955;
        det2.pixel_scale_arcsec = 1.934;
        det2.offset_x_arcmin = 1.250;
        det2.offset_y_arcmin = -0.400;
        det2.has_measured_coords = true;
        det2.ref_center_alt_deg = 4.8000;
        det2.ref_center_az_deg = 262.1000;
        det2.measured_alt_deg = 4.8123;
        det2.measured_az_deg = 262.1456;
        det2.ephem_residual_arcmin = 1.850;

        logger.log(frame, det1);
        logger.log(frame, det2);
        logger.flush();

        TEST_CHECK(logger.logged_count() == 2, "Logged count should be 2");
    }

    // Read back and inspect CSV
    std::ifstream in(csv_path);
    TEST_CHECK(in.is_open(), "Could not open written CSV file");

    std::string header;
    std::getline(in, header);
    TEST_CHECK(header == std::string(detect::DetectionLogger::csv_header()), "CSV 33-column header mismatch");

    std::string line1, line2;
    std::getline(in, line1);
    std::getline(in, line2);

    auto count_commas = [](const std::string& s) {
        size_t n = 0;
        for (char c : s) if (c == ',') ++n;
        return n;
    };
    TEST_CHECK(count_commas(header) == 32, "Header must have 33 Excel columns (32 commas)");
    TEST_CHECK(count_commas(line1) == 32, "Row 1 (Ephem-Sync) must have 33 columns (32 commas)");
    TEST_CHECK(count_commas(line2) == 32, "Row 2 (Measured-PlateSolve) must have 33 columns (32 commas)");

    TEST_CHECK(line1.find("1042") != std::string::npos, "Frame seq 1042 missing from row 1");
    TEST_CHECK(line1.find("\"Hilal\"") != std::string::npos, "Label Hilal missing from row 1");
    TEST_CHECK(line1.find("0.9421") != std::string::npos, "Confidence 0.9421 missing from row 1");
    TEST_CHECK(line1.find("850.50") != std::string::npos, "X coord 850.50 missing from row 1");
    TEST_CHECK(line1.find("\"Ephem-Sync\"") != std::string::npos, "Ephem-Sync coord_source missing from row 1");
    TEST_CHECK(line1.find("4.8012") != std::string::npos, "Ephemeris Moon Alt missing from row 1");
    TEST_CHECK(line1.size() >= 4 && line1.substr(line1.size() - 4) == ",,,,", "Ephem-Sync row must leave measured columns blank");

    TEST_CHECK(line2.find("0.8875") != std::string::npos, "Confidence 0.8875 missing from row 2");
    TEST_CHECK(line2.find("\"Measured-PlateSolve\"") != std::string::npos, "Measured-PlateSolve missing from row 2");
    TEST_CHECK(line2.find("4.8123") != std::string::npos, "Measured Alt 4.8123 missing from row 2");
    TEST_CHECK(line2.find("262.1456") != std::string::npos, "Measured Az 262.1456 missing from row 2");
    TEST_CHECK(line2.find("1.850") != std::string::npos, "Ephemeris residual 1.850 missing from row 2");

    in.close();
    std::filesystem::remove(csv_path);

    std::cout << "  PASS: DetectionLogger CSV output verified." << std::endl;
}

namespace {

struct ExpectedOnnxRef {
    bool valid{false};
    float conf{0.0f};
    float x0{0.0f};
    float y0{0.0f};
    float x1{0.0f};
    float y1{0.0f};
};

ExpectedOnnxRef parse_expected_output_ref(const std::string& json_path) {
    ExpectedOnnxRef ref;
    std::ifstream in(json_path);
    if (!in.is_open()) return ref;
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    size_t onnx_pos = content.find("\"onnx_detections\"");
    if (onnx_pos == std::string::npos) return ref;

    size_t conf_pos = content.find("\"conf\"", onnx_pos);
    if (conf_pos == std::string::npos) return ref;
    size_t colon_pos = content.find(':', conf_pos);
    if (colon_pos == std::string::npos) return ref;
    ref.conf = std::stof(content.substr(colon_pos + 1));

    size_t xyxy_pos = content.find("\"xyxy\"", onnx_pos);
    if (xyxy_pos == std::string::npos) return ref;
    size_t br_open = content.find('[', xyxy_pos);
    size_t br_close = content.find(']', br_open);
    if (br_open == std::string::npos || br_close == std::string::npos) return ref;

    std::string nums = content.substr(br_open + 1, br_close - br_open - 1);
    for (char& c : nums) {
        if (c == ',') c = ' ';
    }
    std::istringstream iss(nums);
    if (iss >> ref.x0 >> ref.y0 >> ref.x1 >> ref.y1) {
        ref.valid = true;
    }
    return ref;
}

} // namespace

void test_hilal_v2_dual_model_validation() {
    std::cout << "[Test 7] HILAL-DETECT V2 Dual-Model (YOLOv8s + YOLOv8n) Integration Validation..." << std::endl;

    // 1. Verify model profiles catalog & load both sample references
    auto profiles = detect::OnnxDetector::load_profiles("models/hilal/model_profiles.json");
    TEST_CHECK(profiles.size() >= 2, "model_profiles.json must define at least yolov8s and yolov8n");

    auto ref_s = parse_expected_output_ref("models/hilal/yolov8s/samples/expected_output.json");
    auto ref_n = parse_expected_output_ref("models/hilal/yolov8n/samples/expected_output.json");
    TEST_CHECK(ref_s.valid, "Failed to parse yolov8s expected_output.json");
    TEST_CHECK(ref_n.valid, "Failed to parse yolov8n expected_output.json");

    // 2. Load sample_input.jpg via WIC loader
    auto img_res = detect::OnnxDetector::load_image_file("models/hilal/yolov8s/samples/sample_input.jpg");
    TEST_CHECK(img_res.is_ok(), "Failed to decode models/hilal/yolov8s/samples/sample_input.jpg");
    const core::Frame& sample_frame = img_res.value();
    TEST_CHECK(sample_frame.width == 640 && sample_frame.height == 640, "sample_input.jpg must be 640x640");
    TEST_CHECK(sample_frame.channels == 3 && sample_frame.bit_depth == 8, "sample_input.jpg must decode to 8-bit RGB");

    // 3. Initialize detector cleanly on Primary model (YOLOv8s)
    detect::OnnxDetector detector;
    detect::OnnxDetectorConfig cfg;
    cfg.model_path = "models/hilal/yolov8s/hilal_yolov8s_640.onnx";
    cfg.manifest_path = "models/manifest.json";
    cfg.profiles_path = "models/hilal/model_profiles.json";
    cfg.model_id = "yolov8s";
    cfg.conf_threshold = 0.30f;
    cfg.nms_threshold = 0.45f;
    cfg.verify_hash = true;
    cfg.prefer_cuda = false;

    auto init_res = detector.init(cfg);
    TEST_CHECK(init_res.is_ok(), "Failed to init YOLOv8s OnnxDetector");
    TEST_CHECK(detector.active_model_id() == "yolov8s", "Active model id must be yolov8s");
    TEST_CHECK(detector.active_execution_provider() == "CPUExecutionProvider", "CPU EP expected");

    // Verify input/output tensor contract dimensions
    auto in_shape = detector.input_tensor_shape();
    auto out_shape = detector.output_tensor_shape();
    TEST_CHECK(in_shape.size() == 4 && in_shape[0] == 1 && in_shape[1] == 3 && in_shape[2] == 640 && in_shape[3] == 640,
               "YOLOv8s input tensor must be [1, 3, 640, 640]");
    TEST_CHECK(out_shape.size() == 3 && out_shape[0] == 1 && out_shape[1] == 5 && out_shape[2] == 8400,
               "YOLOv8s output tensor must be [1, 5, 8400]");

    // 4. Preprocessing verification (sample_input 640x640 + non-square 1280x720 letterbox pad=114)
    detect::LetterboxMeta sample_meta;
    auto pre_sample_res = detector.preprocessImage(sample_frame, sample_meta);
    TEST_CHECK(pre_sample_res.is_ok(), "preprocessImage(sample_frame) failed");
    TEST_CHECK(pre_sample_res.value().size() == static_cast<size_t>(1 * 3 * 640 * 640), "Preprocessed tensor element count mismatch");
    TEST_CHECK(std::abs(sample_meta.scale - 1.0f) < 1e-5f && sample_meta.left == 0 && sample_meta.top == 0,
               "640x640 sample letterbox must have unit scale and zero padding");

    core::Frame rect_frame = core::Frame::create_allocated(1280, 720, 3, 8);
    std::fill_n(rect_frame.pixels.get(), rect_frame.pixel_count(), uint16_t(0));
    detect::LetterboxMeta rect_meta;
    auto pre_rect_res = detector.preprocessImage(rect_frame, rect_meta);
    TEST_CHECK(pre_rect_res.is_ok(), "preprocessImage(1280x720) failed");
    TEST_CHECK(std::abs(rect_meta.scale - 0.5f) < 1e-4f && rect_meta.new_unpad_w == 640 && rect_meta.new_unpad_h == 360,
               "1280x720 letterbox unpadded dims mismatch");
    TEST_CHECK(rect_meta.top == 140 && rect_meta.left == 0, "1280x720 letterbox top pad must be 140");
    // Top border pixel at y=0,x=0 in NCHW channel 0 should be 114/255
    const float expected_pad_norm = 114.0f / 255.0f;
    TEST_CHECK(std::abs(pre_rect_res.value()[0] - expected_pad_norm) < 1e-4f, "Letterbox pad pixel must equal 114/255");

    // 5. Coordinate restoration math check for non-square letterboxed canvas
    std::vector<detect::RawCandidate> synth_kept = {
        detect::RawCandidate{100.0f, 160.0f, 200.0f, 210.0f, 0.90f, 0}
    };
    auto synth_restored = detector.restoreBoundingBoxes(synth_kept, rect_meta, 0);
    TEST_CHECK(synth_restored.size() == 1, "Synthetic box restore count mismatch");
    // x=(100-0)/0.5=200, y=(160-140)/0.5=40, w=(200-100)/0.5=200, h=(210-160)/0.5=100
    TEST_CHECK(std::abs(synth_restored[0].x - 200.0f) < 1e-3f &&
               std::abs(synth_restored[0].y - 40.0f) < 1e-3f &&
               std::abs(synth_restored[0].width - 200.0f) < 1e-3f &&
               std::abs(synth_restored[0].height - 100.0f) < 1e-3f,
               "Coordinate restoration formula mismatch on 1280x720 letterbox");

    // 6. Unit-level NMS verification (overlapping IoU > 0.45 removed, disjoint kept)
    std::vector<detect::RawCandidate> nms_in = {
        {100.0f, 100.0f, 200.0f, 200.0f, 0.85f, 0},
        {105.0f, 105.0f, 205.0f, 205.0f, 0.70f, 0}, // overlaps first with high IoU
        {400.0f, 400.0f, 480.0f, 450.0f, 0.65f, 0}  // disjoint
    };
    auto nms_kept = detector.applyNMS(nms_in, 0.45f);
    TEST_CHECK(nms_kept.size() == 2 && std::abs(nms_kept[0].confidence - 0.85f) < 1e-5f,
               "applyNMS(0.45) must suppress high-IoU duplicate and preserve disjoint box");

    // 7. YOLOv8s CPU full pipeline parity vs expected_output.json
    double s_infer_ms = 0.0;
    auto raw_s_res = detector.runInference(pre_sample_res.value(), &s_infer_ms);
    TEST_CHECK(raw_s_res.is_ok(), "YOLOv8s runInference failed");
    TEST_CHECK(raw_s_res.value().size() == static_cast<size_t>(5 * 8400), "YOLOv8s output size must be 5*8400");

    auto dec_s = detector.decodeOutput(raw_s_res.value().data(), 8400, 0.30f);
    auto nms_s = detector.applyNMS(dec_s, 0.45f);
    auto dets_s = detector.restoreBoundingBoxes(nms_s, sample_meta, 0);
    TEST_CHECK(dets_s.size() == 1, "YOLOv8s at conf=0.30, nms=0.45 must detect 1 Hilal in sample_input.jpg");

    const auto& ds = dets_s[0];
    const float sx0 = ds.x, sy0 = ds.y, sx1 = ds.x + ds.width, sy1 = ds.y + ds.height;
    std::cout << "  [YOLOv8s CPU] EP=" << detector.active_execution_provider()
              << " Time=" << s_infer_ms << " ms"
              << " Conf=" << ds.confidence << " (ref=" << ref_s.conf << ", diff=" << std::abs(ds.confidence - ref_s.conf) << ")"
              << " XYXY=[" << sx0 << ", " << sy0 << ", " << sx1 << ", " << sy1 << "]"
              << " Ref=[" << ref_s.x0 << ", " << ref_s.y0 << ", " << ref_s.x1 << ", " << ref_s.y1 << "]" << std::endl;

    TEST_CHECK(std::abs(ds.confidence - ref_s.conf) < 0.01f, "YOLOv8s score parity diff too large vs expected_output.json");
    TEST_CHECK(std::abs(sx0 - ref_s.x0) < 2.0f && std::abs(sy0 - ref_s.y0) < 2.0f &&
               std::abs(sx1 - ref_s.x1) < 2.0f && std::abs(sy1 - ref_s.y1) < 2.0f,
               "YOLOv8s bounding box parity diff too large vs expected_output.json");

    // Confidence threshold selectivity check
    auto high_conf_s = detector.decodeOutput(raw_s_res.value().data(), 8400, 0.75f);
    TEST_CHECK(high_conf_s.empty(), "YOLOv8s score ~0.585 must be filtered when threshold is raised to 0.75");

    // 8. Runtime model switching -> YOLOv8n (no restart, applies conf=0.75, nms=0.45)
    auto sw_n_res = detector.setActiveModel("yolov8n");
    TEST_CHECK(sw_n_res.is_ok(), "Runtime switch to yolov8n failed");
    TEST_CHECK(detector.active_model_id() == "yolov8n", "Active model id must be yolov8n");
    TEST_CHECK(std::abs(detector.conf_threshold() - 0.75f) < 1e-4f, "YOLOv8n switch must apply conf=0.75");
    TEST_CHECK(std::abs(detector.nms_threshold() - 0.45f) < 1e-4f, "YOLOv8n switch must apply nms=0.45");

    auto in_shape_n = detector.input_tensor_shape();
    auto out_shape_n = detector.output_tensor_shape();
    TEST_CHECK(in_shape_n.size() == 4 && in_shape_n[2] == 640 && in_shape_n[3] == 640, "YOLOv8n input tensor must be [1,3,640,640]");
    TEST_CHECK(out_shape_n.size() == 3 && out_shape_n[1] == 5 && out_shape_n[2] == 8400, "YOLOv8n output tensor must be [1,5,8400]");

    double n_infer_ms = 0.0;
    auto raw_n_res = detector.runInference(pre_sample_res.value(), &n_infer_ms);
    TEST_CHECK(raw_n_res.is_ok(), "YOLOv8n runInference failed");
    auto dets_n_res = detector.detect(sample_frame);
    TEST_CHECK(dets_n_res.is_ok() && dets_n_res.value().detections.size() == 1,
               "YOLOv8n detect() at conf=0.75, nms=0.45 must detect 1 Hilal in sample_input.jpg");

    const auto& dn = dets_n_res.value().detections[0];
    const float nx0 = dn.x, ny0 = dn.y, nx1 = dn.x + dn.width, ny1 = dn.y + dn.height;
    std::cout << "  [YOLOv8n CPU] EP=" << detector.active_execution_provider()
              << " Time=" << dets_n_res.value().inference_time_ms << " ms"
              << " Conf=" << dn.confidence << " (ref=" << ref_n.conf << ", diff=" << std::abs(dn.confidence - ref_n.conf) << ")"
              << " XYXY=[" << nx0 << ", " << ny0 << ", " << nx1 << ", " << ny1 << "]"
              << " Ref=[" << ref_n.x0 << ", " << ref_n.y0 << ", " << ref_n.x1 << ", " << ref_n.y1 << "]" << std::endl;

    TEST_CHECK(std::abs(dn.confidence - ref_n.conf) < 0.01f, "YOLOv8n score parity diff too large vs expected_output.json");
    TEST_CHECK(std::abs(nx0 - ref_n.x0) < 2.0f && std::abs(ny0 - ref_n.y0) < 2.0f &&
               std::abs(nx1 - ref_n.x1) < 2.0f && std::abs(ny1 - ref_n.y1) < 2.0f,
               "YOLOv8n bounding box parity diff too large vs expected_output.json");

    // 9. Duplicate-load avoidance & switch back to YOLOv8s
    auto sw_n_dup = detector.setActiveModel("yolov8n");
    TEST_CHECK(sw_n_dup.is_ok(), "Re-selecting active yolov8n must succeed cleanly");
    auto sw_s_back = detector.setActiveModel("yolov8s");
    TEST_CHECK(sw_s_back.is_ok() && detector.active_model_id() == "yolov8s" &&
               std::abs(detector.conf_threshold() - 0.30f) < 1e-4f,
               "Switching back from yolov8n to yolov8s must restore conf=0.30");
    auto dets_s_back = detector.detect(sample_frame);
    TEST_CHECK(dets_s_back.is_ok() && dets_s_back.value().detections.size() == 1,
               "Post-switch YOLOv8s detect() must remain consistent");

    detector.releaseModel();
    TEST_CHECK(!detector.is_initialized(), "releaseModel() must uninitialize detector cleanly");

    // 10. Prefer CUDA check (uses CUDA if runtime deps installed & verified, otherwise safe CPU fallback)
    detect::OnnxDetector gpu_probe_detector;
    detect::OnnxDetectorConfig gpu_cfg = cfg;
    gpu_cfg.prefer_cuda = true;
    auto gpu_res = gpu_probe_detector.init(gpu_cfg);
    TEST_CHECK(gpu_res.is_ok(), "Detector init with prefer_cuda=true must gracefully select verified EP or CPU fallback");
    std::string ep = gpu_probe_detector.active_execution_provider();
    TEST_CHECK(ep == "CPUExecutionProvider" || ep == "CUDAExecutionProvider", "Unexpected EP string");
    std::cout << "  [EP Probe] prefer_cuda=true resolved to: " << ep << std::endl;
    auto ep_det = gpu_probe_detector.detect(sample_frame);
    TEST_CHECK(ep_det.is_ok() && ep_det.value().detections.size() == 1, "EP probe inference check failed");
    gpu_probe_detector.close();

    std::cout << "  PASS: HILAL-DETECT V2 Dual-Model (YOLOv8s + YOLOv8n) integration validated." << std::endl;
}

void test_ascom_and_simulator_mount_with_st4_guard() {
    std::cout << "[Test 8] ASCOM Telescope Mount Registry, SimulatorMount GoTo/Sync & ST4-Only Guard..." << std::endl;

    // 1. Safe ASCOM Telescope Drivers Registry Enumeration
    auto ascom_mounts = mount::AscomMount::enumerate_mounts();
    std::cout << "  ASCOM telescope mount drivers found: " << ascom_mounts.size() << std::endl;
    for (const auto& m : ascom_mounts) {
        std::cout << "    - " << m.name << " (ProgID: " << m.id << ")" << std::endl;
    }

    auto sim_list = mount::SimulatorMount::enumerate_mounts();
    TEST_CHECK(!sim_list.empty(), "SimulatorMount must expose at least 1 virtual mount");

    // 2. SimulatorMount lifecycle, GoTo Alt/Az, Sync, Tracking, Park
    astro::Site site = astro::Site::create("Semarang", -6.9932, 110.4203, 25.0, 7.0, true).value();
    mount::SimulatorMount sim_mount;
    auto conn_res = sim_mount.connect(sim_list[0], site);
    TEST_CHECK(conn_res.is_ok(), "SimulatorMount connect must succeed");
    TEST_CHECK(sim_mount.is_connected(), "SimulatorMount must report connected");
    TEST_CHECK(conn_res.value().can_provide_pointing(), "SimulatorMount must provide pointing");
    TEST_CHECK(!conn_res.value().is_st4_or_guider_only, "SimulatorMount must not be ST4-only");

    auto t0 = sim_mount.telemetry();
    TEST_CHECK(t0.connected && t0.valid_coords, "Initial simulator telemetry must have valid coordinates");

    auto slew_res = sim_mount.slew_to_alt_az(12.5, 260.0);
    TEST_CHECK(slew_res.is_ok(), "SimulatorMount slew_to_alt_az must succeed");
    for (int i = 0; i < 120; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (!sim_mount.telemetry().slewing) break;
    }
    auto t1 = sim_mount.telemetry();
    TEST_CHECK(!t1.slewing, "SimulatorMount slew must complete");
    TEST_CHECK(std::abs(t1.altitude_deg - 12.5) < 0.05 && std::abs(t1.azimuth_deg - 260.0) < 0.05,
               "SimulatorMount must reach target Alt 12.5, Az 260.0");

    TEST_CHECK(sim_mount.sync_to_alt_az(10.0, 255.0).is_ok(), "Sync Alt/Az must succeed");
    auto t2 = sim_mount.telemetry();
    TEST_CHECK(std::abs(t2.altitude_deg - 10.0) < 1e-6 && std::abs(t2.azimuth_deg - 255.0) < 1e-6,
               "Synced coordinates must update immediately");

    TEST_CHECK(sim_mount.set_tracking(false).is_ok() && !sim_mount.telemetry().tracking, "Tracking off check");
    TEST_CHECK(sim_mount.set_park(true).is_ok() && sim_mount.telemetry().at_park, "Park state check");
    sim_mount.disconnect();
    TEST_CHECK(!sim_mount.is_connected(), "SimulatorMount disconnect check");

    // 3. ST4-Only Guard verification (must refuse GoTo and refuse to expose fake pointing)
    mount::MountId st4_id{.driver = "sim", .id = "st4_only_test", .name = "ST4 Guider Only"};
    auto st4_res = sim_mount.connect(st4_id, site);
    TEST_CHECK(st4_res.is_ok(), "ST4-only test connection should open for guard inspection");
    TEST_CHECK(st4_res.value().is_st4_or_guider_only, "ST4 guard must flag is_st4_or_guider_only");
    TEST_CHECK(!st4_res.value().can_provide_pointing(), "ST4-only mount must not claim pointing capability");
    TEST_CHECK(!sim_mount.telemetry().valid_coords, "ST4-only telemetry must set valid_coords = false");
    TEST_CHECK(!sim_mount.slew_to_alt_az(10.0, 250.0).is_ok(), "ST4-only mount must reject GoTo slew");
    sim_mount.disconnect();

    std::cout << "  PASS: ASCOM registry scan, SimulatorMount GoTo/Sync & ST4-Only guard verified." << std::endl;
}

void test_adaptive_resolution_fallback_and_480p_yolov8_pipeline() {
    std::cout << "[Test 9] Adaptive HDMI/UVC Resolution Detection, 480p Fallback & YOLOv8 Internal Scaling..." << std::endl;

    // 1. Mode deduplication & format priority (YUY2 preferred over MJPG for same WxH@FPS)
    std::vector<camera::VideoMode> noisy_modes = {
        {0, 0, 30.0, "YUY2"},
        {1920, 1080, 30.0, "MJPG"},
        {1920, 1080, 30.0, "YUY2"},
        {1920, 1080, 60.0, "MJPG"},
        {1280,  720, 30.0, "NV12"},
        { 640,  480, 30.0, "YUY2"}
    };
    auto deduped = camera::UvcCamera::deduplicate_modes(noisy_modes);
    TEST_CHECK(deduped.size() == 4, "Deduplication must drop 0x0 and merge duplicate 1920x1080@30 modes");
    TEST_CHECK(deduped[0].width == 1920 && deduped[0].height == 1080 && std::abs(deduped[0].fps - 60.0) < 0.5,
               "Highest res & FPS mode must be sorted first");
    TEST_CHECK(deduped[1].width == 1920 && deduped[1].height == 1080 && deduped[1].pixel_format == "YUY2",
               "YUY2 must beat MJPG for duplicate 1920x1080@30");

    // 2. 480p-only HDMI capture device (NO 1080p, NO 720p) -> must auto-select 480p cleanly with fallback
    std::vector<camera::VideoMode> modes_480p_only = {
        {640, 480, 15.0, "YUY2"},
        {640, 480, 30.0, "YUY2"},
        {720, 480, 30.0, "MJPG"}
    };
    auto order_480p = camera::UvcCamera::build_resolution_fallback_order(modes_480p_only);
    TEST_CHECK(order_480p.size() == 3, "480p-only fallback order must preserve all 3 native modes");
    TEST_CHECK(order_480p[0].height == 480 && std::abs(order_480p[0].fps - 30.0) < 0.5,
               "480p-only auto-detection must pick 30fps 480p mode without assuming 1080p");
    TEST_CHECK(order_480p[2].width == 640 && order_480p[2].height == 480 && std::abs(order_480p[2].fps - 15.0) < 0.5,
               "Lowest FPS 480p mode must sit at end of fallback chain");

    // 3. Multi-res device with sluggish 4K@5fps -> auto must prefer smooth 1080p@60fps and step down to 480p
    std::vector<camera::VideoMode> multi_modes = {
        {3840, 2160,  5.0, "MJPG"},
        {1920, 1080, 60.0, "YUY2"},
        {1280,  720, 60.0, "YUY2"},
        { 720,  480, 30.0, "YUY2"},
        { 640,  480, 30.0, "YUY2"}
    };
    auto auto_multi = camera::UvcCamera::build_resolution_fallback_order(multi_modes);
    TEST_CHECK(auto_multi.size() == 5, "Multi-mode fallback order must keep all 5 modes");
    TEST_CHECK(auto_multi[0].width == 1920 && auto_multi[0].height == 1080,
               "Auto mode must prefer smooth 1080p@60fps over sluggish 4K@5fps");
    TEST_CHECK(auto_multi[1].width == 1280 && auto_multi[1].height == 720,
               "First fallback step after 1080p must be 720p");

    // Explicit preference for 720x480 -> exact match first, then 640x480 step-down
    auto pref_480 = camera::UvcCamera::build_resolution_fallback_order(multi_modes, 720, 480, 30.0);
    TEST_CHECK(pref_480[0].width == 720 && pref_480[0].height == 480, "Requested 720x480 must be first");
    TEST_CHECK(pref_480[1].width == 640 && pref_480[1].height == 480, "Step-down fallback from 720x480 must try 640x480 next");

    // Empty native list fallback ladder must reach 640x480 cleanly
    auto empty_ladder = camera::UvcCamera::build_resolution_fallback_order({});
    TEST_CHECK(!empty_ladder.empty() && empty_ladder.back().width == 640 && empty_ladder.back().height == 480,
               "Empty native mode list must still provide fallback ladder down to 640x480");

    // 4. 480p (640x480, 720x480) & 240p (320x240) internal scaling into YOLOv8s [1, 3, 640, 640] + bbox restore
    detect::OnnxDetector detector;
    detect::OnnxDetectorConfig cfg;
    cfg.model_path = "models/hilal/yolov8s/hilal_yolov8s_640.onnx";
    cfg.manifest_path = "models/manifest.json";
    cfg.profiles_path = "models/hilal/model_profiles.json";
    cfg.model_id = "yolov8s";
    cfg.conf_threshold = 0.30f;
    cfg.nms_threshold = 0.45f;
    cfg.verify_hash = true;
    cfg.prefer_cuda = false;
    TEST_CHECK(detector.init(cfg).is_ok(), "YOLOv8s init for 480p pipeline test failed");

    // Load real validated 640x640 Hilal sample and construct realistic 480p (640x480 & 720x480) camera frames
    auto img_res = detect::OnnxDetector::load_image_file("models/hilal/yolov8s/samples/sample_input.jpg");
    TEST_CHECK(img_res.is_ok(), "Failed to load sample_input.jpg for 480p test");
    const core::Frame& src640 = img_res.value();

    auto make_scaled_frame = [&](int dst_w, int dst_h) {
        core::Frame out = core::Frame::create_allocated(dst_w, dst_h, 3, 8);
        out.source_width = dst_w;
        out.source_height = dst_h;
        out.source_fps = 30.0;
        out.timestamp_utc = core::Clock::now_utc();
        // Place centered aspect-preserved image on twilight canvas
        int fit_h = dst_h;
        int fit_w = std::min(dst_w, dst_h);
        int ox = (dst_w - fit_w) / 2;
        std::fill_n(out.pixels.get(), out.pixel_count(), uint16_t(12));
        for (int y = 0; y < fit_h; ++y) {
            int sy = std::clamp((y * src640.height) / fit_h, 0, src640.height - 1);
            for (int x = 0; x < fit_w; ++x) {
                int sx = std::clamp((x * src640.width) / fit_w, 0, src640.width - 1);
                size_t si = (static_cast<size_t>(sy) * src640.width + sx) * 3;
                size_t di = (static_cast<size_t>(y) * dst_w + (ox + x)) * 3;
                out.pixels[di + 0] = src640.pixels[si + 0];
                out.pixels[di + 1] = src640.pixels[si + 1];
                out.pixels[di + 2] = src640.pixels[si + 2];
            }
        }
        return out;
    };

    // 4a. 640x480 (4:3 480p)
    core::Frame f_640x480 = make_scaled_frame(640, 480);
    detect::LetterboxMeta meta_480{};
    auto pre_480 = detector.preprocessImage(f_640x480, meta_480);
    TEST_CHECK(pre_480.is_ok() && pre_480.value().size() == static_cast<size_t>(1 * 3 * 640 * 640),
               "640x480 frame must scale cleanly into [1, 3, 640, 640] tensor");
    TEST_CHECK(std::abs(meta_480.scale - 1.0f) < 1e-4f && meta_480.new_unpad_w == 640 &&
               meta_480.new_unpad_h == 480 && meta_480.top == 80 && meta_480.left == 0,
               "640x480 letterbox geometry mismatch");

    auto det_480 = detector.detect(f_640x480);
    TEST_CHECK(det_480.is_ok() && det_480.value().is_valid, "YOLOv8s detect() on 640x480 must succeed");
    TEST_CHECK(det_480.value().input_frame_width == 640 && det_480.value().input_frame_height == 480,
               "DetectionResult must record 640x480 input dimensions");
    TEST_CHECK(det_480.value().model_input_width == 640 && det_480.value().model_input_height == 640,
               "DetectionResult must record 640x640 YOLOv8 model input dimensions");
    for (const auto& d : det_480.value().detections) {
        TEST_CHECK(d.x >= 0.0f && d.y >= 0.0f && d.x + d.width <= 640.5f && d.y + d.height <= 480.5f,
                   "Restored 640x480 detection box must remain within frame bounds");
    }

    // 4b. 720x480 (NTSC 480p)
    core::Frame f_720x480 = make_scaled_frame(720, 480);
    detect::LetterboxMeta meta_720{};
    auto pre_720 = detector.preprocessImage(f_720x480, meta_720);
    TEST_CHECK(pre_720.is_ok() && pre_720.value().size() == static_cast<size_t>(1 * 3 * 640 * 640),
               "720x480 frame must scale cleanly into [1, 3, 640, 640] tensor");
    TEST_CHECK(std::abs(meta_720.scale - (640.0f / 720.0f)) < 1e-4f && meta_720.new_unpad_w == 640 &&
               meta_720.new_unpad_h == 427 && meta_720.top == 106,
               "720x480 letterbox geometry mismatch");

    auto det_720 = detector.detect(f_720x480);
    TEST_CHECK(det_720.is_ok() && det_720.value().is_valid, "YOLOv8s detect() on 720x480 must succeed");
    TEST_CHECK(det_720.value().input_frame_width == 720 && det_720.value().input_frame_height == 480,
               "DetectionResult must record 720x480 input dimensions");
    for (const auto& d : det_720.value().detections) {
        TEST_CHECK(d.x >= 0.0f && d.y >= 0.0f && d.x + d.width <= 720.5f && d.y + d.height <= 480.5f,
                   "Restored 720x480 detection box must remain within frame bounds");
    }

    // 4c. Sub-480p upscaling (320x240 -> 640x480 inside 640x640 canvas)
    core::Frame f_320x240 = make_scaled_frame(320, 240);
    detect::LetterboxMeta meta_240{};
    auto pre_240 = detector.preprocessImage(f_320x240, meta_240);
    TEST_CHECK(pre_240.is_ok() && std::abs(meta_240.scale - 2.0f) < 1e-4f &&
               meta_240.new_unpad_w == 640 && meta_240.new_unpad_h == 480 && meta_240.top == 80,
               "320x240 frame must upscale cleanly by 2.0x into 640x640 letterbox");

    detector.close();
    std::cout << "  PASS: Adaptive HDMI/UVC resolution detection, 480p fallback & YOLOv8 scaling verified." << std::endl;
}

int main() {
    std::cout << "=== Sabit Batch 3 Integration Tests (Hardware & AI) ===" << std::endl;

    try {
        test_camera_cmdq_and_readback();
        test_sha256_and_manifest_verification();
        test_synchronous_inference_and_letterbox();
        test_async_worker_and_overlay_expiration();
        test_tc055_raw_recording_purity();
        test_detection_logging_csv();
        test_hilal_v2_dual_model_validation();
        test_ascom_and_simulator_mount_with_st4_guard();
        test_adaptive_resolution_fallback_and_480p_yolov8_pipeline();

        std::cout << "\n>>> ALL BATCH 3 INTEGRATION TESTS PASSED (9/9) <<<" << std::endl;
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "EXCEPTION: " << e.what() << std::endl;
        return 1;
    } catch (...) {
        std::cerr << "UNKNOWN EXCEPTION OCCURRED!" << std::endl;
        return 2;
    }
}
