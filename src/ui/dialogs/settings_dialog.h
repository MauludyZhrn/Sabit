#ifndef SABIT_UI_SETTINGS_DIALOG_H
#define SABIT_UI_SETTINGS_DIALOG_H

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include "src/astro/site.h"
#include "src/astro/ephemeris.h"
#include "src/app/app_controller.h"
#include "src/ui/i18n/translator.h"
#include "src/ui/theme/theme_manager.h"

namespace sabit::ui {

class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    explicit SettingsDialog(
        const astro::Site& current_site = astro::Site{"Semarang", -6.9932, 110.4203, 50.0, 7.0, true},
        double current_ai_conf = 0.30,
        bool align_enabled = true,
        const QString& current_capture_dir = "Captures",
        const QString& current_ai_model = "yolov8s",
        const astro::OpticsConfig& current_optics = astro::OpticsConfig{},
        const app::AiAutoCaptureConfig& current_ai_auto_cap = app::AiAutoCaptureConfig{},
        QWidget* parent = nullptr);
    ~SettingsDialog() override = default;

    [[nodiscard]] ThemeType selected_theme() const;
    [[nodiscard]] Language selected_language() const;
    [[nodiscard]] astro::Site selected_site() const;
    [[nodiscard]] astro::OpticsConfig selected_optics_config() const;
    [[nodiscard]] QString selected_ai_model() const;
    [[nodiscard]] double selected_ai_conf() const;
    [[nodiscard]] app::AiAutoCaptureConfig selected_ai_auto_capture_config() const;
    [[nodiscard]] bool selected_align_enabled() const;
    [[nodiscard]] QString selected_default_format() const;
    [[nodiscard]] QString selected_capture_dir() const;
    [[nodiscard]] QString selected_log_dir() const;
    [[nodiscard]] QString selected_filename_template() const;
    [[nodiscard]] bool selected_log_csv_enabled() const;
    [[nodiscard]] bool selected_separate_folders_enabled() const;

    [[nodiscard]] QComboBox* ai_model_combo() const { return ai_model_combo_; }
    [[nodiscard]] QDoubleSpinBox* ai_conf_spin() const { return ai_conf_spin_; }
    [[nodiscard]] QDoubleSpinBox* focal_length_spin() const { return focal_length_spin_; }
    [[nodiscard]] QDoubleSpinBox* pixel_size_spin() const { return pixel_size_spin_; }
    [[nodiscard]] QDoubleSpinBox* camera_pa_spin() const { return camera_pa_spin_; }

private slots:
    void on_reset_defaults();
    void on_export_settings();
    void on_import_settings();

private:
    QTabWidget* tabs_{nullptr};

    // Tab 1: General
    QCheckBox* auto_reconnect_check_{nullptr};
    QCheckBox* prevent_sleep_check_{nullptr};
    QCheckBox* gpu_accel_check_{nullptr};
    QComboBox* theme_combo_{nullptr};
    QComboBox* lang_combo_{nullptr};

    // Tab 2: Cameras
    QDoubleSpinBox* default_exp_spin_{nullptr};
    QDoubleSpinBox* default_gain_spin_{nullptr};
    QComboBox* default_bin_combo_{nullptr};
    QComboBox* backend_combo_{nullptr};
    QCheckBox* cooler_auto_check_{nullptr};

    // Tab 3: Location
    QComboBox* site_preset_combo_{nullptr};
    QDoubleSpinBox* lat_spin_{nullptr};
    QDoubleSpinBox* lon_spin_{nullptr};
    QDoubleSpinBox* elev_spin_{nullptr};
    double site_tz_offset_{7.0};
    std::string custom_site_name_;

    // Tab 4: Astro Criteria
    QComboBox* criteria_combo_{nullptr};
    QDoubleSpinBox* min_alt_spin_{nullptr};
    QDoubleSpinBox* min_elong_spin_{nullptr};
    QDoubleSpinBox* pressure_spin_{nullptr};
    QDoubleSpinBox* temp_spin_{nullptr};

    // Tab 5: Hardware & AI
    QComboBox* align_mode_combo_{nullptr};
    QDoubleSpinBox* fov_spin_{nullptr};
    QDoubleSpinBox* focal_length_spin_{nullptr};
    QDoubleSpinBox* pixel_size_spin_{nullptr};
    QDoubleSpinBox* camera_pa_spin_{nullptr};
    QLabel* pixel_scale_lbl_{nullptr};
    QComboBox* ai_model_combo_{nullptr};
    QLabel* ai_model_info_lbl_{nullptr};
    QDoubleSpinBox* ai_conf_spin_{nullptr};
    QCheckBox* ai_auto_cap_check_{nullptr};
    QComboBox* ai_auto_cap_fmt_combo_{nullptr};
    QSpinBox* ai_auto_cap_cooldown_spin_{nullptr};
    QCheckBox* ai_auto_cap_bbox_check_{nullptr};
    QCheckBox* auto_align_check_{nullptr};

    // Tab 6: Saving Filenames
    QComboBox* default_fmt_combo_{nullptr};
    QLineEdit* capture_dir_edit_{nullptr};
    QLineEdit* log_dir_edit_{nullptr};
    QLineEdit* filename_tpl_edit_{nullptr};
    QCheckBox* save_fits_hdr_check_{nullptr};
    QCheckBox* log_csv_check_{nullptr};
    QCheckBox* separate_folders_check_{nullptr};

    // Tab 7: Memory CPU
    QSpinBox* ring_buffer_spin_{nullptr};
    QSpinBox* worker_threads_spin_{nullptr};
    QComboBox* onnx_ep_combo_{nullptr};
    QCheckBox* prealloc_check_{nullptr};
};

} // namespace sabit::ui

#endif // SABIT_UI_SETTINGS_DIALOG_H
