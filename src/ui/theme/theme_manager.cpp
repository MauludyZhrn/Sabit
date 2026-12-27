#include "src/ui/theme/theme_manager.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPalette>
#include <QStandardPaths>
#include <QStyleFactory>

namespace sabit::ui {

ThemeManager& ThemeManager::instance() {
    static ThemeManager mgr;
    return mgr;
}

ThemeManager::ThemeManager() {
    set_fallback_tokens();
    load_tokens();
    current_colors_ = themes_[current_theme_];
}

void ThemeManager::set_fallback_tokens() {
    // 1. Dark Mode (Monochrome Graphite — Visux Minimalist Dark)
    themes_[ThemeType::Dark] = ThemeColors{
        .bg = "#0E0E0E",
        .surface = "#181818",
        .surface2 = "#242424",
        .hover = "#2F2F2F",
        .border = "#2E2E2E",
        .border_subtle = "#222222",
        .border_control = "#787878",
        .text = "#F5F5F5",
        .muted = "#9E9E9E",
        .accent = "#F5F5F5",
        .accent_secondary = "#D4D4D4",
        .on_accent = "#111111",
        .focus = "#F5F5F5",
        .danger = "#F87171",
        .danger_bg = "#3A1616",
        .on_danger = "#140606",
        .success = "#4ADE80",
        .warn = "#FBBF24",
        .info = "#60A5FA",
        .video_bg = "#050505",
        .overlay = "#F5F5F5",
        .console_fg = "#E5E5E5"
    };

    // 2. Night Vision Red (Zero blue/green light emission - FR-28 / NFR-12)
    themes_[ThemeType::NightRed] = ThemeColors{
        .bg = "#050000",
        .surface = "#100101",
        .surface2 = "#170202",
        .hover = "#220303",
        .border = "#3A0606",
        .border_subtle = "#240404",
        .border_control = "#BF1515",
        .text = "#FF2A2A",
        .muted = "#EA1F1F",
        .accent = "#FF2A2A",
        .accent_secondary = "#EA1F1F",
        .on_accent = "#050000",
        .focus = "#FF2A2A",
        .danger = "#FF2A2A",
        .danger_bg = "#220303",
        .on_danger = "#050000",
        .success = "#FF2A2A",
        .warn = "#FF2A2A",
        .info = "#FF2A2A",
        .video_bg = "#020000",
        .overlay = "#FF2A2A",
        .console_fg = "#FF2A2A"
    };

    // 3. Light Mode (Monochrome Crisp Light — Visux Minimalist Light)
    themes_[ThemeType::Light] = ThemeColors{
        .bg = "#F2F2F2",
        .surface = "#FFFFFF",
        .surface2 = "#EBEBEB",
        .hover = "#E2E2E2",
        .border = "#E0E0E0",
        .border_subtle = "#EAEAEA",
        .border_control = "#737373",
        .text = "#111111",
        .muted = "#666666",
        .accent = "#111111",
        .accent_secondary = "#333333",
        .on_accent = "#FFFFFF",
        .focus = "#111111",
        .danger = "#C62828",
        .danger_bg = "#FDECEC",
        .on_danger = "#FFFFFF",
        .success = "#186A2B",
        .warn = "#9A5B00",
        .info = "#1A5FB4",
        .video_bg = "#0A0A0A",
        .overlay = "#F5F5F5",
        .console_fg = "#262626"
    };
}

void ThemeManager::load_tokens(const std::string& json_path) {
    QString app_dir = QCoreApplication::applicationDirPath();
    QStringList candidate_paths = {
        QString::fromStdString(json_path),
        app_dir + "/" + QString::fromStdString(json_path),
        app_dir + "/tokens.json"
    };

    QFile file;
    bool opened = false;
    for (const auto& path : candidate_paths) {
        file.setFileName(path);
        if (file.open(QIODevice::ReadOnly)) {
            opened = true;
            break;
        }
    }
    if (!opened) return;

    QByteArray raw = file.readAll();
    QJsonDocument doc = QJsonDocument::fromJson(raw);
    if (!doc.isObject()) return;

    QJsonObject root = doc.object();
    QJsonObject themes_obj = root["themes"].toObject();

    auto parse_theme = [&](const QString& key, ThemeType type) {
        if (!themes_obj.contains(key)) return;
        QJsonObject theme_entry = themes_obj[key].toObject();
        QJsonObject c = theme_entry.contains("tokens")
            ? theme_entry["tokens"].toObject()
            : theme_entry["colors"].toObject();
        auto& dst = themes_[type];
        auto get_str = [&](const char* k, const QString& def) {
            return c.contains(k) ? c[k].toString(def) : def;
        };
        dst.bg = get_str("bg", dst.bg);
        dst.surface = get_str("surface", dst.surface);
        dst.surface2 = get_str("surface2", dst.surface2);
        dst.hover = get_str("hover", dst.hover);
        dst.border = get_str("border", dst.border);
        dst.border_subtle = get_str("border_subtle", dst.border_subtle);
        dst.border_control = get_str("border_control", dst.border_control);
        dst.text = get_str("text", dst.text);
        dst.muted = get_str("muted", dst.muted);
        dst.accent = get_str("accent", dst.accent);
        dst.accent_secondary = get_str("accent_secondary", dst.accent_secondary);
        dst.on_accent = get_str("on_accent", dst.on_accent);
        dst.focus = get_str("focus", dst.focus);
        dst.danger = get_str("danger", dst.danger);
        dst.danger_bg = get_str("danger_bg", dst.danger_bg);
        dst.on_danger = get_str("on_danger", dst.on_danger);
        dst.success = get_str("success", dst.success);
        dst.warn = get_str("warn", dst.warn);
        dst.info = get_str("info", dst.info);
        dst.video_bg = get_str("video_bg", dst.video_bg);
        dst.overlay = get_str("overlay", dst.overlay);
        dst.console_fg = get_str("console_fg", dst.console_fg);
    };

    parse_theme("dark", ThemeType::Dark);
    parse_theme("night_red", ThemeType::NightRed);
    parse_theme("light", ThemeType::Light);
}

oclero::qlementine::Theme ThemeManager::to_qlementine_theme(ThemeType type) const {
    auto it = themes_.find(type);
    const ThemeColors& c = (it != themes_.end()) ? it->second : themes_.at(ThemeType::Dark);

    oclero::qlementine::Theme qt;
    qt.meta.name = (type == ThemeType::NightRed) ? "Night Vision Red"
                 : (type == ThemeType::Light)    ? "Light Sabit"
                                                 : "Dark Sabit";
    qt.backgroundColorMain1 = QColor(c.bg);
    qt.backgroundColorMain2 = QColor(c.surface);
    qt.backgroundColorMain3 = QColor(c.surface2);
    qt.backgroundColorMain4 = QColor(c.hover);
    qt.backgroundColorWorkspace = QColor(c.video_bg);
    qt.neutralColor = QColor(c.surface2);
    qt.neutralColorHovered = QColor(c.hover);
    qt.neutralColorPressed = QColor(c.border);
    qt.primaryColor = QColor(c.accent);
    qt.primaryColorHovered = QColor(c.accent_secondary);
    qt.primaryColorPressed = QColor(c.accent_secondary);
    qt.primaryColorForeground = QColor(c.on_accent);
    qt.secondaryColor = QColor(c.accent_secondary);
    qt.primaryTextColor = QColor(c.text);
    qt.secondaryTextColor = QColor(c.muted);
    qt.borderColor = QColor(c.border_control);
    qt.borderColorFocused = QColor(c.focus);
    qt.focusColor = QColor(c.focus);
    qt.statusColorSuccess = QColor(c.success);
    qt.statusColorWarning = QColor(c.warn);
    qt.statusColorError = QColor(c.danger);
    qt.borderRadius = 8.0;
    return qt;
}

QString ThemeManager::generate_stylesheet(ThemeType type) const {
    auto it = themes_.find(type);
    if (it == themes_.end()) return "";

    const ThemeColors& c = it->second;

    QString qss = QString::fromUtf8(R"(
        * {
            font-family: 'Plus Jakarta Sans', 'Segoe UI Variable', 'Segoe UI', sans-serif;
            font-size: 12px;
        }
        QMainWindow, QDialog, QMessageBox {
            background-color: @BG@;
            color: @TEXT@;
        }
        QToolTip {
            background-color: @SURFACE@;
            color: @TEXT@;
            border: 1px solid @BORDER@;
            border-radius: 6px;
            padding: 5px 8px;
        }
        QWidget {
            color: @TEXT@;
            selection-background-color: @ACCENT@;
            selection-color: @ON_ACCENT@;
            outline: none;
        }
        QLabel {
            background: transparent;
        }
        QLabel#DialogTitle {
            color: @TEXT@;
            font-size: 16px;
            font-weight: 600;
        }

        /* ---------- Fluent Menu Bar ---------- */
        QMenuBar {
            background-color: @BG@;
            color: @TEXT@;
            border-bottom: 1px solid @BORDER@;
            padding: 3px 6px;
        }
        QMenuBar::item {
            background: transparent;
            padding: 5px 10px;
            border-radius: 5px;
        }
        QMenuBar::item:selected, QMenuBar::item:pressed {
            background-color: @SURFACE2@;
            color: @ACCENT@;
        }
        QMenu {
            background-color: @SURFACE@;
            color: @TEXT@;
            border: 1px solid @BORDER@;
            border-radius: 6px;
            padding: 5px;
        }
        QMenu::item {
            padding: 6px 26px 6px 12px;
            border-radius: 5px;
        }
        QMenu::item:selected {
            background-color: @SURFACE2@;
            color: @ACCENT@;
        }
        QMenu::item:disabled {
            color: @MUTED@;
        }
        QMenu::separator {
            height: 1px;
            background: @BORDER@;
            margin: 4px 8px;
        }

        /* ---------- Fluent Command Toolbar (SharpCap-style Flat & Compact) ---------- */
        QToolBar {
            background-color: @SURFACE@;
            border: none;
            border-bottom: 1px solid @BORDER@;
            spacing: 2px;
            padding: 1px 4px;
        }
        QToolBar::separator {
            background: @BORDER@;
            width: 1px;
            margin: 3px 4px;
        }
        QToolButton {
            background-color: transparent;
            color: @TEXT@;
            border: 1px solid transparent;
            border-radius: 4px;
            padding: 2px 7px;
            font-size: 11px;
            font-weight: 500;
        }
        QToolButton:hover {
            background-color: @HOVER@;
            border: 1px solid @BORDER_SUBTLE@;
            color: @TEXT@;
        }
        QToolButton:pressed {
            background-color: @BORDER_SUBTLE@;
        }
        QToolButton:checked {
            background-color: @ACCENT_ALPHA_16@;
            border: 1px solid @ACCENT@;
            color: @ACCENT@;
            font-weight: 600;
        }
        QToolButton:disabled {
            color: @MUTED@;
            background-color: transparent;
            border-color: transparent;
        }
        QToolButton#RecordButton {
            background-color: transparent;
            color: @DANGER@;
            border: 1px solid transparent;
            font-weight: 600;
        }
        QToolButton#RecordButton:hover {
            background-color: @DANGER_BG@;
            border: 1px solid @DANGER@;
            color: @DANGER@;
        }
        QToolButton#RecordButton:checked {
            background-color: @DANGER@;
            color: @ON_DANGER@;
            border: 1px solid @DANGER@;
            font-weight: 700;
        }
        QLabel#ToolbarLabel {
            color: @MUTED@;
            font-size: 11px;
            font-weight: 500;
            padding: 0 1px;
        }
        QFrame#ToolbarDivider {
            background-color: @BORDER@;
            max-width: 1px;
            min-width: 1px;
            margin: 3px 4px;
        }

        /* ---------- AI 3-state Flat Toggle ---------- */
        #AiToggle[aiState="off"] {
            color: @MUTED@;
            border: 1px solid @BORDER_CONTROL@;
            background-color: transparent;
            font-weight: 500;
            border-radius: 6px;
        }
        #AiToggle[aiState="off"]:hover {
            color: @TEXT@;
            border: 1px solid @FOCUS@;
            background-color: @HOVER@;
        }
        #AiToggle[aiState="loading"] {
            color: @WARN@;
            border: 1px solid @WARN@;
            background-color: @WARN_ALPHA_12@;
            font-weight: 600;
            border-radius: 6px;
        }
        #AiToggle[aiState="on"] {
            background-color: @ACCENT_ALPHA_16@;
            color: @ACCENT@;
            border: 1px solid @ACCENT@;
            font-weight: 600;
            border-radius: 6px;
        }
        #AiToggle[aiState="on"]:hover {
            background-color: @ACCENT_ALPHA_26@;
        }

        /* ---------- Right Sidebar & Fluent Cards ---------- */
        QWidget#RightPanel, QWidget#RightContainer {
            background-color: @BG@;
        }
        QLabel#PanelTitle {
            font-weight: 700;
            font-size: 13px;
            letter-spacing: 0.5px;
            color: @TEXT@;
        }
        QPushButton#ResetButton {
            background-color: transparent;
            color: @MUTED@;
            border: 1px solid transparent;
            border-radius: 6px;
            padding: 3px 10px;
            font-size: 11px;
            min-height: 20px;
        }
        QPushButton#ResetButton:hover {
            color: @TEXT@;
            background-color: @HOVER@;
            border-color: @BORDER@;
        }
        QFrame#SectionCard, QFrame#FluentCard {
            background-color: @SURFACE@;
            border: 1px solid @BORDER@;
            border-radius: 6px;
        }
        QLabel#CardHeaderTitle {
            color: @TEXT@;
            font-size: 12px;
            font-weight: 600;
        }
        QPushButton#SectionHeader {
            background-color: @SURFACE@;
            color: @TEXT@;
            border: none;
            border-bottom: 1px solid @BORDER@;
            border-top-left-radius: 6px;
            border-top-right-radius: 6px;
            border-bottom-left-radius: 0px;
            border-bottom-right-radius: 0px;
            text-align: left;
            padding: 4px 8px;
            min-height: 18px;
            font-size: 13px;
            font-weight: 600;
        }
        QPushButton#SectionHeader[collapsed="true"] {
            border-bottom: none;
            border-radius: 6px;
        }
        QPushButton#SectionHeader:hover {
            background-color: @HOVER@;
        }
        QPushButton#SectionHeader:focus {
            border: 2px solid @FOCUS@;
        }
        QWidget#SectionBody {
            background: transparent;
        }
        QLabel#FieldLabel {
            color: @MUTED@;
            font-size: 11px;
        }
        QLabel#FieldValue {
            color: @TEXT@;
            font-family: 'Cascadia Mono', 'Consolas', monospace;
            font-size: 12px;
        }
        QLabel[state="ok"] {
            color: @SUCCESS@;
            font-weight: 600;
        }
        QLabel[state="bad"] {
            color: @DANGER@;
            font-weight: 600;
        }
        QLabel[state="warn"] {
            color: @WARN@;
            font-weight: 600;
        }
        QLabel[state="idle"] {
            color: @MUTED@;
        }
        QLabel[alert="success"] {
            background-color: @SURFACE2@;
            color: @TEXT@;
            border-left: 3px solid @SUCCESS@;
            border-radius: 4px;
            padding: 8px 12px;
        }
        QLabel[alert="warn"] {
            background-color: @SURFACE2@;
            color: @TEXT@;
            border-left: 3px solid @WARN@;
            border-radius: 4px;
            padding: 8px 12px;
        }
        QLabel[alert="danger"] {
            background-color: @DANGER_BG@;
            color: @TEXT@;
            border-left: 3px solid @DANGER@;
            border-radius: 4px;
            padding: 8px 12px;
        }
        QLabel[alert="info"] {
            background-color: @SURFACE2@;
            color: @TEXT@;
            border-left: 3px solid @INFO@;
            border-radius: 4px;
            padding: 8px 12px;
        }
        QFrame#HistogramFrame {
            background-color: @VIDEO_BG@;
            border: 1px solid @BORDER@;
            border-radius: 6px;
        }

        /* ---------- Video Viewport ---------- */
        QGraphicsView#VideoView {
            background-color: @VIDEO_BG@;
            border: 1px solid @BORDER@;
            border-radius: 6px;
        }

        /* ---------- Status Bar ---------- */
        QStatusBar {
            background-color: @BG@;
            color: @MUTED@;
            border-top: 1px solid @BORDER@;
            min-height: 28px;
        }
        QStatusBar::item {
            border: none;
        }
        QStatusBar QLabel {
            color: @MUTED@;
            font-family: 'Cascadia Mono', 'Consolas', monospace;
            font-size: 11px;
        }
        QStatusBar QLabel[state="ok"] { color: @SUCCESS@; }
        QStatusBar QLabel[state="bad"] { color: @DANGER@; }
        QStatusBar QLabel[state="warn"] { color: @WARN@; }
        QProgressBar#FrameProgress {
            background-color: @VIDEO_BG@;
            border: 1px solid @BORDER@;
            border-radius: 4px;
            max-height: 8px;
            min-height: 8px;
        }
        QProgressBar#FrameProgress::chunk {
            background-color: @ACCENT@;
            border-radius: 3px;
        }

        /* ---------- Fluent Controls (Monochrome Primary & Secondary Hierarchy) ---------- */
        QPushButton {
            background-color: @SURFACE2@;
            color: @TEXT@;
            border: 1px solid @BORDER@;
            border-radius: 7px;
            padding: 5px 14px;
            min-height: 20px;
            font-weight: 500;
        }
        QPushButton:hover {
            background-color: @HOVER@;
            border-color: @BORDER_CONTROL@;
        }
        QPushButton:pressed {
            background-color: @BORDER@;
        }
        QPushButton[class="primary"] {
            background-color: @ACCENT@;
            color: @ON_ACCENT@;
            border: 1px solid @ACCENT@;
            font-weight: 600;
        }
        QPushButton[class="primary"]:hover {
            background-color: @ACCENT_SECONDARY@;
            color: @ON_ACCENT@;
            border-color: @ACCENT_SECONDARY@;
        }
        QPushButton[class="primary"]:pressed {
            background-color: @MUTED@;
            color: @ON_ACCENT@;
            border-color: @MUTED@;
        }
        QPushButton[class="danger"] {
            background-color: @DANGER_BG@;
            color: @DANGER@;
            border: 1px solid @DANGER@;
            font-weight: 600;
        }
        QPushButton[class="danger"]:hover {
            background-color: @DANGER@;
            color: @ON_DANGER@;
            border-color: @DANGER@;
        }
        QPushButton:focus, QToolButton:focus {
            border: 2px solid @FOCUS@;
        }
        QCheckBox:focus, QRadioButton:focus, QSlider:focus {
            border: 1px solid @FOCUS@;
            border-radius: 4px;
        }
        QPushButton:disabled {
            background-color: @SURFACE@;
            color: @MUTED@;
            border: 1px dashed @BORDER@;
        }
        #SectionBody QPushButton {
            padding: 3px 8px;
        }
        QLineEdit {
            background-color: @SURFACE2@;
            color: @TEXT@;
            border: 1px solid @BORDER_CONTROL@;
            border-radius: 5px;
            padding: 1px 6px;
            font-size: 11px;
            min-height: 18px;
        }
        QComboBox {
            background-color: @SURFACE2@;
            color: @TEXT@;
            border: 1px solid @BORDER_CONTROL@;
            border-radius: 5px;
            padding: 1px 18px 1px 6px;
            font-size: 11px;
            min-height: 18px;
        }
        QSpinBox, QDoubleSpinBox {
            background-color: @SURFACE2@;
            color: @TEXT@;
            border: 1px solid @BORDER_CONTROL@;
            border-radius: 5px;
            padding: 1px 16px 1px 6px;
            font-size: 11px;
            min-height: 18px;
        }
        QToolBar QComboBox, QToolBar QSpinBox, QToolBar QDoubleSpinBox {
            min-height: 18px;
            max-height: 26px;
            padding: 1px 16px 1px 6px;
            font-size: 11px;
            border-radius: 4px;
        }
        QLineEdit:hover, QSpinBox:hover, QDoubleSpinBox:hover, QComboBox:hover {
            border-color: @TEXT@;
        }
        QLineEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus, QComboBox:focus {
            border: 2px solid @FOCUS@;
            background-color: @SURFACE@;
        }
        QLineEdit[error="true"], QSpinBox[error="true"], QDoubleSpinBox[error="true"], QComboBox[error="true"] {
            border: 1px solid @DANGER@;
        }
        QLineEdit:disabled, QSpinBox:disabled, QDoubleSpinBox:disabled, QComboBox:disabled {
            color: @MUTED@;
            background-color: @SURFACE@;
            border-color: @BORDER@;
        }
        QComboBox::drop-down {
            subcontrol-origin: border;
            subcontrol-position: top right;
            width: 16px;
            border-left: 1px solid @BORDER_SUBTLE@;
            border-top-right-radius: 4px;
            border-bottom-right-radius: 4px;
            background: transparent;
        }
        QComboBox::drop-down:hover {
            background-color: @HOVER@;
        }
        QComboBox::down-arrow {
            image: url(@CHEVRON_DOWN@);
            width: 9px;
            height: 9px;
        }
        QSpinBox::up-button, QDoubleSpinBox::up-button {
            subcontrol-origin: border;
            subcontrol-position: top right;
            width: 14px;
            border-left: 1px solid @BORDER_SUBTLE@;
            border-bottom: 1px solid @BORDER_SUBTLE@;
            border-top-right-radius: 4px;
            background: transparent;
        }
        QSpinBox::down-button, QDoubleSpinBox::down-button {
            subcontrol-origin: border;
            subcontrol-position: bottom right;
            width: 14px;
            border-left: 1px solid @BORDER_SUBTLE@;
            border-bottom-right-radius: 4px;
            background: transparent;
        }
        QSpinBox::up-button:hover, QDoubleSpinBox::up-button:hover,
        QSpinBox::down-button:hover, QDoubleSpinBox::down-button:hover {
            background-color: @HOVER@;
        }
        QSpinBox::up-arrow, QDoubleSpinBox::up-arrow {
            image: url(@CHEVRON_UP@);
            width: 7px;
            height: 7px;
        }
        QSpinBox::down-arrow, QDoubleSpinBox::down-arrow {
            image: url(@CHEVRON_DOWN@);
            width: 7px;
            height: 7px;
        }
        QComboBox QAbstractItemView {
            background-color: @SURFACE@;
            color: @TEXT@;
            border: 1px solid @BORDER@;
            border-radius: 6px;
            padding: 3px;
            selection-background-color: @SURFACE2@;
            selection-color: @ACCENT@;
        }
        QCheckBox {
            spacing: 8px;
            background: transparent;
            border: none;
        }
        QCheckBox::indicator {
            width: 15px;
            height: 15px;
            border: 1px solid @BORDER@;
            background-color: @SURFACE2@;
            border-radius: 4px;
        }
        QCheckBox::indicator:hover {
            border-color: @MUTED@;
        }
        QCheckBox::indicator:checked {
            background-color: @ACCENT@;
            border-color: @ACCENT@;
            image: url(@CHECK_MARK@);
        }

        /* ---------- Fluent Sliders ---------- */
        QSlider {
            background: transparent;
            min-height: 20px;
        }
        QSlider::groove:horizontal {
            height: 6px;
            background: @SURFACE2@;
            border: 1px solid @BORDER@;
            border-radius: 3px;
        }
        QSlider::sub-page:horizontal {
            background: @ACCENT@;
            border-radius: 3px;
        }
        QSlider::handle:horizontal {
            background: @ACCENT@;
            border: 2px solid @SURFACE@;
            width: 14px;
            margin: -5px 0;
            border-radius: 8px;
        }
        QSlider::handle:horizontal:hover {
            background: @ACCENT_SECONDARY@;
            border-color: @ACCENT@;
        }
        QSlider::groove:horizontal:disabled {
            border-color: @BORDER_SUBTLE@;
        }
        QSlider::sub-page:horizontal:disabled {
            background: @BORDER@;
        }
        QSlider::handle:horizontal:disabled {
            background: @MUTED@;
            border-color: @BORDER@;
        }

        QPlainTextEdit, QTextEdit, QTextBrowser {
            background-color: @SURFACE2@;
            color: @TEXT@;
            border: 1px solid @BORDER@;
            border-radius: 8px;
            padding: 8px;
        }
        QPlainTextEdit#TerminalLogView {
            background-color: @SURFACE2@;
            color: @CONSOLE_FG@;
            border: 1px solid @BORDER@;
            border-radius: 8px;
            padding: 8px;
            font-family: 'Cascadia Mono', 'Consolas', monospace;
            font-size: 11px;
            selection-background-color: @HOVER@;
        }
        QGroupBox {
            background-color: @SURFACE@;
            border: 1px solid @BORDER@;
            border-radius: 7px;
            margin-top: 14px;
            padding: 14px 12px 12px 12px;
            font-weight: 600;
        }
        QGroupBox::title {
            subcontrol-origin: margin;
            subcontrol-position: top left;
            left: 12px;
            padding: 0 6px;
            color: @ACCENT@;
        }
        QTabWidget::pane {
            border: none;
            border-top: 1px solid @BORDER@;
            background-color: @SURFACE@;
        }
        QTabBar::tab {
            background-color: transparent;
            color: @MUTED@;
            border: none;
            border-bottom: 2px solid transparent;
            padding: 7px 14px;
            margin-right: 4px;
            font-weight: 500;
        }
        QTabBar::tab:hover {
            color: @TEXT@;
        }
        QTabBar::tab:selected {
            background-color: transparent;
            color: @TEXT@;
            border-bottom: 2px solid @ACCENT@;
            font-weight: 600;
        }
        QScrollArea {
            background-color: @BG@;
            border: none;
        }
        QScrollBar:vertical {
            background: @BG@;
            width: 8px;
            margin: 0;
        }
        QScrollBar::handle:vertical {
            background: @SURFACE2@;
            min-height: 24px;
            border-radius: 4px;
        }
        QScrollBar::handle:vertical:hover {
            background: @MUTED@;
        }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical {
            height: 0;
        }
        QScrollBar:horizontal {
            background: @BG@;
            height: 8px;
            margin: 0;
        }
        QScrollBar::handle:horizontal {
            background: @SURFACE2@;
            min-width: 24px;
            border-radius: 4px;
        }
        QScrollBar::handle:horizontal:hover {
            background: @MUTED@;
        }
        QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal {
            width: 0;
        }
        QSplitter::handle {
            background-color: @BORDER@;
        }
        QSplitter::handle:hover {
            background-color: @ACCENT@;
        }
        QListWidget {
            background-color: @SURFACE2@;
            color: @TEXT@;
            border: 1px solid @BORDER@;
            border-radius: 6px;
            padding: 4px;
        }
        QListWidget::item {
            padding: 8px 10px;
            border-radius: 5px;
        }
        QListWidget::item:selected {
            background-color: @HOVER@;
            color: @ACCENT@;
            border: 1px solid @ACCENT@;
        }
    )");

    // Write generated theme-tinted SVG assets to user-writable CacheLocation (UX-004)
    // instead of the potentially read-only Program Files installation directory.
    QString cache_root = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (cache_root.isEmpty()) {
        cache_root = QDir::tempPath() + "/SabitCache";
    }
    QString icon_dir = cache_root + "/theme_icons";
    QDir().mkpath(icon_dir);
    const QString theme_tag = (type == ThemeType::NightRed) ? "night"
                            : (type == ThemeType::Light)    ? "light"
                                                            : "dark";
    const QString down_path = QDir::fromNativeSeparators(icon_dir + "/chevron_down_" + theme_tag + ".svg");
    const QString up_path = QDir::fromNativeSeparators(icon_dir + "/chevron_up_" + theme_tag + ".svg");
    const QString check_path = QDir::fromNativeSeparators(icon_dir + "/check_mark_" + theme_tag + ".svg");

    {
        QFile f_down(down_path);
        if (f_down.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QString svg = QString("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"12\" height=\"12\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"%1\" stroke-width=\"2.5\" stroke-linecap=\"round\" stroke-linejoin=\"round\"><path d=\"m6 9 6 6 6-6\"/></svg>\n").arg(c.text);
            f_down.write(svg.toUtf8());
        }
        QFile f_up(up_path);
        if (f_up.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QString svg = QString("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"10\" height=\"10\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"%1\" stroke-width=\"2.5\" stroke-linecap=\"round\" stroke-linejoin=\"round\"><path d=\"m18 15-6-6-6 6\"/></svg>\n").arg(c.text);
            f_up.write(svg.toUtf8());
        }
        QFile f_check(check_path);
        if (f_check.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QString svg = QString("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"12\" height=\"12\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"%1\" stroke-width=\"3.2\" stroke-linecap=\"round\" stroke-linejoin=\"round\"><polyline points=\"20 6 9 17 4 12\"/></svg>\n").arg(c.on_accent);
            f_check.write(svg.toUtf8());
        }
    }

    const QColor acc_col(c.accent);
    const QString accent_alpha_16 = QString("rgba(%1, %2, %3, 0.16)").arg(acc_col.red()).arg(acc_col.green()).arg(acc_col.blue());
    const QString accent_alpha_26 = QString("rgba(%1, %2, %3, 0.26)").arg(acc_col.red()).arg(acc_col.green()).arg(acc_col.blue());
    const QColor warn_col(c.warn);
    const QString warn_alpha_12 = QString("rgba(%1, %2, %3, 0.12)").arg(warn_col.red()).arg(warn_col.green()).arg(warn_col.blue());

    qss.replace("@CHEVRON_DOWN@", down_path);
    qss.replace("@CHEVRON_UP@", up_path);
    qss.replace("@CHECK_MARK@", check_path);
    qss.replace("@ACCENT_ALPHA_16@", accent_alpha_16);
    qss.replace("@ACCENT_ALPHA_26@", accent_alpha_26);
    qss.replace("@WARN_ALPHA_12@", warn_alpha_12);
    qss.replace("@BG@", c.bg);
    qss.replace("@SURFACE2@", c.surface2);
    qss.replace("@SURFACE@", c.surface);
    qss.replace("@HOVER@", c.hover);
    qss.replace("@BORDER_CONTROL@", c.border_control);
    qss.replace("@BORDER_SUBTLE@", c.border_subtle);
    qss.replace("@BORDER@", c.border);
    qss.replace("@TEXT@", c.text);
    qss.replace("@MUTED@", c.muted);
    qss.replace("@ACCENT_SECONDARY@", c.accent_secondary);
    qss.replace("@ACCENT@", c.accent);
    qss.replace("@ON_ACCENT@", c.on_accent);
    qss.replace("@FOCUS@", c.focus);
    qss.replace("@ON_DANGER@", c.on_danger);
    qss.replace("@DANGER_BG@", c.danger_bg);
    qss.replace("@DANGER@", c.danger);
    qss.replace("@SUCCESS@", c.success);
    qss.replace("@WARN@", c.warn);
    qss.replace("@INFO@", c.info);
    qss.replace("@VIDEO_BG@", c.video_bg);
    qss.replace("@OVERLAY@", c.overlay);
    qss.replace("@CONSOLE_FG@", c.console_fg);

    return qss;
}

void ThemeManager::apply_theme(QApplication* app, ThemeType type) {
    current_theme_ = type;
    if (themes_.find(type) != themes_.end()) {
        current_colors_ = themes_[type];
    }

    if (!app) return;

    if (!qlementine_style_) {
        qlementine_style_ = new oclero::qlementine::QlementineStyle(app);
        qlementine_style_->setAutoIconColor(oclero::qlementine::AutoIconColorMode::TextColor);
        qlementine_style_->setAnimationsEnabled(true);
        app->setStyle(qlementine_style_);
    }

    const auto qTheme = to_qlementine_theme(type);
    qlementine_style_->setTheme(qTheme);

    QPalette pal = app->palette();
    qlementine_style_->polish(pal);
    app->setPalette(pal);

    app->setStyleSheet(generate_stylesheet(type));
}

} // namespace sabit::ui
