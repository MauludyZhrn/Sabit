#ifndef SABIT_UI_MOUNT_PANEL_H
#define SABIT_UI_MOUNT_PANEL_H

#include "src/mount/imount.h"
#include "src/ui/fluent/fluent_badge.h"

#include <QComboBox>
#include <QLabel>
#include <QPushButton>
#include <QWidget>
#include <optional>
#include <string>
#include <vector>

namespace sabit::ui {

class MountPanel : public QWidget {
    Q_OBJECT
public:
    explicit MountPanel(QWidget* parent = nullptr);
    ~MountPanel() override = default;

    void set_available_mounts(const std::vector<mount::MountId>& mounts, const std::string& select_id = "");
    void set_connecting(bool connecting);
    void update_telemetry(
        const mount::MountTelemetry& tel,
        const mount::MountCapabilities& caps,
        const std::string& active_coord_source
    );
    void retranslate_ui();

    [[nodiscard]] std::optional<mount::MountId> selected_mount() const;
    [[nodiscard]] QComboBox* mount_combo() const { return mount_combo_; }
    [[nodiscard]] QPushButton* connect_button() const { return btn_connect_; }

signals:
    void rescan_requested();
    void setup_requested(const QString& prog_id);
    void connect_requested(const mount::MountId& id);
    void disconnect_requested();
    void goto_moon_requested();
    void sync_moon_requested();
    void tracking_toggled(bool enabled);
    void abort_requested();

private:
    void sync_button_states();

    std::vector<mount::MountId> mounts_;
    bool is_connected_{false};
    bool is_connecting_{false};
    bool is_st4_only_{false};
    mount::MountCapabilities last_caps_{};

    QLabel* lbl_driver_{nullptr};
    QComboBox* mount_combo_{nullptr};
    QPushButton* btn_rescan_{nullptr};
    QPushButton* btn_setup_{nullptr};
    QPushButton* btn_connect_{nullptr};
    FluentBadge* status_badge_{nullptr};

    QLabel* lbl_alt_az_{nullptr};
    QLabel* val_alt_az_{nullptr};
    QLabel* lbl_ra_dec_{nullptr};
    QLabel* val_ra_dec_{nullptr};
    QLabel* lbl_bbox_src_{nullptr};
    FluentBadge* bbox_src_badge_{nullptr};

    QPushButton* btn_goto_moon_{nullptr};
    QPushButton* btn_sync_moon_{nullptr};
    QPushButton* btn_track_{nullptr};
    QPushButton* btn_abort_{nullptr};

    QLabel* st4_warning_lbl_{nullptr};
};

} // namespace sabit::ui

#endif // SABIT_UI_MOUNT_PANEL_H
