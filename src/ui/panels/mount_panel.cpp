#include "src/ui/panels/mount_panel.h"
#include "src/ui/i18n/translator.h"

#include <QGridLayout>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <cmath>
#include <cstdio>

namespace sabit::ui {

namespace {

QString format_hms(double ra_hours) {
    double h_norm = std::fmod(ra_hours, 24.0);
    if (h_norm < 0.0) h_norm += 24.0;
    int total_sec = static_cast<int>(std::round(h_norm * 3600.0));
    int h = (total_sec / 3600) % 24;
    int m = (total_sec % 3600) / 60;
    int s = total_sec % 60;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02dh %02dm %02ds", h, m, s);
    return QString::fromUtf8(buf);
}

QString format_dms_signed(double deg_val) {
    const bool neg = deg_val < 0.0;
    const double d_abs = std::abs(deg_val);
    const int total_sec = static_cast<int>(std::round(d_abs * 3600.0));
    const int d = total_sec / 3600;
    const int m = (total_sec % 3600) / 60;
    const int s = total_sec % 60;
    char buf[36];
    std::snprintf(buf, sizeof(buf), "%c%02d\xc2\xb0 %02d' %02d\"", neg ? '-' : '+', d, m, s);
    return QString::fromUtf8(buf);
}

} // namespace

MountPanel::MountPanel(QWidget* parent) : QWidget(parent) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(4, 4, 4, 6);
    root->setSpacing(6);

    QFont mono_font("Cascadia Mono", 9);
    mono_font.setStyleHint(QFont::Monospace);

    // 1. Driver selection row
    lbl_driver_ = new QLabel(tr_str("mount_driver_label"), this);
    lbl_driver_->setObjectName("FieldLabel");
    root->addWidget(lbl_driver_);

    auto* sel_row = new QHBoxLayout();
    sel_row->setContentsMargins(0, 0, 0, 0);
    sel_row->setSpacing(4);

    mount_combo_ = new QComboBox(this);
    mount_combo_->setObjectName("MountDriverCombo");
    mount_combo_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    mount_combo_->setMinimumWidth(0);
    mount_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    mount_combo_->setMinimumContentsLength(10);

    btn_rescan_ = new QPushButton(tr_str("mount_rescan"), this);
    btn_rescan_->setFixedHeight(26);
    btn_rescan_->setCursor(Qt::PointingHandCursor);

    btn_setup_ = new QPushButton(tr_str("mount_setup"), this);
    btn_setup_->setFixedHeight(26);
    btn_setup_->setCursor(Qt::PointingHandCursor);

    sel_row->addWidget(mount_combo_, 1);
    sel_row->addWidget(btn_rescan_);
    sel_row->addWidget(btn_setup_);
    root->addLayout(sel_row);

    // 2. Connect button & status pill
    auto* conn_row = new QHBoxLayout();
    conn_row->setContentsMargins(0, 0, 0, 0);
    conn_row->setSpacing(6);

    btn_connect_ = new QPushButton(tr_str("mount_connect"), this);
    btn_connect_->setProperty("class", "primary");
    btn_connect_->setFixedHeight(28);
    btn_connect_->setCursor(Qt::PointingHandCursor);

    status_badge_ = new FluentBadge("DISCONNECTED", BadgeTone::Neutral, true, this);
    status_badge_->set_max_width(145);

    conn_row->addWidget(btn_connect_, 1);
    conn_row->addWidget(status_badge_);
    root->addLayout(conn_row);

    // 3. Live coordinate readback
    auto* tele_grid = new QGridLayout();
    tele_grid->setContentsMargins(0, 2, 0, 2);
    tele_grid->setHorizontalSpacing(8);
    tele_grid->setVerticalSpacing(3);

    lbl_alt_az_ = new QLabel(tr_str("mount_alt_az"), this);
    lbl_alt_az_->setObjectName("FieldLabel");
    val_alt_az_ = new QLabel("--", this);
    val_alt_az_->setObjectName("FieldValue");
    val_alt_az_->setFont(mono_font);
    val_alt_az_->setMinimumWidth(0);

    lbl_ra_dec_ = new QLabel(tr_str("mount_ra_dec"), this);
    lbl_ra_dec_->setObjectName("FieldLabel");
    val_ra_dec_ = new QLabel("--", this);
    val_ra_dec_->setObjectName("FieldValue");
    val_ra_dec_->setFont(mono_font);
    val_ra_dec_->setMinimumWidth(0);

    lbl_bbox_src_ = new QLabel(tr_str("mount_bbox_source"), this);
    lbl_bbox_src_->setObjectName("FieldLabel");
    bbox_src_badge_ = new FluentBadge("Ephem-Sync", BadgeTone::Primary, false, this);

    tele_grid->addWidget(lbl_alt_az_, 0, 0);
    tele_grid->addWidget(val_alt_az_, 1, 0);
    tele_grid->addWidget(lbl_ra_dec_, 2, 0);
    tele_grid->addWidget(val_ra_dec_, 3, 0);

    auto* src_row = new QHBoxLayout();
    src_row->setContentsMargins(0, 2, 0, 0);
    src_row->setSpacing(6);
    src_row->addWidget(lbl_bbox_src_);
    src_row->addStretch();
    src_row->addWidget(bbox_src_badge_);

    root->addLayout(tele_grid);
    root->addLayout(src_row);

    // 4. Slew / Sync / Track / Abort 2x2 action grid
    auto* act_grid = new QGridLayout();
    act_grid->setContentsMargins(0, 2, 0, 0);
    act_grid->setHorizontalSpacing(6);
    act_grid->setVerticalSpacing(5);

    btn_goto_moon_ = new QPushButton(tr_str("mount_goto_moon"), this);
    btn_goto_moon_->setFixedHeight(26);
    btn_goto_moon_->setCursor(Qt::PointingHandCursor);

    btn_sync_moon_ = new QPushButton(tr_str("mount_sync_moon"), this);
    btn_sync_moon_->setFixedHeight(26);
    btn_sync_moon_->setCursor(Qt::PointingHandCursor);

    btn_track_ = new QPushButton(tr_str("mount_track"), this);
    btn_track_->setCheckable(true);
    btn_track_->setFixedHeight(26);
    btn_track_->setCursor(Qt::PointingHandCursor);

    btn_abort_ = new QPushButton(tr_str("mount_abort"), this);
    btn_abort_->setProperty("class", "danger");
    btn_abort_->setFixedHeight(26);
    btn_abort_->setCursor(Qt::PointingHandCursor);

    act_grid->addWidget(btn_goto_moon_, 0, 0);
    act_grid->addWidget(btn_sync_moon_, 0, 1);
    act_grid->addWidget(btn_track_, 1, 0);
    act_grid->addWidget(btn_abort_, 1, 1);
    root->addLayout(act_grid);

    // 5. ST4-only warning banner (hidden until triggered)
    st4_warning_lbl_ = new QLabel(tr_str("mount_st4_warning"), this);
    st4_warning_lbl_->setWordWrap(true);
    st4_warning_lbl_->setStyleSheet(
        "QLabel { color: #F59E0B; background-color: rgba(245, 158, 11, 0.12); "
        "border: 1px solid rgba(245, 158, 11, 0.45); border-radius: 4px; padding: 6px; font-size: 11px; }");
    st4_warning_lbl_->setVisible(false);
    root->addWidget(st4_warning_lbl_);

    // Wire interactions
    connect(mount_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        sync_button_states();
    });
    connect(btn_rescan_, &QPushButton::clicked, this, &MountPanel::rescan_requested);
    connect(btn_setup_, &QPushButton::clicked, this, [this]() {
        auto sel = selected_mount();
        if (sel.has_value() && sel->driver == "ascom") {
            emit setup_requested(QString::fromStdString(sel->id));
        }
    });
    connect(btn_connect_, &QPushButton::clicked, this, [this]() {
        if (is_connected_) {
            emit disconnect_requested();
        } else {
            auto sel = selected_mount();
            if (sel.has_value()) {
                emit connect_requested(*sel);
            }
        }
    });
    connect(btn_goto_moon_, &QPushButton::clicked, this, &MountPanel::goto_moon_requested);
    connect(btn_sync_moon_, &QPushButton::clicked, this, &MountPanel::sync_moon_requested);
    connect(btn_track_, &QPushButton::clicked, this, [this](bool checked) {
        emit tracking_toggled(checked);
    });
    connect(btn_abort_, &QPushButton::clicked, this, &MountPanel::abort_requested);

    sync_button_states();
}

void MountPanel::set_available_mounts(const std::vector<mount::MountId>& mounts, const std::string& select_id) {
    QString prev_id = select_id.empty()
        ? (mount_combo_->currentData().toString())
        : QString::fromStdString(select_id);

    mounts_ = mounts;
    mount_combo_->blockSignals(true);
    mount_combo_->clear();
    int restore_idx = 0;
    for (int i = 0; i < static_cast<int>(mounts_.size()); ++i) {
        const auto& m = mounts_[static_cast<size_t>(i)];
        mount_combo_->addItem(QString::fromStdString(m.name), QString::fromStdString(m.id));
        mount_combo_->setItemData(i, QString::fromStdString(m.driver + ":" + m.id), Qt::ToolTipRole);
        if (!prev_id.isEmpty() && QString::fromStdString(m.id) == prev_id) {
            restore_idx = i;
        }
    }
    if (mount_combo_->count() > 0) {
        mount_combo_->setCurrentIndex(restore_idx);
    }
    mount_combo_->blockSignals(false);
    sync_button_states();
}

void MountPanel::set_connecting(bool connecting) {
    is_connecting_ = connecting;
    if (connecting) {
        status_badge_->set_text("CONNECTING...");
        status_badge_->set_tone(BadgeTone::Warning);
    }
    sync_button_states();
}

std::optional<mount::MountId> MountPanel::selected_mount() const {
    const int idx = mount_combo_ ? mount_combo_->currentIndex() : -1;
    if (idx < 0 || idx >= static_cast<int>(mounts_.size())) {
        return std::nullopt;
    }
    return mounts_[static_cast<size_t>(idx)];
}

void MountPanel::update_telemetry(
    const mount::MountTelemetry& tel,
    const mount::MountCapabilities& caps,
    const std::string& active_coord_source) {

    is_connected_ = tel.connected;
    is_st4_only_ = tel.is_st4_or_guider_only;
    last_caps_ = caps;

    if (!is_connecting_) {
        if (!tel.connected) {
            status_badge_->set_text("DISCONNECTED");
            status_badge_->set_tone(BadgeTone::Neutral);
        } else if (tel.is_st4_or_guider_only) {
            status_badge_->set_text("ST4-ONLY");
            status_badge_->set_tone(BadgeTone::Warning);
        } else if (tel.at_park) {
            status_badge_->set_text("PARKED");
            status_badge_->set_tone(BadgeTone::Neutral);
        } else if (tel.slewing) {
            status_badge_->set_text("SLEWING");
            status_badge_->set_tone(BadgeTone::Warning);
        } else if (tel.tracking) {
            status_badge_->set_text("TRACKING");
            status_badge_->set_tone(BadgeTone::Success);
        } else {
            status_badge_->set_text("CONNECTED");
            status_badge_->set_tone(BadgeTone::Primary);
        }
    }

    if (tel.connected && tel.valid_coords && !tel.is_st4_or_guider_only) {
        char aa_buf[96];
        std::snprintf(aa_buf, sizeof(aa_buf), "Alt %+.3f\xc2\xb0 | Az %.3f\xc2\xb0",
                      tel.altitude_deg, tel.azimuth_deg);
        val_alt_az_->setText(QString::fromUtf8(aa_buf));
        val_ra_dec_->setText(QString("RA %1 | Dec %2")
            .arg(format_hms(tel.ra_hours), format_dms_signed(tel.dec_deg)));
    } else if (tel.connected && tel.is_st4_or_guider_only) {
        val_alt_az_->setText("N/A (ST4 Guide Port)");
        val_ra_dec_->setText("N/A");
    } else {
        val_alt_az_->setText("--");
        val_ra_dec_->setText("--");
    }

    // Update BBox telemetry mode badge
    const QString src_q = QString::fromStdString(active_coord_source.empty() ? "Ephem-Sync" : active_coord_source);
    bbox_src_badge_->set_text(src_q);
    if (active_coord_source == "Measured-PlateSolve") {
        bbox_src_badge_->set_tone(BadgeTone::Secondary);
    } else if (active_coord_source == "Measured-Mount") {
        bbox_src_badge_->set_tone(BadgeTone::Success);
    } else {
        bbox_src_badge_->set_tone(BadgeTone::Primary);
    }

    st4_warning_lbl_->setVisible(tel.connected && tel.is_st4_or_guider_only);

    if (btn_track_) {
        btn_track_->blockSignals(true);
        btn_track_->setChecked(tel.connected && tel.tracking);
        btn_track_->blockSignals(false);
    }

    sync_button_states();
}

void MountPanel::sync_button_states() {
    auto sel = selected_mount();
    const bool has_selection = sel.has_value();
    const bool is_ascom = has_selection && (sel->driver == "ascom");

    if (mount_combo_) mount_combo_->setEnabled(!is_connected_ && !is_connecting_);
    if (btn_rescan_) btn_rescan_->setEnabled(!is_connected_ && !is_connecting_);
    if (btn_setup_) btn_setup_->setEnabled(!is_connected_ && !is_connecting_ && is_ascom);
    if (btn_connect_) {
        btn_connect_->setEnabled(!is_connecting_ && (is_connected_ || has_selection));
        btn_connect_->setText(is_connected_ ? tr_str("mount_disconnect") : tr_str("mount_connect"));
    }

    const bool can_goto = is_connected_ && !is_st4_only_ &&
        (last_caps_.can_slew || last_caps_.can_slew_async || last_caps_.can_slew_alt_az || last_caps_.can_slew_alt_az_async);
    const bool can_sync = is_connected_ && !is_st4_only_ && (last_caps_.can_sync || last_caps_.can_sync_alt_az);
    const bool can_track = is_connected_ && !is_st4_only_ && last_caps_.can_set_tracking;

    if (btn_goto_moon_) btn_goto_moon_->setEnabled(can_goto);
    if (btn_sync_moon_) btn_sync_moon_->setEnabled(can_sync);
    if (btn_track_) btn_track_->setEnabled(can_track);
    if (btn_abort_) btn_abort_->setEnabled(is_connected_ && !is_st4_only_);
}

void MountPanel::retranslate_ui() {
    if (lbl_driver_) lbl_driver_->setText(tr_str("mount_driver_label"));
    if (btn_rescan_) btn_rescan_->setText(tr_str("mount_rescan"));
    if (btn_setup_) btn_setup_->setText(tr_str("mount_setup"));
    if (btn_connect_) btn_connect_->setText(is_connected_ ? tr_str("mount_disconnect") : tr_str("mount_connect"));
    if (lbl_alt_az_) lbl_alt_az_->setText(tr_str("mount_alt_az"));
    if (lbl_ra_dec_) lbl_ra_dec_->setText(tr_str("mount_ra_dec"));
    if (lbl_bbox_src_) lbl_bbox_src_->setText(tr_str("mount_bbox_source"));
    if (btn_goto_moon_) btn_goto_moon_->setText(tr_str("mount_goto_moon"));
    if (btn_sync_moon_) btn_sync_moon_->setText(tr_str("mount_sync_moon"));
    if (btn_track_) btn_track_->setText(tr_str("mount_track"));
    if (btn_abort_) btn_abort_->setText(tr_str("mount_abort"));
    if (st4_warning_lbl_) st4_warning_lbl_->setText(tr_str("mount_st4_warning"));
}

} // namespace sabit::ui
