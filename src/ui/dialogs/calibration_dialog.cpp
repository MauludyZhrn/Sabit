#include "src/ui/dialogs/calibration_dialog.h"
#include "src/ui/widgets/themed_icon.h"
#include "src/ui/theme/theme_manager.h"
#include "src/ui/i18n/translator.h"
#include <QApplication>
#include <QFileDialog>
#include <QMessageBox>
#include <QTabWidget>
#include <chrono>
#include <thread>

namespace sabit::ui {

CalibrationDialog::CalibrationDialog(app::AppController& controller, QWidget* parent)
    : QDialog(parent), controller_(controller) {
    bool is_id = (Translator::instance().language() == Language::Indonesian);
    setWindowTitle(is_id ? "Wizard Kalibrasi Citra" : "Image Calibration Wizard");
    setMinimumSize(580, 440);

    auto main_layout = new QVBoxLayout(this);
    main_layout->setContentsMargins(18, 16, 18, 16);
    main_layout->setSpacing(12);

    auto* header_title = new QLabel(is_id ? "Wizard Kalibrasi Sensor 16-bit (Dark & Flat)" : "16-Bit Sensor Calibration Wizard (Dark & Flat)", this);
    QFont hf = header_title->font();
    hf.setPointSize(11);
    hf.setWeight(QFont::Bold);
    header_title->setFont(hf);

    auto* header_sub = new QLabel(is_id ? "Eliminasi derau termal (Dark) dan ratakan vignetting optik (Flat) secara presisi."
                                        : "Eliminate thermal noise (Dark) and flatten optical vignetting (Flat) with precision.", this);
    header_sub->setObjectName("FieldLabel");

    main_layout->addWidget(header_title);
    main_layout->addWidget(header_sub);

    auto tabs = new QTabWidget(this);

    // ================= TAB 1: MASTER DARK =================
    auto dark_widget = new QWidget(this);
    auto dark_layout = new QVBoxLayout(dark_widget);
    dark_layout->setContentsMargins(14, 14, 14, 14);
    dark_layout->setSpacing(10);

    auto dark_desc = new QLabel(
        is_id ? "<b>Pengurangan Dark Frame:</b> Menghilangkan thermal noise dan hot pixels sensor.<br/>"
                "<i>Instruksi:</i> Tutup rapat lensa/teleskop atau pasang penutup sensor, lalu ambil frame dengan exposure dan gain yang sama persis dengan sesi observasi."
              : "<b>Dark Frame Subtraction:</b> Removes sensor thermal noise and hot pixels.<br/>"
                "<i>Instructions:</i> Cap lens/telescope securely, then capture frames with identical exposure and gain to your observation session.",
        dark_widget);
    dark_desc->setWordWrap(true);
    dark_desc->setObjectName("FieldLabel");
    dark_layout->addWidget(dark_desc);

    dark_status_lbl_ = new QLabel(is_id ? "Status Master Dark: Belum Ada" : "Master Dark Status: None", dark_widget);
    dark_layout->addWidget(dark_status_lbl_);

    dark_progress_ = new QProgressBar(dark_widget);
    dark_progress_->setRange(0, 30);
    dark_progress_->setValue(0);
    dark_progress_->setTextVisible(true);
    dark_progress_->setFormat(is_id ? "%v / %m Frame" : "%v / %m Frames");
    dark_layout->addWidget(dark_progress_);

    auto dark_btn_layout = new QHBoxLayout();
    capture_dark_btn_ = new QPushButton(is_id ? "Ambil Master Dark (30 Frame)" : "Capture Master Dark (30 Frames)", dark_widget);
    capture_dark_btn_->setProperty("class", "primary");
    load_dark_btn_ = new QPushButton(is_id ? "Muat Berkas Dark FITS..." : "Load Dark FITS File...", dark_widget);
    clear_dark_btn_ = new QPushButton(is_id ? "Hapus Dark" : "Clear Dark", dark_widget);

    dark_btn_layout->addWidget(capture_dark_btn_);
    dark_btn_layout->addWidget(load_dark_btn_);
    dark_btn_layout->addWidget(clear_dark_btn_);
    dark_layout->addLayout(dark_btn_layout);
    dark_layout->addStretch();

    tabs->addTab(dark_widget, "1. Master Dark");

    // ================= TAB 2: MASTER FLAT =================
    auto flat_widget = new QWidget(this);
    auto flat_layout = new QVBoxLayout(flat_widget);
    flat_layout->setSpacing(10);

    auto flat_desc = new QLabel(
        is_id ? "<b>Koreksi Flat Field:</b> Meratakan vignetting (tepi gelap) dan debu pada sensor optik.<br/>"
                "<i>Instruksi:</i> Arahkan teleskop ke panel iluminasi putih seragam (flat field panel) atau langit senja tanpa bintang sebelum pengamatan."
              : "<b>Flat Field Correction:</b> Flattens vignetting (dark corners) and dust motes on the sensor.<br/>"
                "<i>Instructions:</i> Point telescope at a uniform white illumination panel or featureless twilight sky before observation.",
        flat_widget);
    flat_desc->setWordWrap(true);
    flat_layout->addWidget(flat_desc);

    flat_status_lbl_ = new QLabel(is_id ? "Status Master Flat: Belum Ada" : "Master Flat Status: None", flat_widget);
    flat_layout->addWidget(flat_status_lbl_);

    flat_progress_ = new QProgressBar(flat_widget);
    flat_progress_->setRange(0, 30);
    flat_progress_->setValue(0);
    flat_progress_->setTextVisible(true);
    flat_progress_->setFormat(is_id ? "%v / %m Frame" : "%v / %m Frames");
    flat_layout->addWidget(flat_progress_);

    auto flat_btn_layout = new QHBoxLayout();
    capture_flat_btn_ = new QPushButton(is_id ? "Ambil Master Flat (30 Frame)" : "Capture Master Flat (30 Frames)", flat_widget);
    capture_flat_btn_->setProperty("class", "primary");
    load_flat_btn_ = new QPushButton(is_id ? "Muat Berkas Flat FITS..." : "Load Flat FITS File...", flat_widget);
    clear_flat_btn_ = new QPushButton(is_id ? "Hapus Flat" : "Clear Flat", flat_widget);

    flat_btn_layout->addWidget(capture_flat_btn_);
    flat_btn_layout->addWidget(load_flat_btn_);
    flat_btn_layout->addWidget(clear_flat_btn_);
    flat_layout->addLayout(flat_btn_layout);
    flat_layout->addStretch();

    tabs->addTab(flat_widget, "2. Master Flat");
    main_layout->addWidget(tabs);

    // Bottom close button
    auto close_btn = new QPushButton(tr_str("close"), this);
    connect(close_btn, &QPushButton::clicked, this, &QDialog::accept);
    main_layout->addWidget(close_btn, 0, Qt::AlignRight);

    // Signals
    connect(capture_dark_btn_, &QPushButton::clicked, this, &CalibrationDialog::on_capture_dark);
    connect(load_dark_btn_, &QPushButton::clicked, this, &CalibrationDialog::on_load_dark);
    connect(clear_dark_btn_, &QPushButton::clicked, this, &CalibrationDialog::on_clear_dark);

    connect(capture_flat_btn_, &QPushButton::clicked, this, &CalibrationDialog::on_capture_flat);
    connect(load_flat_btn_, &QPushButton::clicked, this, &CalibrationDialog::on_load_flat);
    connect(clear_flat_btn_, &QPushButton::clicked, this, &CalibrationDialog::on_clear_flat);

    update_status_labels();
}

void CalibrationDialog::update_status_labels() {
    bool is_id = (Translator::instance().language() == Language::Indonesian);

    if (controller_.has_master_dark()) {
        dark_status_lbl_->setText(is_id ? "Status Master Dark: Aktif (tersedia dan siap diterapkan)" : "Master Dark Status: Active (ready to apply)");
        dark_status_lbl_->setProperty("state", "ok");
    } else {
        dark_status_lbl_->setText(is_id ? "Status Master Dark: Belum Ada" : "Master Dark Status: None");
        dark_status_lbl_->setProperty("state", "warn");
    }
    repolish(dark_status_lbl_);

    if (controller_.has_master_flat()) {
        flat_status_lbl_->setText(is_id ? "Status Master Flat: Aktif (tersedia dan siap diterapkan)" : "Master Flat Status: Active (ready to apply)");
        flat_status_lbl_->setProperty("state", "ok");
    } else {
        flat_status_lbl_->setText(is_id ? "Status Master Flat: Belum Ada" : "Master Flat Status: None");
        flat_status_lbl_->setProperty("state", "warn");
    }
    repolish(flat_status_lbl_);
}

void CalibrationDialog::on_capture_dark() {
    const bool is_id = (Translator::instance().language() == Language::Indonesian);
    if (!controller_.camera_status().is_connected) {
        QMessageBox::warning(this,
            is_id ? "Kamera Tidak Terhubung" : "Camera Not Connected",
            is_id ? "Hubungkan kamera terlebih dahulu sebelum mengambil Master Dark."
                  : "Connect a camera first before capturing a Master Dark.");
        return;
    }

    dark_progress_->setValue(0);
    capture_dark_btn_->setEnabled(false);

    std::vector<core::Frame> frames;
    frames.reserve(30);
    uint64_t last_seq = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);

    while (frames.size() < 30 && std::chrono::steady_clock::now() < deadline) {
        auto f_opt = controller_.latest_raw_frame();
        if (f_opt.has_value() && f_opt->is_valid() && f_opt->seq != last_seq) {
            if (!frames.empty() &&
                (f_opt->width != frames.front().width ||
                 f_opt->height != frames.front().height ||
                 f_opt->channels != frames.front().channels)) {
                break;
            }
            last_seq = f_opt->seq;
            frames.push_back(*f_opt);
            dark_progress_->setValue(static_cast<int>(frames.size()));
        }
        qApp->processEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }

    capture_dark_btn_->setEnabled(true);

    if (frames.empty()) {
        QMessageBox::warning(this,
            is_id ? "Gagal Mengambil Dark Frame" : "Dark Capture Failed",
            is_id ? "Tidak ada frame valid yang diterima dari kamera."
                  : "No valid frames were received from the camera.");
        return;
    }

    auto dark_res = imaging::CalibrationProcessor::create_master_dark(frames);
    if (!dark_res.is_ok()) {
        QMessageBox::warning(this,
            is_id ? "Gagal Membuat Master Dark" : "Master Dark Failed",
            QString::fromStdString(dark_res.error().message));
        return;
    }

    controller_.set_master_dark(std::move(dark_res.value()));
    controller_.enable_dark_subtraction(true);
    update_status_labels();
    QMessageBox::information(this,
        is_id ? "Master Dark Berhasil Dibuat" : "Master Dark Created",
        QString(is_id ? "%1 frame Dark asli sensor berhasil diakumulasi menjadi Master Dark.\nPengurangan dark frame sekarang aktif."
                      : "%1 real sensor Dark frames accumulated into Master Dark.\nDark subtraction is now active.")
            .arg(frames.size()));
}

void CalibrationDialog::on_load_dark() {
    const bool is_id = (Translator::instance().language() == Language::Indonesian);
    QString path = QFileDialog::getOpenFileName(this,
        is_id ? "Pilih Berkas Master Dark" : "Select Master Dark File",
        "", "FITS / TIFF Files (*.fits *.fit *.tiff *.tif)");
    if (!path.isEmpty()) {
        if (!controller_.load_dark_file(path.toStdString())) {
            QMessageBox::warning(this,
                is_id ? "Gagal Memuat Master Dark" : "Failed to Load Master Dark",
                is_id ? "Berkas tidak valid atau tidak dapat dibaca. Pastikan berkas berupa citra 16-bit FITS atau TIFF yang valid."
                      : "The selected file is invalid or unreadable. Please select a valid 16-bit FITS or TIFF file.");
            return;
        }
        update_status_labels();
        QMessageBox::information(this,
            is_id ? "Master Dark Dimuat" : "Master Dark Loaded",
            is_id ? "Berkas Master Dark berhasil dimuat dan diaktifkan."
                  : "Master Dark file loaded and enabled.");
    }
}

void CalibrationDialog::on_clear_dark() {
    controller_.clear_master_dark();
    controller_.enable_dark_subtraction(false);
    dark_progress_->setValue(0);
    update_status_labels();
}

void CalibrationDialog::on_capture_flat() {
    const bool is_id = (Translator::instance().language() == Language::Indonesian);
    if (!controller_.camera_status().is_connected) {
        QMessageBox::warning(this,
            is_id ? "Kamera Tidak Terhubung" : "Camera Not Connected",
            is_id ? "Hubungkan kamera terlebih dahulu sebelum mengambil Master Flat."
                  : "Connect a camera first before capturing a Master Flat.");
        return;
    }

    flat_progress_->setValue(0);
    capture_flat_btn_->setEnabled(false);

    std::vector<core::Frame> frames;
    frames.reserve(30);
    uint64_t last_seq = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);

    while (frames.size() < 30 && std::chrono::steady_clock::now() < deadline) {
        auto f_opt = controller_.latest_raw_frame();
        if (f_opt.has_value() && f_opt->is_valid() && f_opt->seq != last_seq) {
            if (!frames.empty() &&
                (f_opt->width != frames.front().width ||
                 f_opt->height != frames.front().height ||
                 f_opt->channels != frames.front().channels)) {
                break;
            }
            last_seq = f_opt->seq;
            frames.push_back(*f_opt);
            flat_progress_->setValue(static_cast<int>(frames.size()));
        }
        qApp->processEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }

    capture_flat_btn_->setEnabled(true);

    if (frames.empty()) {
        QMessageBox::warning(this,
            is_id ? "Gagal Mengambil Flat Frame" : "Flat Capture Failed",
            is_id ? "Tidak ada frame valid yang diterima dari kamera."
                  : "No valid frames were received from the camera.");
        return;
    }

    auto flat_res = imaging::CalibrationProcessor::create_master_flat(frames, nullptr);
    if (!flat_res.is_ok()) {
        QMessageBox::warning(this,
            is_id ? "Gagal Membuat Master Flat" : "Master Flat Failed",
            QString::fromStdString(flat_res.error().message));
        return;
    }

    controller_.set_master_flat(std::move(flat_res.value()));
    controller_.enable_flat_correction(true);
    update_status_labels();
    QMessageBox::information(this,
        is_id ? "Master Flat Berhasil Dibuat" : "Master Flat Created",
        QString(is_id ? "%1 frame Flat asli sensor berhasil dihitung menjadi Master Flat.\nKoreksi vignetting flat field sekarang aktif."
                      : "%1 real sensor Flat frames accumulated into Master Flat.\nFlat field vignetting correction is now active.")
            .arg(frames.size()));
}

void CalibrationDialog::on_load_flat() {
    const bool is_id = (Translator::instance().language() == Language::Indonesian);
    QString path = QFileDialog::getOpenFileName(this,
        is_id ? "Pilih Berkas Master Flat" : "Select Master Flat File",
        "", "FITS / TIFF Files (*.fits *.fit *.tiff *.tif)");
    if (!path.isEmpty()) {
        if (!controller_.load_flat_file(path.toStdString())) {
            QMessageBox::warning(this,
                is_id ? "Gagal Memuat Master Flat" : "Failed to Load Master Flat",
                is_id ? "Berkas tidak valid atau tidak dapat dibaca. Pastikan berkas berupa citra 16-bit FITS atau TIFF yang valid."
                      : "The selected file is invalid or unreadable. Please select a valid 16-bit FITS or TIFF file.");
            return;
        }
        update_status_labels();
        QMessageBox::information(this,
            is_id ? "Master Flat Dimuat" : "Master Flat Loaded",
            is_id ? "Berkas Master Flat berhasil dimuat dan diaktifkan."
                  : "Master Flat file loaded and enabled.");
    }
}

void CalibrationDialog::on_clear_flat() {
    controller_.clear_master_flat();
    controller_.enable_flat_correction(false);
    flat_progress_->setValue(0);
    update_status_labels();
}

} // namespace sabit::ui
