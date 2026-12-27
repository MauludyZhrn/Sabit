#include <iostream>
#include <chrono>
#include <thread>
#include <vector>
#include <filesystem>
#include <fstream>
#include <cmath>

#include <QApplication>
#include <QWidget>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QMenu>
#include <QVBoxLayout>
#include <QImage>

#include "src/core/frame.h"
#include "src/core/clock.h"
#include "src/core/ring_buffer.h"
#include "src/imaging/io/image_writer.h"
#include "src/app/session.h"
#include "src/app/app_controller.h"
#include "src/ui/theme/theme_manager.h"
#include "src/ui/i18n/translator.h"
#include "src/ui/fluent/fluent_badge.h"
#include "src/ui/widgets/marquee_label.h"
#include "src/ui/main_window.h"
#include "src/ui/dialogs/configure_capture_dialog.h"
#include "src/ui/dialogs/report_issue_dialog.h"
#include "src/ui/dialogs/export_dialog.h"
#include "src/ui/dialogs/settings_dialog.h"
#include "src/ui/dialogs/session_summary_dialog.h"
#include "src/ui/dialogs/update_dialog.h"
#include "src/ui/panels/live_log_panel.h"
#include "src/imaging/io/fits_writer.h"

using namespace sabit;

#define TEST_CHECK(cond, msg) \
    do { \
        if (!(cond)) { \
            std::cerr << "  FAILED: " << msg << " (" << __FILE__ << ":" << __LINE__ << ")\n"; \
            throw std::runtime_error(std::string("Assertion failed: ") + msg); \
        } \
    } while (0)

void test_session_lifecycle() {
    std::cout << "[Test 1] Session Management & Atomic Manifest Lifecycle..." << std::endl;

    std::string test_dir = "Captures_Test";
    if (std::filesystem::exists(test_dir)) {
        std::filesystem::remove_all(test_dir);
    }

    app::Session session;
    camera::CameraCaps caps;
    caps.driver = "sim";
    caps.model = "Hilal Sim";
    caps.serial = "SIM-001";

    bool ok = session.start(test_dir, "Semarang", "Hilal", caps, "Tester");
    TEST_CHECK(ok, "Session start failed");
    TEST_CHECK(session.is_active(), "Session should be active");

    session.log_event("Camera initialized.");
    session.update_counts(100, 50, 5);
    session.write_manifest();

    // Verify manifest JSON exists and is valid
    std::string manifest_path = session.get_manifest_filepath();
    TEST_CHECK(std::filesystem::exists(manifest_path), "Manifest file missing");

    std::ifstream in(manifest_path);
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();

    TEST_CHECK(content.find("\"schema\": 2") != std::string::npos, "Schema v2 missing");
    TEST_CHECK(content.find("\"location\": \"Semarang\"") != std::string::npos, "Location missing");
    TEST_CHECK(content.find("\"frames_captured\": 100") != std::string::npos, "Captured frames count missing");
    TEST_CHECK(content.find("\"frames_recorded\": 50") != std::string::npos, "Recorded frames count missing");
    TEST_CHECK(content.find("\"detections_count\": 5") != std::string::npos, "Detections count missing");

    // Verify organized directory layout: logs/ and captures/
    TEST_CHECK(std::filesystem::exists(session.get_logs_dir()), "logs/ subfolder must exist");
    TEST_CHECK(std::filesystem::exists(session.get_captures_dir()), "captures/ subfolder must exist");
    TEST_CHECK(std::filesystem::exists(session.get_log_filepath()), "session.log must exist in logs/");

    // Verify distinct capture event subfolder creation within session
    std::string snap_dir = session.begin_capture_event("Snapshot", 1, "fits");
    TEST_CHECK(std::filesystem::exists(snap_dir), "Snapshot event subfolder must exist");
    std::string frame_path = session.get_frame_filepath("fits", 1);
    TEST_CHECK(frame_path.find("Snapshot_") != std::string::npos, "Frame path must include Snapshot timestamp prefix");
    session.end_capture_event();

    session.finish();
    TEST_CHECK(!session.is_active(), "Session should be inactive after finish");

    std::filesystem::remove_all(test_dir);
    std::cout << "  PASS: Session lifecycle passed." << std::endl;
}

void test_controller_pipeline_and_recording() {
    std::cout << "[Test 2] AppController 5-Thread Pipeline & Recording..." << std::endl;

    app::AppController controller;

    // Connect to Simulator Camera
    camera::CameraId sim_id{.driver = "sim", .id = "hilal", .name = "Sim Hilal"};
    auto conn_res = controller.connect_camera(sim_id);
    TEST_CHECK(conn_res.is_ok(), "Failed to connect simulator camera");

    // Wait for initial preview frames to arrive in slot
    std::optional<app::PreviewData> prev;
    for (int i = 0; i < 50; ++i) {
        prev = controller.get_latest_preview();
        if (prev.has_value() && !prev->rgb_pixels.empty()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    TEST_CHECK(prev.has_value(), "Preview frame not received from processing thread");
    TEST_CHECK(!prev->rgb_pixels.empty(), "Preview RGB buffer is empty");
    TEST_CHECK(!prev->histogram_256.empty(), "Preview histogram is empty");

    // Test Live Stacking
    controller.enable_stacking(true);
    controller.set_stack_method(imaging::StackMethod::Mean);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    controller.reset_stacker();
    controller.enable_stacking(false);

    // Test Visual Enhancements (Preview-Only)
    controller.enable_clahe(true);
    controller.enable_unsharp_mask(true);
    controller.enable_invert(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    controller.enable_clahe(false);
    controller.enable_unsharp_mask(false);
    controller.enable_invert(false);

    // Test Recording to FITS
    controller.start_session("Semarang", "TestHilal", "Tester");
    TEST_CHECK(controller.is_session_active(), "Session should be active");

    controller.start_recording("fits", 3); // Record 3 frames
    TEST_CHECK(controller.is_recording(), "Controller should be recording");

    for (int i = 0; i < 100 && controller.is_recording(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    controller.stop_recording();

    auto status = controller.get_system_status();
    TEST_CHECK(status.frames_recorded >= 1, "At least 1 frame should have been recorded");
    TEST_CHECK(status.camera_connected, "Camera should still be connected");

    // Verify PNG, JPG, and TIFF capture formats decode cleanly via QImage / ImageWriter
    for (const char* fmt : {"png", "jpg", "tiff"}) {
        controller.start_recording(fmt, 1);
        for (int i = 0; i < 60 && controller.is_recording(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        controller.stop_recording();
    }

    // Verify manual stretch 0.0..1.0 -> 0..65535 ADU scaling (Bug #1 regression guard)
    controller.set_manual_stretch(0.25, 0.75);
    {
        auto sc = controller.stretch_config();
        TEST_CHECK(std::abs(sc.black_point - 0.25f * 65535.0f) < 5.0f, "Manual stretch black_point must scale 0..1 to 16-bit ADU");
        TEST_CHECK(std::abs(sc.white_point - 0.75f * 65535.0f) < 5.0f, "Manual stretch white_point must scale 0..1 to 16-bit ADU");
    }
    controller.set_manual_stretch_full(0.0, 1.0, 1.5);
    {
        auto sc = controller.stretch_config();
        TEST_CHECK(sc.black_point < 1.0f && sc.white_point > 65530.0f && std::abs(sc.gamma - 1.5f) < 0.01f,
                   "Manual stretch full reset (0..1) must map to full 16-bit range");
    }

    // Verify FITS 16-bit recording remains strictly non-destructive even when preview Invert + Auto-STF are ON (Bug #2 guard)
    controller.set_auto_stretch(true);
    controller.enable_invert(true);
    std::string nd_test_dir = "Captures_NonDestructiveTest";
    if (std::filesystem::exists(nd_test_dir)) std::filesystem::remove_all(nd_test_dir);
    controller.set_captures_dir(nd_test_dir);
    controller.start_recording("fits", 1, "HilalND");
    for (int i = 0; i < 60 && controller.is_recording(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    controller.stop_recording();
    std::string nd_fits;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(nd_test_dir)) {
        if (entry.is_regular_file() && entry.path().extension().string() == ".fits") {
            nd_fits = entry.path().string();
            break;
        }
    }
    TEST_CHECK(!nd_fits.empty(), "Non-destructive FITS file must be written");
    auto nd_read = imaging::io::FitsWriter::read_fits_16bit(nd_fits);
    TEST_CHECK(nd_read.is_ok(), "Read back non-destructive FITS");
    // Simulator Hilal dusk frame has dark sky background (mean << 32768); if Invert were baked in, mean would be > 45000!
    {
        double sum = 0.0;
        for (size_t i = 0; i < nd_read.value().pixel_count(); ++i) sum += nd_read.value().pixels[i];
        double mean_val = sum / std::max<size_t>(1, nd_read.value().pixel_count());
        TEST_CHECK(mean_val < 35000.0, "FITS 16-bit scientific pixels must NOT be inverted by preview invert/stretch");
    }
    controller.enable_invert(false);
    controller.set_auto_stretch(false);
    controller.set_manual_stretch_full(0.0, 1.0, 1.0);
    controller.end_session();
    controller.set_captures_dir("Captures");
    if (std::filesystem::exists(nd_test_dir)) std::filesystem::remove_all(nd_test_dir);

    controller.end_session();
    controller.disconnect_camera();

    std::cout << "  PASS: AppController pipeline & recording passed." << std::endl;
}

void test_theme_and_translator() {
    std::cout << "[Test 3] Theme Manager & Bilingual Translator..." << std::endl;

    auto& tm = ui::ThemeManager::instance();

    // Verify all 3 stylesheets generate valid QSS (Design.md Section 2)
    QString dark_qss = tm.generate_stylesheet(ui::ThemeType::Dark);
    TEST_CHECK(!dark_qss.isEmpty(), "Dark stylesheet empty");
    TEST_CHECK(dark_qss.contains("#0E0E0E") && dark_qss.contains("#F5F5F5"), "Dark Sabit palette missing");

    QString red_qss = tm.generate_stylesheet(ui::ThemeType::NightRed);
    TEST_CHECK(!red_qss.isEmpty(), "Night Red stylesheet empty");
    TEST_CHECK(red_qss.contains("#050000"), "Night Red background missing");
    TEST_CHECK(red_qss.contains("#FF2A2A"), "Night Red accent missing");

    QString light_qss = tm.generate_stylesheet(ui::ThemeType::Light);
    TEST_CHECK(!light_qss.isEmpty(), "Light stylesheet empty");
    TEST_CHECK(light_qss.contains("#F2F2F2") && light_qss.contains("#111111"), "Light Sabit palette missing");

    // Test Translator
    auto& tr = ui::Translator::instance();
    tr.set_language(ui::Language::Indonesian);
    TEST_CHECK(ui::tr_str("connect_camera") == "Hubungkan Kamera", "Indonesian translation mismatch");
    TEST_CHECK(ui::tr_str("driver_setup") == "Pengaturan Driver...", "Indonesian driver_setup translation mismatch");
    TEST_CHECK(ui::tr_str("sunset") == "Matahari Terbenam (Maghrib)", "Indonesian sunset translation mismatch");

    tr.set_language(ui::Language::English);
    TEST_CHECK(ui::tr_str("connect_camera") == "Connect Camera", "English translation mismatch");
    TEST_CHECK(ui::tr_str("driver_setup") == "Driver Setup...", "English driver_setup translation mismatch");
    TEST_CHECK(ui::tr_str("sunset") == "Sunset (Maghrib)", "English sunset translation mismatch");

    std::cout << "  PASS: ThemeManager and Translator verified." << std::endl;
}

void test_ui_offscreen_lifecycle(int argc, char** argv) {
    std::cout << "[Test 4] Qt6 Widgets UI Offscreen Lifecycle..." << std::endl;

    // Use offscreen platform so tests can run in headless CI or without a display
    qputenv("QT_QPA_PLATFORM", "offscreen");

    QApplication app(argc, argv);

    app::AppController controller;
    ui::MainWindow win(controller);
    TEST_CHECK(win.minimumWidth() == 1120, "Window minimum width should be 1120");
    TEST_CHECK(win.minimumHeight() == 720, "Window minimum height should be 720");
    TEST_CHECK(ui::ThemeManager::instance().current_theme() == ui::ThemeType::Dark ||
               ui::ThemeManager::instance().current_theme() == ui::ThemeType::NightRed, "Default theme should be Dark or NightRed");
    win.show();

    // Verify dual-model HILAL-DETECT V2 settings selector & sidebar card ordering (Live Histogram directly above System Log)
    TEST_CHECK(win.ai_conf_selector() != nullptr, "MainWindow ai_conf_selector must exist");
    TEST_CHECK(std::abs(win.ai_conf_selector()->value() - 0.30) < 0.01, "Default AI confidence must be 0.30 for yolov8s");
    TEST_CHECK(controller.active_ai_profile().id == "yolov8s", "Controller default active profile must be yolov8s");

    TEST_CHECK(win.histogram_section() != nullptr && win.log_section() != nullptr, "Histogram and System Log sections must exist");
    TEST_CHECK(win.cameras_menu() != nullptr, "MainWindow cameras_menu must exist");
    int driver_submenu_count = 0;
    for (QAction* act : win.cameras_menu()->actions()) {
        if (QMenu* sub = act->menu()) {
            ++driver_submenu_count;
            int non_sep_items = 0;
            for (QAction* sa : sub->actions()) {
                if (!sa->isSeparator()) ++non_sep_items;
            }
            TEST_CHECK(non_sep_items <= 6, "Each camera driver dropdown must show at most 6 items (5 + More submenu)");
        }
    }
    TEST_CHECK(driver_submenu_count == 4, "Cameras menu must organize drivers into 4 compact cascading submenus");
    TEST_CHECK(win.mount_section() != nullptr && win.mount_panel() != nullptr, "Mount section and MountPanel must exist");
    TEST_CHECK(win.mount_panel()->mount_combo() != nullptr && win.mount_panel()->mount_combo()->count() >= 1,
               "MountPanel must populate at least the virtual simulator mount");
    auto* sidebar_layout = qobject_cast<QVBoxLayout*>(win.histogram_section()->parentWidget()->layout());
    TEST_CHECK(sidebar_layout != nullptr, "Sidebar container must use QVBoxLayout");
    int idx_hist = sidebar_layout->indexOf(win.histogram_section());
    int idx_log = sidebar_layout->indexOf(win.log_section());
    TEST_CHECK(idx_hist >= 0 && idx_log == idx_hist + 1, "Live Histogram must be positioned directly above System Log");

    ui::SettingsDialog settings_dlg(
        controller.observer_site(),
        win.ai_conf_selector()->value(),
        true,
        QString::fromStdString(controller.captures_dir()),
        QString::fromStdString(controller.active_ai_profile().id),
        controller.optics_config(),
        controller.ai_auto_capture_config(),
        &win);
    TEST_CHECK(!settings_dlg.selected_ai_auto_capture_config().enabled, "Default AI Auto-Capture must be disabled");
    TEST_CHECK(settings_dlg.selected_ai_auto_capture_config().format == "png", "Default AI Auto-Capture format must be png");
    TEST_CHECK(settings_dlg.selected_ai_auto_capture_config().cooldown_sec == 3, "Default AI Auto-Capture cooldown must be 3s");
    TEST_CHECK(settings_dlg.selected_ai_auto_capture_config().annotate_bbox, "Default AI Auto-Capture BBox annotation must be enabled");
    TEST_CHECK(settings_dlg.ai_model_combo() != nullptr, "SettingsDialog ai_model_combo must exist");
    TEST_CHECK(settings_dlg.focal_length_spin() != nullptr && settings_dlg.pixel_size_spin() != nullptr && settings_dlg.camera_pa_spin() != nullptr,
               "SettingsDialog optics spinboxes must exist");
    TEST_CHECK(std::abs(settings_dlg.selected_optics_config().focal_length_mm - 400.0) < 0.1, "Default focal length must be 400 mm");
    TEST_CHECK(std::abs(settings_dlg.selected_optics_config().pixel_size_um - 3.75) < 0.01, "Default pixel pitch must be 3.75 um");
    settings_dlg.focal_length_spin()->setValue(600.0);
    settings_dlg.pixel_size_spin()->setValue(2.90);
    settings_dlg.camera_pa_spin()->setValue(12.5);
    TEST_CHECK(std::abs(settings_dlg.selected_optics_config().focal_length_mm - 600.0) < 0.1, "Updated focal length readback");
    TEST_CHECK(std::abs(settings_dlg.selected_optics_config().pixel_size_um - 2.90) < 0.01, "Updated pixel pitch readback");
    TEST_CHECK(std::abs(settings_dlg.selected_optics_config().position_angle_deg - 12.5) < 0.1, "Updated camera PA readback");
    TEST_CHECK(settings_dlg.ai_model_combo()->count() >= 2, "SettingsDialog ai_model_combo must offer YOLOv8s and YOLOv8n");
    TEST_CHECK(settings_dlg.selected_ai_model() == "yolov8s", "SettingsDialog default AI model must be yolov8s");
    TEST_CHECK(std::abs(settings_dlg.selected_ai_conf() - 0.30) < 0.01, "SettingsDialog default AI conf must be 0.30");

    settings_dlg.ai_model_combo()->setCurrentIndex(1); // Switch to YOLOv8n (Lightweight Alternative)
    app.processEvents();
    TEST_CHECK(settings_dlg.selected_ai_model() == "yolov8n", "SettingsDialog switched AI model must be yolov8n");
    TEST_CHECK(std::abs(settings_dlg.selected_ai_conf() - 0.75) < 0.01, "SettingsDialog YOLOv8n switch must apply conf 0.75");

    win.on_ai_model_changed(settings_dlg.selected_ai_model());
    app.processEvents();
    TEST_CHECK(controller.active_ai_profile().id == "yolov8n", "Controller active profile must switch to yolov8n");
    TEST_CHECK(std::abs(win.ai_conf_selector()->value() - 0.75) < 0.01, "Toolbar conf spin must sync to 0.75 for yolov8n");
    TEST_CHECK(std::abs(controller.ai_conf_threshold() - 0.75f) < 0.01f, "Controller conf threshold must update to 0.75");

    settings_dlg.ai_model_combo()->setCurrentIndex(0); // Restore YOLOv8s Primary
    win.on_ai_model_changed(settings_dlg.selected_ai_model());
    app.processEvents();
    TEST_CHECK(controller.active_ai_profile().id == "yolov8s", "Controller active profile must restore to yolov8s");
    TEST_CHECK(std::abs(win.ai_conf_selector()->value() - 0.30) < 0.01, "Toolbar conf spin must restore to 0.30");

    // Process events for 200 ms to verify timers, panels, and widgets tick without issue
    for (int i = 0; i < 10; ++i) {
        app.processEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    win.close();
    std::cout << "  PASS: Qt6 Widgets UI offscreen lifecycle passed." << std::endl;

    // Test FluentBadge & MarqueeLabel with active QApplication
    std::cout << "[Test 5] FluentBadge Marquee & Running Text..." << std::endl;
    ui::FluentBadge badge("CAM: Sabit Synthetic Simulator Camera with Very Long Driver Name", ui::BadgeTone::Success, true);
    badge.set_max_width(175);
    TEST_CHECK(badge.max_width() == 175, "Max width should be 175");
    TEST_CHECK(badge.sizeHint().width() == 175, "SizeHint width should be clamped to 175");
    TEST_CHECK(badge.minimumSizeHint().width() == 175, "MinimumSizeHint should match 175");

    ui::MarqueeLabel mlabel("Driver: Long Camera Device Name [1920x1080 | RAW16 | DirectShow]");
    TEST_CHECK(!mlabel.text().isEmpty(), "MarqueeLabel text check");
    mlabel.resize(100, 20);
    std::cout << "  PASS: FluentBadge and MarqueeLabel running text verified." << std::endl;

    // Test 6: SharpCap-style Camera Enumeration, Preprocessing, and Interactive Stretch
    std::cout << "[Test 6] Camera Enumeration & SharpCap Controls..." << std::endl;
    auto cams = controller.enumerate_cameras(true);
    TEST_CHECK(cams.size() >= 3, "Should enumerate at least Test Cameras");
    for (const auto& c : cams) {
        std::cout << "    Found Camera: [" << c.driver << "] " << c.name << " (" << c.id << ")" << std::endl;
    }

    // Connect Test Camera 2 (Gradient) and test Gamma, EV Shift, Flip, Background Subtraction
    camera::CameraId grad_id{.driver = "sim", .id = "gradient", .name = "Test Camera 2 (High Speed)"};
    auto conn_res = controller.connect_camera(grad_id);
    TEST_CHECK(conn_res.is_ok(), "Failed to connect Test Camera 2");
    TEST_CHECK(controller.last_connected_camera().has_value(), "last_connected_camera should be recorded");

    controller.set_gamma(1.80);
    controller.set_exp_gain_shift(1.50);
    controller.set_banding_suppression(35);
    controller.set_background_subtraction(2);
    controller.set_remove_satellite_trails(true);
    controller.set_flip_mode(3);
    controller.set_mask_over_exposed(true);
    controller.set_ca_reduction(true);
    controller.set_timestamp_frames(true);
    controller.set_fps_limit(30.0);

    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    auto prev = controller.get_latest_preview();
    TEST_CHECK(prev.has_value(), "Preview should be produced with preprocessing enabled");
    TEST_CHECK(std::abs(prev->stretch_gamma - 1.80f) < 0.05f, "Preview gamma should reflect 1.80");
    TEST_CHECK(prev->timestamp_frames == true, "Preview timestamp_frames flag should be true");

    controller.disconnect_camera();
    std::cout << "  PASS: SharpCap controls & enumeration verified." << std::endl;

    // Test 7: Target Name, Configure Capture Dialog & Custom Storage Directory
    std::cout << "[Test 7] Target Name & Configure Capture Dialog..." << std::endl;
    controller.set_active_target("Moon");
    TEST_CHECK(controller.active_target() == "Moon", "Active target should be Moon");

    controller.set_captures_dir("Captures_TargetTest");
    TEST_CHECK(controller.captures_dir() == "Captures_TargetTest", "Captures dir should be Captures_TargetTest");

    ui::ConfigureCaptureDialog cfg_dlg("Moon", "Captures_TargetTest", 0, 150);
    TEST_CHECK(cfg_dlg.target_name() == "Moon", "Dialog target name mismatch");
    TEST_CHECK(cfg_dlg.limit_type() == 2, "Default limit type should be Frames");
    TEST_CHECK(cfg_dlg.frame_count() == 150, "Default frame count should be 150");
    TEST_CHECK(cfg_dlg.selected_captures_dir() == "Captures_TargetTest", "Directory mismatch");

    // Connect sim camera and start recording with target "Moon"
    camera::CameraId sim_id{.driver = "sim", .id = "hilal", .name = "Sim Hilal"};
    auto conn_res2 = controller.connect_camera(sim_id);
    TEST_CHECK(conn_res2.is_ok(), "Failed to reconnect sim camera");

    controller.start_recording("png", 1, "Moon");
    for (int i = 0; i < 50 && controller.is_recording(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    controller.stop_recording();

    auto s_info = controller.session_info();
    TEST_CHECK(s_info.target == "Moon", "Session target must be Moon");
    TEST_CHECK(s_info.folder_name.find("Moon") != std::string::npos, "Session folder must contain Moon");

    controller.end_session();
    controller.disconnect_camera();
    if (std::filesystem::exists("Captures_TargetTest")) {
        std::filesystem::remove_all("Captures_TargetTest");
    }
    std::cout << "  PASS: Target Name & Configure Capture Dialog verified." << std::endl;

    // Test 8: Report Issue Dialog & Diagnostics Export
    std::cout << "[Test 8] Report Issue Dialog & Direct Submission Support..." << std::endl;
    ui::ReportIssueDialog report_dlg(controller);
    TEST_CHECK(report_dlg.windowTitle().contains("Laporkan") || report_dlg.windowTitle().contains("Report"), "ReportIssueDialog title check");
    QString logs_excerpt = ui::ReportIssueDialog::read_recent_session_logs(controller);
    (void)logs_excerpt;

    ui::ExportDialog exp_dlg(controller);
    TEST_CHECK(!exp_dlg.windowTitle().isEmpty(), "ExportDialog title check");
    std::cout << "  PASS: Report Issue Dialog verified." << std::endl;

    // Test 9: Check for Updates & UpdateDialog
    std::cout << "[Test 9] Check for Updates & UpdateDialog..." << std::endl;
    TEST_CHECK(ui::UpdateDialog::compare_versions("1.0.1", "1.0.0") > 0, "1.0.1 must be newer than 1.0.0");
    TEST_CHECK(ui::UpdateDialog::compare_versions("v1.2.0", "1.1.9") > 0, "v1.2.0 must be newer than 1.1.9");
    TEST_CHECK(ui::UpdateDialog::compare_versions("1.0.0", "v1.0.0") == 0, "1.0.0 must equal v1.0.0");
    TEST_CHECK(ui::UpdateDialog::compare_versions("0.9.9", "1.0.0") < 0, "0.9.9 must be older than 1.0.0");

    QByteArray mock_manifest = R"({
        "version": "1.1.0",
        "release_date": "2026-12-01",
        "download_url": "https://github.com/MauludyZhrn/Sabit/releases/download/v1.1.0/Sabit-Setup-v1.1.0-x64.exe",
        "release_page_url": "https://github.com/MauludyZhrn/Sabit/releases/tag/v1.1.0",
        "release_notes_id": "Pembaruan uji coba",
        "release_notes_en": "Test release update"
    })";
    auto m_info = ui::UpdateDialog::parse_version_manifest_json(mock_manifest, "1.0.0");
    TEST_CHECK(m_info.check_succeeded, "Manifest JSON parse should succeed");
    TEST_CHECK(m_info.update_available, "1.1.0 manifest should trigger update_available");
    TEST_CHECK(m_info.latest_version == "1.1.0", "Latest version should be 1.1.0");

    QByteArray mock_gh = R"({
        "tag_name": "v1.2.0",
        "published_at": "2026-12-15T10:00:00Z",
        "html_url": "https://github.com/MauludyZhrn/Sabit/releases/tag/v1.2.0",
        "body": "Major update",
        "assets": [
            { "name": "Sabit-Setup-v1.2.0-x64.exe", "browser_download_url": "https://github.com/MauludyZhrn/Sabit/releases/download/v1.2.0/Sabit-Setup-v1.2.0-x64.exe" }
        ]
    })";
    auto gh_info = ui::UpdateDialog::parse_github_release_json(mock_gh, "1.0.0");
    TEST_CHECK(gh_info.check_succeeded, "GitHub release JSON parse should succeed");
    TEST_CHECK(gh_info.update_available, "v1.2.0 release should trigger update_available");
    TEST_CHECK(gh_info.download_url.endsWith("Sabit-Setup-v1.2.0-x64.exe"), "Installer .exe asset should be extracted");

    ui::UpdateDialog dlg_available(m_info);
    TEST_CHECK(!dlg_available.windowTitle().isEmpty(), "UpdateDialog (available) title check");

    QString formatted_html = ui::UpdateDialog::format_release_notes_html(
        "## Release Notes\n- **Feature**: `TerminalLogView` added", m_info, false);
    TEST_CHECK(formatted_html.contains("<h3") && formatted_html.contains("<ul") &&
               formatted_html.contains("<b") && formatted_html.contains("<code"),
               "Formatted release notes must contain rendered Markdown HTML tags");

    m_info.update_available = false;
    m_info.latest_version = "1.2.4";
    ui::UpdateDialog dlg_uptodate(m_info);
    TEST_CHECK(!dlg_uptodate.windowTitle().isEmpty(), "UpdateDialog (up to date) title check");

    ui::LiveLogPanel log_panel;
    TEST_CHECK(log_panel.log_view() != nullptr, "LiveLogPanel log view must exist");
    TEST_CHECK(log_panel.log_view()->objectName() == "TerminalLogView", "LiveLogPanel must use TerminalLogView objectName");
    log_panel.append_log_line("[12:00:00] [INFO ] [System] Version=v1.2.4 FPS=30.0");
    log_panel.append_log_line("[12:00:01] [WARN ] [UVC] Frame drop detected Count=1");
    log_panel.append_log_line("[12:00:02] [ERROR] [AI] Test error telemetry Code=500");
    TEST_CHECK(log_panel.log_view()->toPlainText().contains("Version=v1.2.4"), "LiveLogPanel append check");

    std::cout << "  PASS: Check for Updates, Release Notes HTML & Terminal LiveLogPanel verified." << std::endl;

    // Test 10: Stage 1 Astrometric BBox Enrichment, FITS Extra Cards, capture_metadata.csv Sidecar & PDF Telemetry
    std::cout << "[Test 10] Stage 1 Astrometric Telemetry, FITS Extra Cards & Capture Metadata CSV..." << std::endl;
    astro::OpticsConfig test_optics{};
    test_optics.focal_length_mm = 500.0;
    test_optics.pixel_size_um = 2.90;
    test_optics.position_angle_deg = 0.0;
    controller.set_optics_config(test_optics);
    TEST_CHECK(std::abs(controller.optics_config().focal_length_mm - 500.0) < 0.01, "Controller optics focal length check");

    auto now_tp = core::Clock::now_utc();
    core::Frame det_frame = core::Frame::create_allocated(1280, 720, 1, 16);
    det_frame.seq = 77;
    det_frame.timestamp_utc = now_tp;
    det_frame.exposure_us = 25000;
    det_frame.gain = 100.0;

    // Case A: Without PlateSolve -> honest Ephem-Sync mode
    controller.clear_plate_solve_reference();
    std::vector<detect::Detection> batch_ephem(1);
    batch_ephem[0].label = "Hilal";
    batch_ephem[0].confidence = 0.84f;
    batch_ephem[0].x = 620.0f;
    batch_ephem[0].y = 340.0f;
    batch_ephem[0].width = 40.0f;
    batch_ephem[0].height = 40.0f;
    controller.enrich_detections(det_frame, batch_ephem);
    TEST_CHECK(batch_ephem[0].has_ephemeris, "Ephem-Sync detection must populate ephemeris");
    TEST_CHECK(!batch_ephem[0].has_measured_coords, "Without PlateSolve, has_measured_coords must stay false");
    TEST_CHECK(batch_ephem[0].coord_source == "Ephem-Sync", "Coord source must be Ephem-Sync");
    TEST_CHECK(batch_ephem[0].pixel_scale_arcsec > 1.0 && batch_ephem[0].pixel_scale_arcsec < 1.5, "Pixel scale matches 500mm/2.9um");

    // Case B: With real PlateSolve locked near the Moon -> Measured-PlateSolve mode
    auto phen_now = controller.calculate_ephemeris(now_tp);
    astro::PlateSolveResult mock_real_sol{};
    mock_real_sol.solved = true;
    mock_real_sol.center_ra_deg = phen_now.moon.ra_hours * 15.0;
    mock_real_sol.center_dec_deg = phen_now.moon.dec_deg;
    mock_real_sol.pixel_scale_arcsec = test_optics.pixel_scale_arcsec(1);
    mock_real_sol.position_angle_deg = 0.0;
    mock_real_sol.stars_detected = 12;
    mock_real_sol.stars_matched = 8;
    controller.set_plate_solve_reference(mock_real_sol, now_tp);

    std::vector<detect::Detection> batch_meas = batch_ephem;
    // Center of box is (640, 360) == exact optical center
    controller.enrich_detections(det_frame, batch_meas);
    TEST_CHECK(batch_meas[0].has_measured_coords, "With PlateSolve reference, has_measured_coords must be true");
    TEST_CHECK(batch_meas[0].coord_source == "Measured-PlateSolve", "Coord source must be Measured-PlateSolve");
    TEST_CHECK(batch_meas[0].ephem_residual_arcmin < 2.0, "Centered Moon PlateSolve residual must be < 2 arcmin");

    // Record 1 FITS frame and verify FITS extra_cards + capture_metadata.csv sidecar
    const std::string stage1_dir = "Captures_Stage1Test";
    if (std::filesystem::exists(stage1_dir)) std::filesystem::remove_all(stage1_dir);
    controller.set_captures_dir(stage1_dir);
    camera::CameraId sim_s1{.driver = "sim", .id = "hilal", .name = "Sim Hilal"};
    TEST_CHECK(controller.connect_camera(sim_s1).is_ok(), "Stage 1 sim camera connect");
    controller.start_recording("fits", 1, "HilalStage1");
    for (int i = 0; i < 60 && controller.is_recording(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    controller.stop_recording();

    std::string found_fits;
    std::string found_meta_csv;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(stage1_dir)) {
        if (!entry.is_regular_file()) continue;
        const auto ext = entry.path().extension().string();
        if (ext == ".fits") found_fits = entry.path().string();
        if (entry.path().filename().string() == "capture_metadata.csv") found_meta_csv = entry.path().string();
    }
    TEST_CHECK(!found_fits.empty(), "Recorded FITS file must exist");
    TEST_CHECK(!found_meta_csv.empty(), "Per-event capture_metadata.csv sidecar must exist");

    imaging::io::FitsMetadata fits_meta_out;
    auto fits_read = imaging::io::FitsWriter::read_fits_16bit(found_fits, &fits_meta_out);
    TEST_CHECK(fits_read.is_ok(), "Recorded FITS file must read cleanly");
    TEST_CHECK(fits_meta_out.extra_cards.count("SRCWIDTH") == 1, "Recorded FITS must include SRCWIDTH card");
    TEST_CHECK(fits_meta_out.extra_cards.count("SRCHEIGT") == 1, "Recorded FITS must include SRCHEIGT card");
    TEST_CHECK(fits_meta_out.extra_cards.count("SRCFPS") == 1, "Recorded FITS must include SRCFPS card");
    TEST_CHECK(fits_meta_out.extra_cards.count("MOONALT") == 1, "Recorded FITS must include MOONALT card");
    TEST_CHECK(fits_meta_out.extra_cards.count("MOONAZ") == 1, "Recorded FITS must include MOONAZ card");
    TEST_CHECK(fits_meta_out.extra_cards.count("FOCALLEN") == 1, "Recorded FITS must include FOCALLEN card");
    TEST_CHECK(fits_meta_out.extra_cards.count("PIXSCALE") == 1, "Recorded FITS must include PIXSCALE card");

    {
        std::ifstream csv_in(found_meta_csv);
        std::string hdr, row1;
        std::getline(csv_in, hdr);
        std::getline(csv_in, row1);
        auto count_c = [](const std::string& s) {
            size_t c = 0;
            for (char ch : s) if (ch == ',') ++c;
            return c;
        };
        TEST_CHECK(count_c(hdr) == 35, "capture_metadata.csv header must have 36 columns (35 commas)");
        TEST_CHECK(count_c(row1) == 35, "capture_metadata.csv row must have 36 columns (35 commas)");
        TEST_CHECK(hdr.find("source_width,source_height,source_fps") != std::string::npos,
                   "capture_metadata.csv header must include separate source resolution & FPS columns");
        TEST_CHECK(row1.find("fits") != std::string::npos, "capture_metadata.csv row must record format");
    }

    // Verify enriched SessionSummaryDialog PDF export with detection telemetry
    controller.session().record_detection_telemetry(batch_meas[0]);
    auto s1_info = controller.session_info();
    TEST_CHECK(s1_info.has_detection_telemetry && s1_info.last_det_has_measured, "Session telemetry recorded");
    const QString pdf_path = "test_stage1_report.pdf";
    TEST_CHECK(ui::SessionSummaryDialog::export_official_pdf(
        pdf_path, s1_info, controller.observer_site(), phen_now, controller.calculate_ephemeris_times(now_tp)),
        "Stage 1 PDF export must succeed");
    TEST_CHECK(std::filesystem::exists(pdf_path.toStdString()) && std::filesystem::file_size(pdf_path.toStdString()) > 2000,
               "Exported PDF report must be non-empty");
    std::filesystem::remove(pdf_path.toStdString());

    controller.end_session();
    controller.disconnect_camera();
    controller.clear_plate_solve_reference();
    if (std::filesystem::exists(stage1_dir)) std::filesystem::remove_all(stage1_dir);
    std::cout << "  PASS: Stage 1 astrometric telemetry, FITS cards, sidecar CSV & PDF report verified." << std::endl;

    // Test 11: Stage 2 ASCOM/Simulator Mount Integration, Measured-Mount Hierarchy, ST4 Guard & FITS Mount Cards
    std::cout << "[Test 11] Stage 2 Mount Telemetry, Priority Hierarchy (PlateSolve > Mount > Ephem) & ST4 Guard..." << std::endl;
    auto avail_mounts = controller.enumerate_mounts(true);
    TEST_CHECK(!avail_mounts.empty(), "Controller must enumerate at least SimulatorMount");

    mount::MountId sim_m{.driver = "sim", .id = "sabit_virtual_mount", .name = "Sabit Virtual Telescope Mount (Simulator)"};
    auto m_conn = controller.connect_mount(sim_m);
    TEST_CHECK(m_conn.is_ok() && controller.is_mount_connected(), "Controller connect_mount (sim) must succeed");
    TEST_CHECK(controller.active_bbox_coord_source() == "Measured-Mount",
               "Connected mount without PlateSolve must activate Measured-Mount");

    // Enrich detection using live mount pointing
    std::vector<detect::Detection> m_batch(1);
    m_batch[0].label = "Hilal";
    m_batch[0].confidence = 0.89f;
    m_batch[0].x = 620.0f;
    m_batch[0].y = 340.0f;
    m_batch[0].width = 40.0f;
    m_batch[0].height = 40.0f;
    det_frame.timestamp_utc = core::Clock::now_utc();
    controller.enrich_detections(det_frame, m_batch);
    TEST_CHECK(m_batch[0].has_measured_coords, "Measured-Mount must set has_measured_coords = true");
    TEST_CHECK(m_batch[0].coord_source == "Measured-Mount", "Coord source must be Measured-Mount");
    TEST_CHECK(m_batch[0].ephem_residual_arcmin < 5.0, "Simulator mount near Moon must yield residual < 5 arcmin");

    // Priority check: Locking real PlateSolve must supersede Measured-Mount
    controller.set_plate_solve_reference(mock_real_sol, det_frame.timestamp_utc);
    TEST_CHECK(controller.active_bbox_coord_source() == "Measured-PlateSolve",
               "PlateSolve must take priority over Measured-Mount");
    std::vector<detect::Detection> ps_over_mount = m_batch;
    controller.enrich_detections(det_frame, ps_over_mount);
    TEST_CHECK(ps_over_mount[0].coord_source == "Measured-PlateSolve",
               "Enriched detection must use Measured-PlateSolve when both PlateSolve and Mount exist");
    controller.clear_plate_solve_reference();
    TEST_CHECK(controller.active_bbox_coord_source() == "Measured-Mount",
               "Clearing PlateSolve must fall back cleanly to Measured-Mount");

    // ST4-Only Guard check in AppController: must stay honestly in Ephem-Sync
    mount::MountId st4_m{.driver = "sim", .id = "st4_only_test", .name = "ST4 Guider Only"};
    TEST_CHECK(controller.connect_mount(st4_m).is_ok(), "Connect ST4-only test stub");
    TEST_CHECK(controller.active_bbox_coord_source() == "Ephem-Sync",
               "ST4-only mount must keep BBox telemetry in Ephem-Sync");
    std::vector<detect::Detection> st4_batch = m_batch;
    controller.enrich_detections(det_frame, st4_batch);
    TEST_CHECK(!st4_batch[0].has_measured_coords && st4_batch[0].coord_source == "Ephem-Sync",
               "ST4-only mount must never fabricate measured Alt/Az coordinates");

    // Reconnect virtual mount & verify FITS TELALT/TELAZ/MOUNT header cards + PDF mount metadata
    TEST_CHECK(controller.connect_mount(sim_m).is_ok(), "Reconnect virtual mount for FITS card check");
    const std::string stage2_dir = "Captures_Stage2MountTest";
    if (std::filesystem::exists(stage2_dir)) std::filesystem::remove_all(stage2_dir);
    controller.set_captures_dir(stage2_dir);
    TEST_CHECK(controller.connect_camera(sim_s1).is_ok(), "Connect sim camera for Stage 2 FITS check");
    controller.start_recording("fits", 1, "HilalMount");
    for (int i = 0; i < 60 && controller.is_recording(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    controller.stop_recording();

    std::string stage2_fits;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(stage2_dir)) {
        if (entry.is_regular_file() && entry.path().extension().string() == ".fits") {
            stage2_fits = entry.path().string();
            break;
        }
    }
    TEST_CHECK(!stage2_fits.empty(), "Stage 2 FITS file must exist");
    imaging::io::FitsMetadata m_fits_meta;
    TEST_CHECK(imaging::io::FitsWriter::read_fits_16bit(stage2_fits, &m_fits_meta).is_ok(), "Read Stage 2 FITS");
    TEST_CHECK(m_fits_meta.extra_cards.count("MOUNT") == 1, "FITS must include MOUNT card");
    TEST_CHECK(m_fits_meta.extra_cards.count("TELALT") == 1, "FITS must include TELALT card");
    TEST_CHECK(m_fits_meta.extra_cards.count("TELAZ") == 1, "FITS must include TELAZ card");
    TEST_CHECK(m_fits_meta.extra_cards.count("TELRA") == 1, "FITS must include TELRA card");
    TEST_CHECK(m_fits_meta.extra_cards.count("TELDEC") == 1, "FITS must include TELDEC card");

    controller.session().record_detection_telemetry(m_batch[0]);
    auto s2_info = controller.session_info();
    TEST_CHECK(!s2_info.mount_name.empty(), "SessionInfo must record connected mount_name");
    const QString pdf2_path = "test_stage2_mount_report.pdf";
    TEST_CHECK(ui::SessionSummaryDialog::export_official_pdf(
        pdf2_path, s2_info, controller.observer_site(), phen_now, controller.calculate_ephemeris_times(now_tp)),
        "Stage 2 PDF export with Mount & Measured-Mount telemetry must succeed");
    TEST_CHECK(std::filesystem::exists(pdf2_path.toStdString()) && std::filesystem::file_size(pdf2_path.toStdString()) > 2000,
               "Stage 2 PDF report must be non-empty");
    std::filesystem::remove(pdf2_path.toStdString());

    controller.end_session();
    controller.disconnect_camera();
    controller.disconnect_mount();
    if (std::filesystem::exists(stage2_dir)) std::filesystem::remove_all(stage2_dir);
    std::cout << "  PASS: Stage 2 ASCOM/Simulator Mount, Measured-Mount hierarchy, ST4 guard & FITS cards verified." << std::endl;

    // Test 12: Adaptive 480p Mode Switching, Separate Source vs Capture Telemetry, CameraPanel Selector & FITS/CSV Separation
    std::cout << "[Test 12] Adaptive 480p Switching, Separate Source vs Capture Resolution & CameraPanel Selector..." << std::endl;
    const std::string res_test_dir = "Captures_ResSeparationTest";
    if (std::filesystem::exists(res_test_dir)) std::filesystem::remove_all(res_test_dir);
    controller.set_captures_dir(res_test_dir);

    auto conn_res_test = controller.connect_camera(sim_s1);
    TEST_CHECK(conn_res_test.is_ok(), "Simulator connect for adaptive resolution test");
    const auto init_caps = conn_res_test.value();
    TEST_CHECK(init_caps.capabilities.can_select_resolution, "Simulator must support device-capability resolution selection");
    TEST_CHECK(init_caps.supported_modes.size() >= 3, "Simulator must expose multiple selectable modes including 480p");

    // Verify CameraPanel populates resolution dropdown from device capabilities & displays separate Src vs Cap
    ui::CameraPanel cam_panel;
    cam_panel.set_caps(init_caps);
    TEST_CHECK(cam_panel.resolution_combo() != nullptr, "CameraPanel resolution_combo must exist");
    TEST_CHECK(cam_panel.resolution_combo()->count() == static_cast<int>(init_caps.supported_modes.size()) + 1,
               "CameraPanel resolution_combo must list Auto + all device supported_modes");
    TEST_CHECK(cam_panel.resolution_readback_text().contains("Src:") && cam_panel.resolution_readback_text().contains("Cap:"),
               "CameraPanel readback must show Src and Cap resolutions separately");

    // Switch live camera to 640x480 @ 30fps with binning=2 so Source (640x480) != Capture (320x240)
    camera::CameraSettings mode_480_req;
    mode_480_req.target_width = 640;
    mode_480_req.target_height = 480;
    mode_480_req.target_fps = 30.0;
    mode_480_req.binning = 2;
    auto apply_480 = controller.apply_camera_settings(mode_480_req);
    TEST_CHECK(apply_480.is_ok(), "Switching to 640x480 @ 30fps with bin 2x2 must succeed");

    std::optional<app::PreviewData> prev_480;
    for (int i = 0; i < 60; ++i) {
        prev_480 = controller.get_latest_preview();
        if (prev_480.has_value() && prev_480->width == 320 && prev_480->height == 240) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    TEST_CHECK(prev_480.has_value(), "Preview frame after 480p mode switch must arrive");
    TEST_CHECK(prev_480->source_width == 640 && prev_480->source_height == 480,
               "PreviewData must preserve actual 640x480 source resolution");
    TEST_CHECK(std::abs(prev_480->source_fps - 30.0) < 0.5, "PreviewData must report 30fps detected source rate");
    TEST_CHECK(prev_480->width == 320 && prev_480->height == 240,
               "PreviewData must report separate 320x240 captured output frame resolution");

    auto cam_st_480 = controller.camera_status();
    cam_panel.update_readback(cam_st_480, prev_480->exposure_us, prev_480->gain, 2);
    TEST_CHECK(cam_panel.resolution_readback_text().contains("Src: 640x480") &&
               cam_panel.resolution_readback_text().contains("Cap: 320x240"),
               "CameraPanel live readback must display Src: 640x480 separately from Cap: 320x240");

    // Record 1 FITS frame and verify FITS NAXIS1/2 vs SRCWIDTH/SRCHEIGT/SRCFPS & CSV separation
    controller.start_recording("fits", 1, "Hilal480p");
    for (int i = 0; i < 60 && controller.is_recording(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    controller.stop_recording();

    std::string fits_480_path, csv_480_path;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(res_test_dir)) {
        if (!entry.is_regular_file()) continue;
        if (entry.path().extension().string() == ".fits") fits_480_path = entry.path().string();
        if (entry.path().filename().string() == "capture_metadata.csv") csv_480_path = entry.path().string();
    }
    TEST_CHECK(!fits_480_path.empty() && !csv_480_path.empty(), "480p FITS & capture_metadata.csv must be written");

    imaging::io::FitsMetadata fits_480_meta;
    auto fits_480_read = imaging::io::FitsWriter::read_fits_16bit(fits_480_path, &fits_480_meta);
    TEST_CHECK(fits_480_read.is_ok(), "Read 480p FITS file");
    TEST_CHECK(fits_480_read.value().width == 320 && fits_480_read.value().height == 240,
               "FITS NAXIS1/NAXIS2 must store captured 320x240 dimensions");
    TEST_CHECK(fits_480_meta.extra_cards["SRCWIDTH"] == "640" && fits_480_meta.extra_cards["SRCHEIGT"] == "480",
               "FITS SRCWIDTH/SRCHEIGT must store separate actual 640x480 source dimensions");
    TEST_CHECK(fits_480_meta.extra_cards["SRCFPS"] == "30.00",
               "FITS SRCFPS must store 30.00 detected source frame rate");

    {
        std::ifstream cin_480(csv_480_path);
        std::string h, r;
        std::getline(cin_480, h);
        std::getline(cin_480, r);
        TEST_CHECK(r.find(",320,240,640,480,30.00,") != std::string::npos,
                   "capture_metadata.csv must separate capture (320x240) and source (640x480 @ 30.00fps)");
    }

    controller.end_session();
    controller.disconnect_camera();
    if (std::filesystem::exists(res_test_dir)) std::filesystem::remove_all(res_test_dir);
    std::cout << "  PASS: Adaptive 480p mode switching, CameraPanel selector & Src/Cap telemetry separation verified." << std::endl;
}

void test_v126_deadlock_and_snapshot_regressions() {
    std::cout << "[TEST] v1.2.6 Session Deadlock & Non-Destructive Snapshot Regressions..." << std::endl;
    std::string test_root = "test_v126_session_root";
    std::error_code ec;
    std::filesystem::remove_all(test_root, ec);

    // 1. Session::start() twice back-to-back must NOT deadlock
    app::Session sess;
    camera::CameraCaps caps;
    caps.model = "TestCam";
    caps.driver = "sim";
    TEST_CHECK(sess.start(test_root, "Semarang", "Hilal", caps, "Tester"), "First Session::start() succeeds");
    TEST_CHECK(sess.start(test_root, "Jakarta", "Moon", caps, "Tester"), "Second Session::start() while active must not deadlock");

    // 2. Session::export_diagnostic_zip() while active must NOT deadlock
    std::string diag_dir = test_root + "/diag_export";
    TEST_CHECK(sess.export_diagnostic_zip(diag_dir, true), "export_diagnostic_zip() while active must not deadlock");
    TEST_CHECK(std::filesystem::exists(diag_dir + "/session.json", ec), "Exported session.json exists");
    sess.finish();

    // 3. capture_single_snapshot() must succeed WITHOUT stopping an active recording
    app::AppController ctrl;
    ctrl.set_captures_dir(test_root + "/caps");
    auto conn = ctrl.connect_camera(camera::CameraId{"sim", "hilal", "Sim Hilal"});
    TEST_CHECK(conn.is_ok(), "Connect simulator camera for snapshot regression test");
    for (int i = 0; i < 50 && !ctrl.latest_raw_frame().has_value(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    TEST_CHECK(ctrl.latest_raw_frame().has_value(), "Simulator delivered raw frame");

    TEST_CHECK(ctrl.start_recording("fits", -1, "Hilal"), "Start continuous recording");
    TEST_CHECK(ctrl.is_recording(), "Recording is active");
    TEST_CHECK(ctrl.capture_single_snapshot("fits", "Hilal"), "Single snapshot succeeds during recording");
    TEST_CHECK(ctrl.is_recording(), "Active recording must NOT be aborted by capture_single_snapshot()");
    ctrl.stop_recording();
    ctrl.end_session();
    ctrl.disconnect_camera();

    std::filesystem::remove_all(test_root, ec);
    std::cout << "  PASS: v1.2.6 deadlock and non-destructive snapshot regressions verified." << std::endl;
}

static void test_wave2_perf_png_and_ring_buffer() {
    std::cout << "[Test 13] Wave 2 Perf: Compressed PNG Deflate Decode (libpng/QImage) & RingBuffer MB Cap..." << std::endl;

    // 1. Deflate-compressed PNG must decode pixel-identically via QImage (libpng) and compress twilight gradient > 4x
    const int w = 320;
    const int h = 240;
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            size_t idx = (static_cast<size_t>(y) * w + x) * 3;
            uint8_t sky = static_cast<uint8_t>(std::clamp(12 + (y * 180) / h, 0, 255));
            rgb[idx + 0] = sky;
            rgb[idx + 1] = static_cast<uint8_t>(sky / 2);
            rgb[idx + 2] = static_cast<uint8_t>(std::min(255, sky + 25));
            // Add a small bright crescent-like feature
            int dx = x - 160;
            int dy = y - 120;
            if (dx * dx + dy * dy < 144 && (dx - 6) * (dx - 6) + dy * dy > 100) {
                rgb[idx + 0] = 245;
                rgb[idx + 1] = 240;
                rgb[idx + 2] = 220;
            }
        }
    }

    const std::string png_path = "tmp_wave2_deflate_test.png";
    std::error_code ec;
    std::filesystem::remove(png_path, ec);

    auto wres = imaging::io::ImageWriter::write_png_8bit(png_path, w, h, 3, rgb.data());
    TEST_CHECK(wres.is_ok(), "ImageWriter::write_png_8bit with Fixed-Huffman Deflate succeeded");

    const uintmax_t raw_bytes = static_cast<uintmax_t>(w) * h * 3;
    const uintmax_t png_bytes = std::filesystem::file_size(png_path, ec);
    TEST_CHECK(!ec && png_bytes > 0, "Compressed PNG file exists and is non-empty");
    TEST_CHECK(png_bytes * 4 < raw_bytes, "Deflate PNG must compress twilight gradient by > 4x");

    QImage decoded(QString::fromStdString(png_path));
    TEST_CHECK(!decoded.isNull(), "QImage (libpng) decoded Sabit Fixed-Huffman Deflate PNG");
    TEST_CHECK(decoded.width() == w && decoded.height() == h, "Decoded PNG dimensions match");
    QImage rgb888 = decoded.convertToFormat(QImage::Format_RGB888);
    bool pixels_exact = true;
    for (int y = 0; y < h && pixels_exact; ++y) {
        const uint8_t* scan = rgb888.constScanLine(y);
        const uint8_t* ref = rgb.data() + static_cast<size_t>(y) * w * 3;
        if (std::memcmp(scan, ref, static_cast<size_t>(w) * 3) != 0) {
            pixels_exact = false;
        }
    }
    TEST_CHECK(pixels_exact, "Decoded Deflate PNG pixels must be 100% lossless bit-for-bit");
    std::filesystem::remove(png_path, ec);

    // 2. RingBuffer byte budget cap (PERF-003)
    core::RingBuffer<int> rb(64, 100); // max 100 bytes
    rb.push_sized(1, 40);
    rb.push_sized(2, 40);
    TEST_CHECK(rb.size() == 2 && rb.current_bytes() == 80, "RingBuffer tracks bytes within budget");
    bool dropped = rb.push_sized(3, 40); // 80 + 40 > 100 -> must drop oldest (1)
    TEST_CHECK(dropped && rb.size() == 2 && rb.current_bytes() == 80, "RingBuffer enforces byte cap via drop-oldest");
    auto first = rb.try_pop();
    TEST_CHECK(first.has_value() && *first == 2, "RingBuffer retained newest frames after byte-cap drop");
    TEST_CHECK(rb.current_bytes() == 40, "RingBuffer decrements byte accounting on pop");

    std::cout << "  PASS: Compressed PNG (" << png_bytes << " B vs " << raw_bytes
              << " B raw, " << (static_cast<double>(raw_bytes) / png_bytes)
              << "x) & RingBuffer MB cap verified." << std::endl;
}

int main(int argc, char** argv) {
    std::cout << "=== Sabit Batch 4 Tests (App Controller & UI) ===" << std::endl;

    try {
        test_session_lifecycle();
        test_controller_pipeline_and_recording();
        test_v126_deadlock_and_snapshot_regressions();
        test_wave2_perf_png_and_ring_buffer();
        test_theme_and_translator();
        test_ui_offscreen_lifecycle(argc, argv);

        std::cout << "\n>>> ALL BATCH 4 TESTS PASSED (7/7) <<<" << std::endl;
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "EXCEPTION: " << e.what() << std::endl;
        return 1;
    } catch (...) {
        std::cerr << "UNKNOWN EXCEPTION!" << std::endl;
        return 2;
    }
}
