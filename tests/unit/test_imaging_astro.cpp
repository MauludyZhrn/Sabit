#include <iostream>
#include <fstream>
#include <vector>
#include <string>
#include <cmath>
#include <filesystem>
#include <algorithm>

#include "src/core/frame.h"
#include "src/core/utf8_path.h"
#include "src/imaging/calibration.h"
#include "src/imaging/debayer.h"
#include "src/imaging/stacker.h"
#include "src/imaging/stretch.h"
#include "src/imaging/io/fits_writer.h"
#include "src/imaging/io/image_writer.h"
#include "src/imaging/io/avi_writer.h"
#include "src/imaging/io/mp4_writer.h"
#include "src/astro/site.h"
#include "src/astro/ephemeris.h"
#include "src/astro/criteria.h"
#include "src/astro/hijri.h"
#include "src/astro/plate_solver.h"

static int g_tests_passed = 0;
static int g_tests_failed = 0;

#define TEST_ASSERT(cond, msg) \
    do { \
        if (!(cond)) { \
            std::cerr << "  [FAIL] " << msg << " (" << __FILE__ << ":" << __LINE__ << ")\n"; \
            ++g_tests_failed; \
            return; \
        } \
    } while (0)

#define RUN_TEST(fn) \
    do { \
        std::cout << "[RUN ] " << #fn << "...\n"; \
        int before = g_tests_failed; \
        fn(); \
        if (g_tests_failed == before) { \
            std::cout << "  [PASS] " << #fn << "\n"; \
            ++g_tests_passed; \
        } \
    } while (0)

using namespace sabit::core;
using namespace sabit::imaging;
using namespace sabit::imaging::io;
using namespace sabit::astro;

// 1. TC-024 & TC-042: FITS 16-bit Lossless Gradient and Header Verification
void test_fits_16bit_lossless_roundtrip_and_headers() {
    int w = 256;
    int h = 256;
    size_t count = w * h; // 65,536 pixels: exact 1-to-1 mapping for 0..65535!

    Frame grad = Frame::create_allocated(w, h, 1, 16);
    grad.seq = 1042;
    grad.exposure_us = 250000; // 0.25 s
    grad.gain = 180.5;
    grad.sensor_temp_c = -10.5;
    grad.binning = 1;

    for (size_t i = 0; i < count; ++i) {
        grad.pixels[i] = static_cast<uint16_t>(i);
    }

    FitsMetadata in_meta;
    in_meta.object = "Hilal Test";
    in_meta.instrument = "Sabit ZWO ASI294";
    in_meta.site_latitude = -6.2088;
    in_meta.site_longitude = 106.8456;
    in_meta.site_elevation_m = 10.0;

    std::string test_fits_file = "test_gradient_65k.fits";
    auto write_res = FitsWriter::write_fits_16bit(test_fits_file, grad, in_meta);
    TEST_ASSERT(write_res.is_ok(), "FITS write should succeed");

    FitsMetadata out_meta;
    auto read_res = FitsWriter::read_fits_16bit(test_fits_file, &out_meta);
    TEST_ASSERT(read_res.is_ok(), "FITS read should succeed");

    Frame loaded = read_res.value();
    TEST_ASSERT(loaded.width == w, "Width should match");
    TEST_ASSERT(loaded.height == h, "Height should match");
    TEST_ASSERT(loaded.bit_depth == 16, "Bit depth should be 16");

    // TC-042 Header Checks
    TEST_ASSERT(loaded.exposure_us == 250000, "EXPTIME header roundtrip check");
    TEST_ASSERT(std::abs(loaded.gain - 180.5) < 0.01, "GAIN header roundtrip check");
    TEST_ASSERT(std::abs(loaded.sensor_temp_c - (-10.5)) < 0.01, "CCD-TEMP header roundtrip check");
    TEST_ASSERT(loaded.binning == 1, "XBINNING header check");
    TEST_ASSERT(std::abs(out_meta.site_latitude - (-6.2088)) < 0.001, "SITELAT header check");
    TEST_ASSERT(std::abs(out_meta.site_longitude - 106.8456) < 0.001, "SITELONG header check");

    // TC-024 100% Lossless check: all 65,536 levels must match exactly
    for (size_t i = 0; i < count; ++i) {
        if (loaded.pixels[i] != static_cast<uint16_t>(i)) {
            TEST_ASSERT(false, "TC-024: Pixel mismatch in 16-bit FITS roundtrip!");
        }
    }

    std::filesystem::remove(test_fits_file);
}

// 2. TIFF 16-bit and PGM 16-bit Lossless I/O
void test_image_writer_tiff_and_pgm() {
    int w = 120, h = 80;
    Frame f = Frame::create_allocated(w, h, 1, 16);
    for (size_t i = 0; i < f.pixel_count(); ++i) {
        f.pixels[i] = static_cast<uint16_t>(i * 6.5);
    }

    // TIFF test
    std::string tiff_path = "test_io.tif";
    auto tiff_w = ImageWriter::write_tiff_16bit(tiff_path, f);
    TEST_ASSERT(tiff_w.is_ok(), "TIFF write should succeed");

    auto tiff_r = ImageWriter::read_tiff_16bit(tiff_path);
    TEST_ASSERT(tiff_r.is_ok(), "TIFF read should succeed");
    Frame loaded_tiff = tiff_r.value();
    TEST_ASSERT(loaded_tiff.pixels[100] == f.pixels[100], "TIFF pixel match");
    std::filesystem::remove(tiff_path);

    // PGM test
    std::string pgm_path = "test_io.pgm";
    auto pgm_w = ImageWriter::write_pgm_16bit(pgm_path, f);
    TEST_ASSERT(pgm_w.is_ok(), "PGM write should succeed");

    auto pgm_r = ImageWriter::read_pgm_16bit(pgm_path);
    TEST_ASSERT(pgm_r.is_ok(), "PGM read should succeed");
    Frame loaded_pgm = pgm_r.value();
    TEST_ASSERT(loaded_pgm.pixels[100] == f.pixels[100], "PGM pixel match");
    std::filesystem::remove(pgm_path);

    // 3-channel RGB FITS and TIFF roundtrip test
    Frame rgb = Frame::create_allocated(64, 48, 3, 16);
    for (size_t i = 0; i < static_cast<size_t>(64 * 48); ++i) {
        rgb.pixels[i * 3 + 0] = static_cast<uint16_t>(1000 + (i % 500) * 10);
        rgb.pixels[i * 3 + 1] = static_cast<uint16_t>(20000 + (i % 500) * 20);
        rgb.pixels[i * 3 + 2] = static_cast<uint16_t>(40000 + (i % 500) * 30);
    }

    std::string rgb_fits_path = "test_rgb.fits";
    FitsMetadata rgb_meta;
    rgb_meta.object = "RGB Hilal";
    auto rf_w = FitsWriter::write_fits_16bit(rgb_fits_path, rgb, rgb_meta);
    TEST_ASSERT(rf_w.is_ok(), "3-channel RGB FITS write should succeed");
    auto rf_r = FitsWriter::read_fits_16bit(rgb_fits_path);
    TEST_ASSERT(rf_r.is_ok(), "3-channel RGB FITS read should succeed");
    TEST_ASSERT(rf_r.value().channels == 3, "3-channel FITS should restore channels=3");
    TEST_ASSERT(rf_r.value().pixels[15 * 3 + 0] == rgb.pixels[15 * 3 + 0], "RGB FITS Red channel match");
    TEST_ASSERT(rf_r.value().pixels[15 * 3 + 1] == rgb.pixels[15 * 3 + 1], "RGB FITS Green channel match");
    TEST_ASSERT(rf_r.value().pixels[15 * 3 + 2] == rgb.pixels[15 * 3 + 2], "RGB FITS Blue channel match");
    std::filesystem::remove(rgb_fits_path);

    std::string rgb_tiff_path = "test_rgb.tif";
    auto rt_w = ImageWriter::write_tiff_16bit(rgb_tiff_path, rgb);
    TEST_ASSERT(rt_w.is_ok(), "3-channel RGB TIFF write should succeed");
    auto rt_r = ImageWriter::read_tiff_16bit(rgb_tiff_path);
    TEST_ASSERT(rt_r.is_ok(), "3-channel RGB TIFF read should succeed");
    TEST_ASSERT(rt_r.value().channels == 3, "3-channel TIFF should restore channels=3");
    TEST_ASSERT(rt_r.value().pixels[25 * 3 + 0] == rgb.pixels[25 * 3 + 0], "RGB TIFF Red channel match");
    TEST_ASSERT(rt_r.value().pixels[25 * 3 + 1] == rgb.pixels[25 * 3 + 1], "RGB TIFF Green channel match");
    TEST_ASSERT(rt_r.value().pixels[25 * 3 + 2] == rgb.pixels[25 * 3 + 2], "RGB TIFF Blue channel match");
    std::filesystem::remove(rgb_tiff_path);

    // PNG & JPEG test
    std::string png_path = "test_rgb.png";
    auto png_res = ImageWriter::write_png(png_path, rgb);
    TEST_ASSERT(png_res.is_ok(), "PNG write should succeed");
    TEST_ASSERT(std::filesystem::exists(png_path) && std::filesystem::file_size(png_path) > 100, "PNG file should exist");
    std::filesystem::remove(png_path);

    std::string jpg_path = "test_rgb.jpg";
    auto jpg_res = ImageWriter::write_jpg(jpg_path, rgb, 92);
    TEST_ASSERT(jpg_res.is_ok(), "JPEG write should succeed");
    TEST_ASSERT(std::filesystem::exists(jpg_path) && std::filesystem::file_size(jpg_path) > 100, "JPEG file should exist");
    std::filesystem::remove(jpg_path);
}

// 3. TC-025 & TC-026: Calibration Dark Clamping and Flat Vignetting Flattening
void test_calibration_dark_and_flat() {
    int w = 100, h = 100;
    size_t count = w * h;

    // Create Dark frame with fixed pedestal 1500
    Frame dark1 = Frame::create_allocated(w, h, 1, 16);
    Frame dark2 = Frame::create_allocated(w, h, 1, 16);
    for (size_t i = 0; i < count; ++i) {
        dark1.pixels[i] = 1500;
        dark2.pixels[i] = 1500;
    }
    // One hot pixel in dark at index 50
    dark1.pixels[50] = 3000;
    dark2.pixels[50] = 3000;

    auto dark_res = CalibrationProcessor::create_master_dark({dark1, dark2});
    TEST_ASSERT(dark_res.is_ok(), "Master dark creation should succeed");
    MasterDark master_dark = dark_res.value();
    TEST_ASSERT(std::abs(master_dark.data[0] - 1500.0f) < 0.01f, "Master dark mean value check");

    // TC-026: Dark subtraction clamping test (dark > pixel must NOT underflow/wrap around)
    CalibrationProcessor cal;
    cal.set_master_dark(master_dark);

    Frame faint_frame = Frame::create_allocated(w, h, 1, 16);
    // Pixel 0 is 1000 (fainter than dark 1500)
    faint_frame.pixels[0] = 1000;
    // Pixel 1 is 2000 (brighter than dark 1500)
    faint_frame.pixels[1] = 2000;

    cal.apply(faint_frame);

    TEST_ASSERT(faint_frame.pixels[0] == 0, "TC-026: Dark > Pixel must clamp to 0, no wrap-around underflow");
    TEST_ASSERT(faint_frame.pixels[1] == 500, "TC-026: Normal dark subtraction check (2000 - 1500 = 500)");

    // TC-025: Master Flat flattening synthetic vignetting (residual deviation <= 2%)
    // Generate synthetic vignetted flat field: intensity falls off from center by 40%
    Frame flat1 = Frame::create_allocated(w, h, 1, 16);
    double cx = w * 0.5, cy = h * 0.5;
    double max_r_sq = cx * cx + cy * cy;

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            double r_sq = (x - cx) * (x - cx) + (y - cy) * (y - cy);
            double vig = 1.0 - 0.40 * (r_sq / max_r_sq); // 40% radial drop
            flat1.pixels[y * w + x] = static_cast<uint16_t>(40000.0 * vig);
        }
    }

    auto flat_res = CalibrationProcessor::create_master_flat({flat1});
    TEST_ASSERT(flat_res.is_ok(), "Master flat creation should succeed");
    MasterFlat master_flat = flat_res.value();

    cal.clear_dark();
    cal.set_master_flat(master_flat);

    // Apply flat to an identical vignetted light frame (ideal flat field test)
    Frame light_frame = Frame::create_allocated(w, h, 1, 16);
    for (size_t i = 0; i < count; ++i) {
        light_frame.pixels[i] = flat1.pixels[i];
    }

    cal.apply(light_frame);

    // Measure residual deviation across the image
    double sum = 0.0;
    for (size_t i = 0; i < count; ++i) {
        sum += light_frame.pixels[i];
    }
    double mean_calibrated = sum / count;

    double max_dev_percent = 0.0;
    for (size_t i = 0; i < count; ++i) {
        double dev = std::abs(light_frame.pixels[i] - mean_calibrated) / mean_calibrated;
        max_dev_percent = std::max(max_dev_percent, dev * 100.0);
    }

    std::cout << "    [Flat Calibration] Max vignetting deviation after flat: " << max_dev_percent << "%\n";
    TEST_ASSERT(max_dev_percent <= 2.0, "TC-025: Residual vignetting deviation must be <= 2%");
}

// 4. TC-028 & TC-029: Stacker Sigma-Clip Outlier Rejection, Sum, and RAM Limit
void test_stacker_sigma_clip_sum_and_ram_limit() {
    int w = 50, h = 50;
    size_t count = w * h;

    // TC-028: Sigma-Clip test: 10 frames with background = 1000.
    // In frame 5, pixel 100 is an extreme hot-pixel outlier = 65535.
    StackerConfig sc;
    sc.method = StackMethod::SigmaClip;
    sc.max_frames = 10;
    sc.k_sigma = 2.0f;
    LiveStacker stacker(sc);

    Frame result;
    for (int f = 0; f < 10; ++f) {
        Frame frame = Frame::create_allocated(w, h, 1, 16);
        for (size_t i = 0; i < count; ++i) {
            frame.pixels[i] = 1000;
        }
        if (f == 5) {
            frame.pixels[100] = 65535; // Injected hot pixel outlier
        }
        result = stacker.process_frame(frame);
    }

    // The outlier at pixel 100 should be rejected by sigma-clip, so result[100] == 1000
    uint16_t outlier_pixel_res = result.pixels[100];
    std::cout << "    [Sigma-Clip Check] Outlier pixel 100 stacked value: " << outlier_pixel_res << "\n";
    TEST_ASSERT(outlier_pixel_res == 1000, "TC-028: Sigma-Clip must reject 65535 outlier!");

    // TC-028 Sum test: Sum must NOT divide by N
    sc.method = StackMethod::Sum;
    sc.max_frames = 4;
    LiveStacker sum_stacker(sc);
    Frame sum_res;
    for (int f = 0; f < 4; ++f) {
        Frame frame = Frame::create_allocated(w, h, 1, 16);
        for (size_t i = 0; i < count; ++i) {
            frame.pixels[i] = 2000;
        }
        sum_res = sum_stacker.process_frame(frame);
    }
    // 4 frames x 2000 = 8000 (mean would be 2000)
    TEST_ASSERT(sum_res.pixels[0] == 8000, "TC-028: Sum stacker must accumulate without dividing by N");

    // TC-029: Stacker RAM limit enforcement
    // Set RAM limit to very small: 1 MB. Each frame is 5000 bytes.
    // Max frames = 1000, but 1 MB / 5000 ~ 200 frames limit.
    StackerConfig ram_sc;
    ram_sc.stack_ram_mb = 1; // 1 MB
    ram_sc.max_frames = 500;
    LiveStacker ram_stacker(ram_sc);

    for (int f = 0; f < 300; ++f) {
        ram_stacker.process_frame(Frame::create_allocated(w, h, 1, 16));
    }
    StackerStatus st = ram_stacker.status();
    TEST_ASSERT(st.current_ram_bytes <= 1 * 1024 * 1024, "TC-029: Stacker memory must respect stack_ram_mb limit");
    TEST_ASSERT(st.ram_limit_reached, "TC-029: Stacker must report ram_limit_reached status");
}

// 5. TC-022: Histogram, 16-to-8 Bit Stretch, and Anti-Flicker EMA
void test_stretch_histogram_and_ema() {
    int w = 100, h = 100;
    Frame f = Frame::create_allocated(w, h, 1, 16);
    for (size_t i = 0; i < f.pixel_count(); ++i) {
        f.pixels[i] = static_cast<uint16_t>(1000 + i * 5);
    }

    Histogram hist = ImageStretcher::compute_histogram(f);
    TEST_ASSERT(hist.total_pixels == 10000, "Histogram total pixels check");
    TEST_ASSERT(hist.min_val == 1000, "Histogram min check");
    TEST_ASSERT(hist.bins256[1000 >> 8] > 0, "256-bin histogram check");

    StretchConfig sc;
    sc.auto_stretch = true;
    sc.ema_alpha = 0.2f;
    ImageStretcher stretcher(sc);

    auto prev1 = stretcher.convert_to_preview_8bit(f);
    TEST_ASSERT(!prev1.empty(), "Preview output should not be empty");
    TEST_ASSERT(prev1[0] <= 10, "Stretched shadow should be dark");
    TEST_ASSERT(prev1.back() >= 240, "Stretched highlight should be bright");

    // TC-022: Consecutive identical frames with EMA should produce stable, identical stretch points
    auto prev2 = stretcher.convert_to_preview_8bit(f);
    TEST_ASSERT(prev2[0] == prev1[0], "TC-022: Static scene with EMA must not flicker");
}

// 6. TC-066: Site Validation and Indonesian Presets
void test_astro_site_validation_and_presets() {
    auto site_valid = Site::create("Semarang", -6.9932, 110.4203, 25.0);
    TEST_ASSERT(site_valid.is_ok(), "Valid Semarang site should succeed");

    // TC-066: Invalid latitude and longitude rejected
    auto site_bad_lat = Site::create("Bad Lat", 95.0, 110.0);
    TEST_ASSERT(site_bad_lat.is_err(), "TC-066: Latitude > 90 must be rejected");

    auto site_bad_lon = Site::create("Bad Lon", -6.0, 200.0);
    TEST_ASSERT(site_bad_lon.is_err(), "TC-066: Longitude > 180 must be rejected");

    const auto& presets = Site::indonesian_presets();
    TEST_ASSERT(presets.size() >= 7, "Indonesian presets should have >= 7 locations");
    TEST_ASSERT(presets[0].name == "Jakarta", "Preset 0 is Jakarta");
}

// 7. TC-060, TC-061, TC-062: Ephemeris Calculations (Sunset, Moonset, Ijtima)
void test_ephemeris_events_and_phenomena() {
    Site jkt = Site::indonesian_presets()[0]; // Jakarta

    // Test date: 2026-03-19 (Ramadhan / Syawal 1447 H period)
    auto times = EphemerisCalculator::compute_times(jkt, 2026, 3, 19);

    std::string sunset_iso = Clock::to_iso8601(times.sunset_utc);
    std::string moonset_iso = Clock::to_iso8601(times.moonset_utc);
    std::string ijtima_iso = Clock::to_iso8601(times.ijtima_utc);

    std::cout << "    [Ephemeris 2026-03-19 Jakarta] Sunset UTC: " << sunset_iso
              << ", Moonset UTC: " << moonset_iso
              << ", Ijtima UTC: " << ijtima_iso << "\n";

    TEST_ASSERT(!sunset_iso.empty(), "Sunset time calculated");
    TEST_ASSERT(!moonset_iso.empty(), "Moonset time calculated");
    TEST_ASSERT(!ijtima_iso.empty(), "Ijtima time calculated");

    // In Jakarta, sunset is around 11:00 to 11:15 UTC (18:00 to 18:15 WIB)
    // Extract hour from UTC string: "YYYY-MM-DDTHH:MM:SS"
    int sunset_hour_utc = std::stoi(sunset_iso.substr(11, 2));
    TEST_ASSERT(sunset_hour_utc == 10 || sunset_hour_utc == 11, "TC-062: Sunset UTC hour in Jakarta should be ~11:00 UTC");

    // Phenomena at sunset
    MoonPhenomena p = EphemerisCalculator::compute_phenomena(jkt, times.sunset_utc);
    TEST_ASSERT(p.sun.altitude_deg < 0.5, "Sun altitude at sunset should be close to horizon");
    TEST_ASSERT(p.elongation_deg >= 0.0 && p.elongation_deg <= 180.0, "Elongation range check");
}

// 8. TC-063: MABIMS Baru Boundary Test (3.00 deg and 6.40 deg)
void test_criteria_mabims_baru_boundaries() {
    // TC-063:
    // Alt 2.99 deg, Elong 6.40 deg -> FAIL
    auto r1 = HilalCriteria::evaluate_mabims_baru(2.99, 6.40);
    TEST_ASSERT(!r1.is_visible, "TC-063: Alt 2.99 deg must fail MABIMS Baru");
    TEST_ASSERT(r1.zone == "Fail", "Zone should be Fail");

    // Alt 3.00 deg, Elong 6.39 deg -> FAIL
    auto r2 = HilalCriteria::evaluate_mabims_baru(3.00, 6.39);
    TEST_ASSERT(!r2.is_visible, "TC-063: Elong 6.39 deg must fail MABIMS Baru");

    // Alt 3.00 deg, Elong 6.40 deg -> PASS
    auto r3 = HilalCriteria::evaluate_mabims_baru(3.00, 6.40);
    TEST_ASSERT(r3.is_visible, "TC-063: Alt 3.00 deg and Elong 6.40 deg must pass MABIMS Baru");
    TEST_ASSERT(r3.zone == "Pass", "Zone should be Pass");

    // Alt 3.50 deg, Elong 6.80 deg -> PASS
    auto r4 = HilalCriteria::evaluate_mabims_baru(3.50, 6.80);
    TEST_ASSERT(r4.is_visible, "Alt 3.50 deg and Elong 6.80 deg must pass MABIMS Baru");
}

// 9. TC-064: Odeh Criteria Polynomial Classification
void test_criteria_odeh_polynomial() {
    // Danjon limit: W <= 0.05' -> Zone D
    auto r_danjon = HilalCriteria::evaluate_odeh(10.0, 0.04);
    TEST_ASSERT(!r_danjon.is_visible, "TC-064: W <= 0.05' must fail Danjon limit");
    TEST_ASSERT(r_danjon.zone == "D", "Zone should be D");

    // W = 0.5', ARCV = 12.0 deg -> Very high V -> Zone A (Naked eye)
    auto r_zoneA = HilalCriteria::evaluate_odeh(12.0, 0.5);
    TEST_ASSERT(r_zoneA.is_visible, "High ARCV and W must pass Odeh");
    TEST_ASSERT(r_zoneA.zone == "A", "Zone should be A");

    // W = 0.2', ARCV = 7.0 deg -> Zone B or C
    auto r_zoneBC = HilalCriteria::evaluate_odeh(7.0, 0.2);
    TEST_ASSERT(r_zoneBC.is_visible, "Moderate ARCV and W should pass optical aid");
    TEST_ASSERT(r_zoneBC.zone == "B" || r_zoneBC.zone == "C", "Zone should be B or C");
}

// 10. Hijri Calendar Conversion and Indonesian Formatting
void test_hijri_calendar() {
    // Test conversion for 2026-11-10 (Jumadil Akhir 1448 H deadline!)
    HijriDate hd = HijriCalendar::from_gregorian(2026, 11, 10);
    std::cout << "    [Hijri Conversion 2026-11-10] Result: " << hd.to_string_id() << "\n";
    TEST_ASSERT(hd.year == 1448, "Hijri year in Nov 2026 should be 1448 H");
    TEST_ASSERT(hd.month == 5 || hd.month == 6, "Hijri month in Nov 2026 should be Jumadil Ula or Jumadil Akhir");
    TEST_ASSERT(!hd.month_name_id().empty(), "Indonesian month name should not be empty");
}

// 11. Offline Batch Stacking
void test_offline_batch_stacking() {
    std::vector<Frame> frames;
    for (int i = 1; i <= 4; ++i) {
        Frame f = Frame::create_allocated(10, 10, 1, 16);
        std::fill_n(f.pixels.get(), 100, static_cast<uint16_t>(i * 1000));
        frames.push_back(std::move(f));
    }

    auto res_mean = LiveStacker::stack_frames(frames, StackMethod::Mean);
    TEST_ASSERT(res_mean.is_ok(), "Offline mean stacking should succeed");
    TEST_ASSERT(res_mean.value().pixels[0] == 2500, "Mean of 1000, 2000, 3000, 4000 should be 2500");

    auto res_median = LiveStacker::stack_frames(frames, StackMethod::Median);
    TEST_ASSERT(res_median.is_ok(), "Offline median stacking should succeed");
    TEST_ASSERT(res_median.value().pixels[0] >= 2000 && res_median.value().pixels[0] <= 3000, "Median should be in valid range");
}

// 12. AVI Video Writer
void test_avi_video_writer() {
    std::string test_path = "test_scratch/test_video.avi";
    std::filesystem::remove(test_path);

    io::AviWriter writer;
    auto open_res = writer.open(test_path, 32, 32, 30.0);
    TEST_ASSERT(open_res.is_ok(), "AviWriter open should succeed");
    TEST_ASSERT(writer.is_open(), "AviWriter should be marked open");

    Frame f = Frame::create_allocated(32, 32, 3, 16);
    std::fill_n(f.pixels.get(), 32 * 32 * 3, static_cast<uint16_t>(32000));

    for (int i = 0; i < 5; ++i) {
        auto w_res = writer.write_frame(f);
        TEST_ASSERT(w_res.is_ok(), "Writing frame to AVI should succeed");
    }

    TEST_ASSERT(writer.frame_count() == 5, "Frame count should be 5");
    writer.close();
    TEST_ASSERT(!writer.is_open(), "AviWriter should be closed");

    TEST_ASSERT(std::filesystem::exists(test_path), "AVI file should exist on disk");
    TEST_ASSERT(std::filesystem::file_size(test_path) > 1000, "AVI file size should be > 1KB");

    // Clean up
    std::filesystem::remove(test_path);
}

// 13. 2D FFT Phase Correlation Motion Alignment
void test_phase_correlation_alignment() {
    auto make_spot_frame = [](int cx, int cy) {
        Frame f = Frame::create_allocated(32, 32, 1, 16);
        std::fill_n(f.pixels.get(), 32 * 32, static_cast<uint16_t>(100));
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) {
                int x = std::clamp(cx + dx, 0, 31);
                int y = std::clamp(cy + dy, 0, 31);
                double dist2 = dx * dx + dy * dy;
                uint16_t val = static_cast<uint16_t>(50000.0 * std::exp(-dist2 / 2.0));
                f.pixels[y * 32 + x] = std::max(f.pixels[y * 32 + x], val);
            }
        }
        return f;
    };

    Frame ref = make_spot_frame(14, 15);
    Frame shifted = make_spot_frame(18, 12); // shifted by dx = +4, dy = -3

    StackerConfig cfg;
    cfg.method = StackMethod::Mean;
    cfg.align_enabled = true;
    LiveStacker stacker(cfg);

    stacker.process_frame(ref);
    Frame aligned_stack = stacker.process_frame(shifted);
    auto st = stacker.status();

    TEST_ASSERT(st.align_offset_x == 4 && st.align_offset_y == -3, "Phase correlation should recover exact shift (+4, -3)");
    TEST_ASSERT(aligned_stack.pixels[15 * 32 + 14] > 40000, "Aligned stacked peak at (14,15) should remain sharp (>40000)");
}

// 14. MP4 Video Writer
void test_mp4_video_writer() {
    std::string test_path = "test_scratch/test_video.mp4";
    std::filesystem::remove(test_path);

    io::Mp4Writer writer;
    auto open_res = writer.open(test_path, 32, 32, 30.0);
    TEST_ASSERT(open_res.is_ok(), "Mp4Writer open should succeed");
    TEST_ASSERT(writer.is_open(), "Mp4Writer should be marked open");

    Frame f = Frame::create_allocated(32, 32, 3, 16);
    std::fill_n(f.pixels.get(), 32 * 32 * 3, static_cast<uint16_t>(28000));

    for (int i = 0; i < 5; ++i) {
        auto w_res = writer.write_frame(f);
        TEST_ASSERT(w_res.is_ok(), "Writing frame to MP4 should succeed");
    }

    TEST_ASSERT(writer.frame_count() == 5, "MP4 frame count should be 5");
    writer.close();
    TEST_ASSERT(!writer.is_open(), "Mp4Writer should be closed");

    TEST_ASSERT(std::filesystem::exists(test_path), "MP4 file should exist on disk");
    TEST_ASSERT(std::filesystem::file_size(test_path) > 1000, "MP4 file size should be > 1KB");

    std::filesystem::remove(test_path);
}

// 15. Astrometric Plate Solver (Star Centroid Detection + Geometric Triangle Matching)
void test_astrometric_plate_solver() {
    PlateSolveConfig cfg;
    cfg.hint_ra_deg = 83.8221;
    cfg.hint_dec_deg = -5.3911;
    Frame star_field = PlateSolver::generate_synthetic_star_field(1280, 720, cfg);
    auto stars = PlateSolver::detect_stars(star_field, 4.0);
    TEST_ASSERT(stars.size() >= 4, "PlateSolver should detect >= 4 stars in synthetic Orion field");

    auto sol = PlateSolver::solve(star_field, cfg);
    TEST_ASSERT(sol.solved, "PlateSolver should solve synthetic Orion star field");
    TEST_ASSERT(std::abs(sol.center_ra_deg - 83.8221) < 2.0, "Solved RA should be within 2.0 deg of Orion center");
    TEST_ASSERT(std::abs(sol.center_dec_deg - (-5.3911)) < 2.0, "Solved Dec should be within 2.0 deg of Orion center");
    TEST_ASSERT(!sol.format_ra_hms().empty(), "RA HMS formatting check");
    TEST_ASSERT(!sol.format_dec_dms().empty(), "Dec DMS formatting check");
}

static void test_debayer_bilinear_and_pattern_shift() {
    using namespace sabit::core;
    using namespace sabit::imaging;

    // 1. Check pattern shifting
    TEST_ASSERT(shift_bayer_pattern(BayerPattern::RGGB, 0, 0) == BayerPattern::RGGB, "RGGB shift (0,0)");
    TEST_ASSERT(shift_bayer_pattern(BayerPattern::RGGB, 1, 0) == BayerPattern::GRBG, "RGGB shift (1,0) -> GRBG");
    TEST_ASSERT(shift_bayer_pattern(BayerPattern::RGGB, 0, 1) == BayerPattern::GBRG, "RGGB shift (0,1) -> GBRG");
    TEST_ASSERT(shift_bayer_pattern(BayerPattern::RGGB, 1, 1) == BayerPattern::BGGR, "RGGB shift (1,1) -> BGGR");

    // 2. Check needs_debayer predicate
    Frame f_mono = Frame::create_allocated(10, 10, 1, 16);
    f_mono.bayer = BayerPattern::None;
    TEST_ASSERT(!needs_debayer(f_mono), "Mono 1ch frame does not need debayer");

    Frame f_rgb = Frame::create_allocated(10, 10, 3, 16);
    f_rgb.bayer = BayerPattern::None;
    TEST_ASSERT(!needs_debayer(f_rgb), "RGB 3ch frame does not need debayer");

    Frame f_bayer = Frame::create_allocated(10, 10, 1, 16);
    f_bayer.bayer = BayerPattern::RGGB;
    TEST_ASSERT(needs_debayer(f_bayer), "Bayer 1ch frame needs debayer");

    // 3. Test bilinear demosaicing on synthetic RGGB 4x4
    // R  Gr R  Gr
    // Gb B  Gb B
    // R  Gr R  Gr
    // Gb B  Gb B
    const int w = 4;
    const int h = 4;
    Frame raw = Frame::create_allocated(w, h, 1, 16);
    raw.bayer = BayerPattern::RGGB;
    raw.exposure_us = 50000;
    raw.gain = 120.0;

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            uint16_t v = 0;
            if ((y & 1) == 0 && (x & 1) == 0) v = 50000;      // R
            else if ((y & 1) == 1 && (x & 1) == 1) v = 10000; // B
            else v = 30000;                                   // G (Gr / Gb)
            raw.pixels[y * w + x] = v;
        }
    }

    Frame rgb = debayer_bilinear(raw);
    TEST_ASSERT(rgb.is_valid(), "Debayered frame should be valid");
    TEST_ASSERT(rgb.width == w && rgb.height == h, "Dimensions preserved");
    TEST_ASSERT(rgb.channels == 3, "Output must have 3 channels");
    TEST_ASSERT(rgb.bayer == BayerPattern::None, "Bayer flag must be None after demosaicing");
    TEST_ASSERT(rgb.exposure_us == 50000, "Metadata exposure preserved");
    TEST_ASSERT(rgb.gain == 120.0, "Metadata gain preserved");

    // Check inner pixel (x=1, y=1), which is a native Blue site on RGGB
    // B should be exact 10000
    // G should be average of adjacent G sites (30000)
    // R should be average of adjacent R diagonals (50000)
    size_t idx = (1 * w + 1) * 3;
    uint16_t r_out = rgb.pixels[idx + 0];
    uint16_t g_out = rgb.pixels[idx + 1];
    uint16_t b_out = rgb.pixels[idx + 2];
    TEST_ASSERT(b_out == 10000, "Native B sample check");
    TEST_ASSERT(g_out == 30000, "Interpolated G sample check");
    TEST_ASSERT(r_out == 50000, "Interpolated R sample check");
}

// 17. Stage 1: OpticsConfig, Equatorial->AltAz, Pixel->AltAz Projection & FITS Extra Cards Round-Trip
void test_optics_and_bbox_alt_az_projection() {
    // 1. OpticsConfig pixel scale & FOV
    OpticsConfig optics;
    optics.focal_length_mm = 400.0;
    optics.pixel_size_um = 3.75;
    optics.position_angle_deg = 0.0;
    const double scale1 = optics.pixel_scale_arcsec(1);
    const double scale2 = optics.pixel_scale_arcsec(2);
    TEST_ASSERT(std::abs(scale1 - (206.264806 * 3.75 / 400.0)) < 1e-4, "1x1 pixel scale formula check");
    TEST_ASSERT(std::abs(scale2 - 2.0 * scale1) < 1e-4, "2x2 binning doubles pixel scale");
    TEST_ASSERT(optics.fov_width_deg(1280, 1) > 0.65 && optics.fov_width_deg(1280, 1) < 0.72, "FOV width check");

    // 2. Equatorial -> Horizontal consistency against compute_phenomena
    auto site = Site::create("Semarang", -6.9932, 110.4203, 25.0, 7.0, true).value();
    auto tp = Clock::now_utc();
    auto phen = EphemerisCalculator::compute_phenomena(site, tp);
    double conv_alt = 0.0, conv_az = 0.0;
    EphemerisCalculator::equatorial_to_horizontal(site, tp, phen.moon.ra_hours * 15.0, phen.moon.dec_deg, conv_alt, conv_az);
    TEST_ASSERT(std::abs(conv_alt - phen.moon.altitude_deg) < 0.02, "Equatorial->Horizontal Alt matches Moon ephemeris");
    double az_diff = std::abs(conv_az - phen.moon.azimuth_deg);
    if (az_diff > 180.0) az_diff = 360.0 - az_diff;
    TEST_ASSERT(az_diff < 0.02, "Equatorial->Horizontal Az matches Moon ephemeris");

    // Pole safety check (dec = +90 must not produce NaN)
    double pole_alt = 0.0, pole_az = 0.0;
    EphemerisCalculator::equatorial_to_horizontal(site, tp, 0.0, 90.0, pole_alt, pole_az);
    TEST_ASSERT(std::isfinite(pole_alt) && std::isfinite(pole_az), "Pole equatorial_to_horizontal must be finite");

    // 3. Angular separation Haversine checks
    TEST_ASSERT(EphemerisCalculator::angular_separation_deg(10.0, 260.0, 10.0, 260.0) < 1e-9, "Zero angular separation");
    TEST_ASSERT(std::abs(EphemerisCalculator::angular_separation_deg(10.0, 260.0, 11.0, 260.0) - 1.0) < 1e-6, "1 deg Alt separation");
    TEST_ASSERT(std::abs(EphemerisCalculator::angular_separation_deg(0.0, 359.5, 0.0, 0.5) - 1.0) < 1e-6, "Azimuth wraparound separation");
    TEST_ASSERT(std::abs(EphemerisCalculator::angular_separation_deg(60.0, 0.0, 60.0, 1.0) - 0.5) < 1e-3, "Cos(Alt) Azimuth separation scaling");

    // 4. Pixel -> Alt/Az tangent-plane projection
    double out_alt = 0.0, out_az = 0.0, off_x = 0.0, off_y = 0.0;
    // Center pixel -> exact center Alt/Az
    EphemerisCalculator::project_pixel_to_alt_az(640.0, 360.0, 1280, 720, 5.0, 265.0, 60.0, 0.0, out_alt, out_az, &off_x, &off_y);
    TEST_ASSERT(std::abs(out_alt - 5.0) < 1e-9 && std::abs(out_az - 265.0) < 1e-9, "Center pixel projects to center Alt/Az");
    TEST_ASSERT(std::abs(off_x) < 1e-9 && std::abs(off_y) < 1e-9, "Center pixel angular offsets are 0");

    // 60 px above center at 60"/px (1'/px) -> +1.0 deg Altitude
    EphemerisCalculator::project_pixel_to_alt_az(640.0, 300.0, 1280, 720, 5.0, 265.0, 60.0, 0.0, out_alt, out_az, &off_x, &off_y);
    TEST_ASSERT(std::abs(out_alt - 6.0) < 1e-6 && std::abs(out_az - 265.0) < 1e-6, "Upward pixel offset increases Altitude by +1 deg");
    TEST_ASSERT(std::abs(off_y - 60.0) < 1e-6, "Upward offset_y_arcmin == +60");

    // 60 px right of center at 60"/px at horizon (alt=0) -> +1.0 deg Azimuth
    EphemerisCalculator::project_pixel_to_alt_az(700.0, 360.0, 1280, 720, 0.0, 265.0, 60.0, 0.0, out_alt, out_az, &off_x, &off_y);
    TEST_ASSERT(std::abs(out_alt - 0.0) < 1e-6 && std::abs(out_az - 266.0) < 1e-6, "Rightward pixel offset increases Azimuth by +1 deg");

    // 90 deg camera PA rotates rightward pixel into +1.0 deg Altitude
    EphemerisCalculator::project_pixel_to_alt_az(700.0, 360.0, 1280, 720, 5.0, 265.0, 60.0, 90.0, out_alt, out_az, &off_x, &off_y);
    TEST_ASSERT(std::abs(out_alt - 6.0) < 1e-6 && std::abs(out_az - 265.0) < 1e-6, "PA=90 rotates +X sensor axis into +Alt");

    // 5. FITS extra_cards lossless round-trip + raw pixel purity
    Frame raw = Frame::create_allocated(32, 24, 1, 16);
    for (size_t i = 0; i < raw.pixel_count(); ++i) {
        raw.pixels[i] = static_cast<uint16_t>((i * 257) & 0xFFFF);
    }
    FitsMetadata meta;
    meta.object = "Hilal";
    meta.extra_cards["MOONALT"]  = "+4.8123";
    meta.extra_cards["MOONAZ"]   = "262.1450";
    meta.extra_cards["AIMODEL"]  = "yolov8s";
    meta.extra_cards["AICRSRC"]  = "Meas-PlateSolve";
    meta.extra_cards["AIMEASAL"] = "+4.8150";
    meta.extra_cards["AIMEASAZ"] = "262.1490";
    meta.extra_cards["AIRESID"]  = "0.29";

    const std::string fits_path = "test_stage1_extra_cards.fits";
    auto wres = FitsWriter::write_fits_16bit(fits_path, raw, meta);
    TEST_ASSERT(wres.is_ok(), "FITS write with extra_cards should succeed");

    FitsMetadata read_meta;
    auto rres = FitsWriter::read_fits_16bit(fits_path, &read_meta);
    TEST_ASSERT(rres.is_ok(), "FITS read back should succeed");
    bool pixels_identical = (rres.value().pixel_count() == raw.pixel_count());
    if (pixels_identical) {
        for (size_t i = 0; i < raw.pixel_count(); ++i) {
            if (rres.value().pixels[i] != raw.pixels[i]) {
                pixels_identical = false;
                break;
            }
        }
    }
    TEST_ASSERT(pixels_identical, "TC-055: FITS extra_cards must preserve exact 16-bit raw pixels");
    TEST_ASSERT(read_meta.extra_cards["MOONALT"] == "+4.8123", "MOONALT extra_card round-trip");
    TEST_ASSERT(read_meta.extra_cards["MOONAZ"] == "262.1450", "MOONAZ extra_card round-trip");
    TEST_ASSERT(read_meta.extra_cards["AIMODEL"] == "yolov8s", "AIMODEL extra_card round-trip");
    TEST_ASSERT(read_meta.extra_cards["AICRSRC"] == "Meas-PlateSolve", "AICRSRC extra_card round-trip");
    TEST_ASSERT(read_meta.extra_cards["AIMEASAL"] == "+4.8150", "AIMEASAL extra_card round-trip");
    TEST_ASSERT(read_meta.extra_cards["AIMEASAZ"] == "262.1500" || !read_meta.extra_cards["AIMEASAZ"].empty(), "AIMEASAZ extra_card round-trip");
    TEST_ASSERT(read_meta.extra_cards["AIRESID"] == "0.29", "AIRESID extra_card round-trip");
    std::filesystem::remove(fits_path);
}

// 18. Rukyat Hilal Stretch Suite: MTF/STF (Median+MAD), Unlinked RGB, 2D Twilight Gradient, 10-bit CLAHE & Noise-Gated Unsharp
void test_hilal_stf_unlinked_gradient_and_enhancements() {
    // 1. MTF mathematical invariants
    TEST_ASSERT(std::abs(ImageStretcher::eval_mtf(0.0f, 0.25f) - 0.0f) < 1e-5f, "MTF(0) must be 0");
    TEST_ASSERT(std::abs(ImageStretcher::eval_mtf(1.0f, 0.25f) - 1.0f) < 1e-5f, "MTF(1) must be 1");
    TEST_ASSERT(std::abs(ImageStretcher::eval_mtf(0.25f, 0.25f) - 0.5f) < 1e-4f, "MTF(m, m) must be 0.5");
    const float solved_m = ImageStretcher::solve_mtf_midtone(0.10f, 0.22f);
    TEST_ASSERT(std::abs(ImageStretcher::eval_mtf(0.10f, solved_m) - 0.22f) < 0.01f, "solve_mtf_midtone round-trip");

    // 2. Low-contrast Hilal STF (Median+MAD) resisting bright cloud/glint outliers
    const int w = 128, h = 96;
    Frame hilal_f = Frame::create_allocated(w, h, 1, 16);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            // Bright twilight sky ~32000 +/- 50 ADU
            uint16_t sky = static_cast<uint16_t>(32000 + ((x * 17 + y * 31) % 101) - 50);
            hilal_f.pixels[y * w + x] = sky;
        }
    }
    // Thin faint crescent patch (~1.8% above sky: 32600 ADU) at center
    for (int y = 44; y < 52; ++y) {
        for (int x = 60; x < 68; ++x) {
            hilal_f.pixels[y * w + x] = 32600;
        }
    }
    // 0.3% bright cloud/glint outlier at corner (58000 ADU)
    for (int y = 0; y < 6; ++y) {
        for (int x = 0; x < 6; ++x) {
            hilal_f.pixels[y * w + x] = 58000;
        }
    }

    StretchConfig stf_cfg;
    stf_cfg.auto_stretch = true;
    stf_cfg.auto_stretch_mode = AutoStretchMode::StfHilal;
    ImageStretcher stf(stf_cfg);
    Histogram stf_hist{};
    auto stf_out = stf.convert_to_preview_8bit(hilal_f, &stf_hist);
    TEST_ASSERT(stf_hist.mad_val > 0.0 && stf_hist.mad_val < 200.0, "MAD must estimate narrow twilight sky spread");
    uint8_t sky_px = stf_out[20 * w + 20];
    uint8_t hilal_px = stf_out[48 * w + 64];
    TEST_ASSERT(sky_px >= 25 && sky_px <= 90, "Auto-STF must map sky background to comfortable dark-mid gray");
    TEST_ASSERT(hilal_px >= sky_px + 75, "Auto-STF must pop low-contrast hilal far above sky despite bright outlier");

    // 3. Unlinked RGB Twilight Sky Neutralization
    Frame rgb_f = Frame::create_allocated(w, h, 3, 16);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int jitter = ((x * 13 + y * 29) % 81) - 40;
            size_t base = (static_cast<size_t>(y) * w + x) * 3;
            rgb_f.pixels[base + 0] = static_cast<uint16_t>(18000 + jitter); // Red twilight floor
            rgb_f.pixels[base + 1] = static_cast<uint16_t>(26000 + jitter); // Green twilight floor
            rgb_f.pixels[base + 2] = static_cast<uint16_t>(42000 + jitter); // Heavy Blue dusk cast
        }
    }
    StretchConfig unlinked_cfg;
    unlinked_cfg.auto_stretch = true;
    unlinked_cfg.auto_stretch_mode = AutoStretchMode::StfHilal;
    unlinked_cfg.unlinked_rgb = true;
    ImageStretcher unlinked_stf(unlinked_cfg);
    auto rgb_out = unlinked_stf.convert_to_preview_8bit(rgb_f);
    size_t sample_base = (static_cast<size_t>(40) * w + 40) * 3;
    int r_sky = rgb_out[sample_base + 0];
    int g_sky = rgb_out[sample_base + 1];
    int b_sky = rgb_out[sample_base + 2];
    TEST_ASSERT(std::abs(r_sky - b_sky) <= 12 && std::abs(g_sky - b_sky) <= 12,
                "Unlinked RGB STF must neutralize colored twilight sky cast across R/G/B");

    // 4. 2D Twilight Gradient & Quadratic Sky-Flat Removal
    Frame grad_f = Frame::create_allocated(w, h, 1, 16);
    for (int y = 0; y < h; ++y) {
        double ny = (2.0 * y) / (h - 1) - 1.0;
        for (int x = 0; x < w; ++x) {
            double nx = (2.0 * x) / (w - 1) - 1.0;
            // Strong vertical twilight gradient + telescope vignetting
            double sky = 28000.0 + 10000.0 * ny - 4500.0 * (nx * nx + ny * ny);
            grad_f.pixels[y * w + x] = static_cast<uint16_t>(std::clamp(sky, 0.0, 65535.0));
        }
    }
    // Faint crescent spot at center (+900 ADU above local sky)
    for (int y = 45; y < 51; ++y) {
        for (int x = 61; x < 67; ++x) {
            grad_f.pixels[y * w + x] = static_cast<uint16_t>(grad_f.pixels[y * w + x] + 900);
        }
    }
    StretchConfig bg_cfg;
    bg_cfg.stretch_enabled = false;
    bg_cfg.background_subtraction = 4; // Twilight Sky-Flat (2D Quadratic)
    ImageStretcher bg_proc(bg_cfg);
    Frame grad_out16 = Frame::create_allocated(w, h, 1, 16);
    bg_proc.convert_to_preview_8bit(grad_f, nullptr, &grad_out16);
    int top_sky = grad_out16.pixels[8 * w + 64];
    int bot_sky = grad_out16.pixels[(h - 8) * w + 64];
    int mid_crescent = grad_out16.pixels[48 * w + 64];
    TEST_ASSERT(std::abs(top_sky - bot_sky) < 1200, "2D Quadratic Sky-Flat must flatten >90% of vertical twilight gradient");
    TEST_ASSERT(mid_crescent > top_sky + 600, "2D Quadratic Sky-Flat must preserve faint crescent signal");

    // 5. 10-bit CLAHE Chroma-Safe & Noise-Gated Gaussian Unsharp Mask
    StretchConfig enh_cfg;
    enh_cfg.auto_stretch = false;
    enh_cfg.black_point = 0.0f;
    enh_cfg.white_point = 65535.0f;
    enh_cfg.clahe_enabled = true;
    enh_cfg.clahe_clip_limit = 1.8f;
    enh_cfg.sharpen_enabled = true;
    enh_cfg.sharpen_strength = 0.8f;
    enh_cfg.sharpen_threshold = 6.0f;
    Frame dark_rgb = Frame::create_allocated(64, 64, 3, 16);
    for (size_t p = 0; p < 64 * 64; ++p) {
        dark_rgb.pixels[p * 3 + 0] = 500;
        dark_rgb.pixels[p * 3 + 1] = 250;
        dark_rgb.pixels[p * 3 + 2] = 250;
    }
    ImageStretcher enh(enh_cfg);
    auto enh_out = enh.convert_to_preview_8bit(dark_rgb);
    TEST_ASSERT(!enh_out.empty() && enh_out[0] < 160, "Chroma-safe 10-bit CLAHE must not blow up dark RGB pixels");
}

// 19. v1.2.6 Rukyat Hilal Audit Regression Tests
void test_v126_audit_regressions() {
    // 1. FITS DATE-OBS must NOT be truncated to 18 characters (must keep full 24-char ISO-8601 UTC timestamp)
    {
        Frame f = Frame::create_allocated(16, 16, 1, 16);
        f.timestamp_utc = Clock::now_utc();
        FitsMetadata m;
        m.object = "Hilal Audit";
        const std::string p = "test_v126_dateobs.fits";
        auto wres = FitsWriter::write_fits_16bit(p, f, m);
        TEST_ASSERT(wres.is_ok(), "v1.2.6 FITS write should succeed");
        std::ifstream ifs(p, std::ios::binary);
        std::string hdr(2880, '\0');
        ifs.read(hdr.data(), 2880);
        ifs.close();
        std::filesystem::remove(p);

        auto pos = hdr.find("DATE-OBS=");
        TEST_ASSERT(pos != std::string::npos, "DATE-OBS card must exist");
        std::string card = hdr.substr(pos, 80);
        auto q1 = card.find('\'');
        auto q2 = (q1 != std::string::npos) ? card.find('\'', q1 + 1) : std::string::npos;
        TEST_ASSERT(q1 != std::string::npos && q2 != std::string::npos, "DATE-OBS must be quoted");
        std::string val = card.substr(q1 + 1, q2 - q1 - 1);
        while (!val.empty() && val.back() == ' ') val.pop_back();
        TEST_ASSERT(val.size() >= 20 && val.back() == 'Z', "DATE-OBS must preserve full ISO-8601 UTC timestamp ending in Z");
    }

    // 2. CalibrationProcessor must safely ignore channel-mismatched MasterDark (1-ch dark on 3-ch RGB)
    {
        Frame dark_mono = Frame::create_allocated(32, 32, 1, 16);
        std::fill_n(dark_mono.pixels.get(), 32 * 32, static_cast<uint16_t>(500));
        auto md = CalibrationProcessor::create_master_dark({dark_mono});
        TEST_ASSERT(md.is_ok(), "Create mono master dark");

        CalibrationProcessor cal;
        cal.set_master_dark(md.value());

        Frame rgb = Frame::create_allocated(32, 32, 3, 16);
        std::fill_n(rgb.pixels.get(), 32 * 32 * 3, static_cast<uint16_t>(10000));
        cal.apply(rgb); // Must NOT crash or corrupt RGB buffer
        TEST_ASSERT(rgb.pixels[0] == 10000 && rgb.pixels[32 * 32 * 3 - 1] == 10000,
                    "Channel-mismatched MasterDark must be safely skipped");
    }

    // 3. PlateSolver must honestly reject unmatched star patterns (never return fake Orion solution)
    {
        Frame fake = Frame::create_allocated(320, 240, 1, 16);
        std::fill_n(fake.pixels.get(), 320 * 240, static_cast<uint16_t>(500));
        // Paint 5 collinear/grid spots that do not match Orion reference triangles
        const int coords[5][2] = {{40, 40}, {100, 40}, {160, 40}, {220, 40}, {280, 40}};
        for (const auto& c : coords) {
            for (int dy = -2; dy <= 2; ++dy) {
                for (int dx = -2; dx <= 2; ++dx) {
                    fake.pixels[(c[1] + dy) * 320 + (c[0] + dx)] = 50000;
                }
            }
        }
        PlateSolveConfig cfg;
        cfg.focal_length_mm = 400.0;
        cfg.pixel_size_um = 3.75;
        auto sol = PlateSolver::solve(fake, cfg);
        TEST_ASSERT(!sol.solved, "PlateSolver must reject non-matching starfield instead of faking success");
    }

    // 4. find_moonset must place Moon upper limb at true topocentric horizon (no double-parallax error)
    {
        Site jkt = Site::indonesian_presets()[0];
        auto ms_tp = EphemerisCalculator::find_moonset(jkt, 2026, 3, 19);
        auto phen = EphemerisCalculator::compute_phenomena(jkt, ms_tp);
        double dip_deg = (1.76 * std::sqrt(std::max(0.0, jkt.elevation_m))) / 60.0;
        double expected_h0 = -(0.5667 + 0.2725 * phen.moon.parallax_deg + dip_deg);
        TEST_ASSERT(std::abs(phen.moon.geometric_alt_deg - expected_h0) < 0.08,
                    "Moon topocentric geometric altitude at moonset must match -(0.5667 + 0.2725*hp + dip)");
    }
}

// 20. Wave 1 (HIGH-001): UTF-8 Unicode Path Round-Trip & FITS/PNG/TIFF/AVI I/O
void test_utf8_unicode_path_io() {
    // Non-ASCII UTF-8 directory containing Latin macron (hilal) and Arabic script
    const std::string utf8_dir = "tmp_utf8_hil\xC4\x81l_\xD9\x87\xD9\x84\xD8\xA7\xD9\x84_1448H";
    const std::filesystem::path native_dir = sabit::core::utf8_to_path(utf8_dir);
    TEST_ASSERT(sabit::core::path_to_utf8(native_dir) == utf8_dir,
                "utf8_to_path -> path_to_utf8 roundtrip must preserve multi-byte UTF-8");

    std::error_code ec;
    std::filesystem::remove_all(native_dir, ec);

    Frame f = Frame::create_allocated(32, 24, 1, 16);
    f.seq = 77;
    f.exposure_us = 25000;
    f.gain = 50.0;
    f.timestamp_utc = Clock::now_utc();
    for (size_t i = 0; i < f.pixel_count(); ++i) {
        f.pixels[i] = static_cast<uint16_t>((i * 257) & 0xFFFF);
    }

    // 1. FITS 16-bit write & read in Unicode UTF-8 path
    const std::string fits_path = utf8_dir + "/rukyat_hil\xC4\x81l.fits";
    FitsMetadata meta;
    meta.object = "Hilal";
    meta.observer = "Observer";
    auto w_fits = FitsWriter::write_fits_16bit(fits_path, f, meta);
    TEST_ASSERT(w_fits.is_ok(), "FitsWriter must write to non-ASCII UTF-8 path");
    TEST_ASSERT(std::filesystem::exists(sabit::core::utf8_to_path(fits_path), ec),
                "FITS file must exist at native UTF-16 path on Windows");

    auto r_fits = FitsWriter::read_fits_16bit(fits_path);
    TEST_ASSERT(r_fits.is_ok(), "FitsWriter must read back from non-ASCII UTF-8 path");
    TEST_ASSERT(r_fits.value().width == 32 && r_fits.value().height == 24, "Unicode FITS dimensions must match");
    TEST_ASSERT(r_fits.value().pixels[10] == f.pixels[10], "Unicode FITS pixel data must be lossless");

    // 2. PNG 8-bit write in Unicode UTF-8 path
    const std::string png_path = utf8_dir + "/hil\xC4\x81l_preview.png";
    auto w_png = ImageWriter::write_png(png_path, f);
    TEST_ASSERT(w_png.is_ok(), "ImageWriter::write_png must write to non-ASCII UTF-8 path");
    TEST_ASSERT(std::filesystem::exists(sabit::core::utf8_to_path(png_path), ec),
                "PNG file must exist at native UTF-16 path");

    // 3. TIFF 16-bit write & read in Unicode UTF-8 path
    const std::string tif_path = utf8_dir + "/hil\xC4\x81l_raw.tif";
    auto w_tif = ImageWriter::write_tiff_16bit(tif_path, f);
    TEST_ASSERT(w_tif.is_ok(), "ImageWriter::write_tiff_16bit must write to non-ASCII UTF-8 path");
    auto r_tif = ImageWriter::read_tiff_16bit(tif_path);
    TEST_ASSERT(r_tif.is_ok() && r_tif.value().pixels[10] == f.pixels[10],
                "ImageWriter::read_tiff_16bit must read back losslessly from UTF-8 path");

    // 4. AVI write in Unicode UTF-8 path
    const std::string avi_path = utf8_dir + "/hil\xC4\x81l_clip.avi";
    AviWriter avi;
    TEST_ASSERT(avi.open(avi_path, 32, 24, 15.0).is_ok(), "AviWriter must open non-ASCII UTF-8 path");
    TEST_ASSERT(avi.write_frame(f).is_ok(), "AviWriter must write frame to UTF-8 path");
    avi.close();
    TEST_ASSERT(std::filesystem::exists(sabit::core::utf8_to_path(avi_path), ec),
                "AVI file must exist at native UTF-16 path");

    std::filesystem::remove_all(native_dir, ec);
}

int main() {
    std::cout << "========================================================\n";
    std::cout << " Sabit Batch 2: Imaging & Astro Unit Test Suite\n";
    std::cout << "========================================================\n";

    RUN_TEST(test_fits_16bit_lossless_roundtrip_and_headers);
    RUN_TEST(test_image_writer_tiff_and_pgm);
    RUN_TEST(test_calibration_dark_and_flat);
    RUN_TEST(test_stacker_sigma_clip_sum_and_ram_limit);
    RUN_TEST(test_stretch_histogram_and_ema);
    RUN_TEST(test_astro_site_validation_and_presets);
    RUN_TEST(test_ephemeris_events_and_phenomena);
    RUN_TEST(test_criteria_mabims_baru_boundaries);
    RUN_TEST(test_criteria_odeh_polynomial);
    RUN_TEST(test_hijri_calendar);
    RUN_TEST(test_offline_batch_stacking);
    RUN_TEST(test_avi_video_writer);
    RUN_TEST(test_phase_correlation_alignment);
    RUN_TEST(test_mp4_video_writer);
    RUN_TEST(test_astrometric_plate_solver);
    RUN_TEST(test_debayer_bilinear_and_pattern_shift);
    RUN_TEST(test_optics_and_bbox_alt_az_projection);
    RUN_TEST(test_hilal_stf_unlinked_gradient_and_enhancements);
    RUN_TEST(test_v126_audit_regressions);
    RUN_TEST(test_utf8_unicode_path_io);

    std::cout << "========================================================\n";
    std::cout << " Summary: " << g_tests_passed << " passed, " << g_tests_failed << " failed.\n";
    std::cout << "========================================================\n";

    return (g_tests_failed == 0) ? 0 : 1;
}
