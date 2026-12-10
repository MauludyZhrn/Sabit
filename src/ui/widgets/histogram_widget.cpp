#include "src/ui/widgets/histogram_widget.h"
#include "src/ui/theme/theme_manager.h"

#include <QFontMetricsF>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QToolTip>
#include <algorithm>
#include <cmath>

namespace sabit::ui {

namespace {
constexpr qreal kRightToolbarWidth = 48.0;
}

HistogramWidget::HistogramWidget(QWidget* parent) : QWidget(parent) {
    setObjectName("HistogramFrame");
    setMinimumHeight(86);
    setMaximumHeight(94);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setMouseTracking(true);
}

void HistogramWidget::update_histogram(const std::vector<uint32_t>& bins_256) {
    bins_ = bins_256;
    bins_r_ = bins_256;
    bins_g_ = bins_256;
    bins_b_ = bins_256;
    is_color_ = false;
    update();
}

void HistogramWidget::update_histogram_rgb(const std::vector<uint32_t>& bins_r,
                                           const std::vector<uint32_t>& bins_g,
                                           const std::vector<uint32_t>& bins_b,
                                           const std::vector<uint32_t>& bins_lum,
                                           bool is_color) {
    bins_r_ = bins_r;
    bins_g_ = bins_g;
    bins_b_ = bins_b;
    bins_ = bins_lum.empty() ? bins_g : bins_lum;
    is_color_ = is_color && !bins_r_.empty() && !bins_g_.empty() && !bins_b_.empty();
    update();
}

void HistogramWidget::set_rgb_telemetry(const std::array<float, 3>& peak_pct,
                                        const std::array<float, 3>& clip_pct,
                                        bool unlinked_active,
                                        const std::array<float, 3>& black_rgb,
                                        const std::array<float, 3>& white_rgb) {
    peak_pct_ = peak_pct;
    clip_pct_ = clip_pct;
    unlinked_active_ = unlinked_active;
    black_rgb_ = black_rgb;
    white_rgb_ = white_rgb;
    update();
}

void HistogramWidget::set_stretch_points(double black_pt, double white_pt) {
    if (active_drag_ != DragHandle::None) return;
    black_pt_ = std::clamp(black_pt, 0.0, 0.998);
    white_pt_ = std::clamp(white_pt, black_pt_ + 0.002, 1.0);
    update();
}

void HistogramWidget::set_stretch_state(double black_pt, double white_pt, double gamma, bool enabled) {
    if (active_drag_ != DragHandle::None) return;
    black_pt_ = std::clamp(black_pt, 0.0, 0.998);
    white_pt_ = std::clamp(white_pt, black_pt_ + 0.002, 1.0);
    gamma_ = std::clamp(gamma, 0.10, 3.00);
    stretch_enabled_ = enabled;
    update();
}

void HistogramWidget::set_auto_stretch_active(bool active) {
    auto_stretch_ = active;
    update();
}

void HistogramWidget::set_invert_active(bool active) {
    invert_enabled_ = active;
    update();
}

void HistogramWidget::toggle_peak_zoom() {
    if (peak_zoom_) {
        reset_zoom();
        return;
    }
    auto find_channel_peak = [](const std::vector<uint32_t>& vec, double& out_norm) -> bool {
        if (vec.size() < 8) return false;
        size_t peak_i = 1;
        uint32_t peak_v = 0;
        for (size_t i = 1; i + 1 < vec.size(); ++i) {
            if (vec[i] > peak_v) {
                peak_v = vec[i];
                peak_i = i;
            }
        }
        if (peak_v == 0) return false;
        out_norm = static_cast<double>(peak_i) / static_cast<double>(vec.size() - 1);
        return true;
    };

    double min_peak = 1.0;
    double max_peak = 0.0;
    bool found_any = false;

    if (is_color_ && !bins_r_.empty() && !bins_g_.empty() && !bins_b_.empty()) {
        double p = 0.0;
        for (const auto* ch_vec : {&bins_r_, &bins_g_, &bins_b_}) {
            if (find_channel_peak(*ch_vec, p)) {
                min_peak = std::min(min_peak, p);
                max_peak = std::max(max_peak, p);
                found_any = true;
            }
        }
    }
    if (!found_any) {
        const auto& src = !bins_.empty() ? bins_ : bins_g_;
        double p = 0.0;
        if (!find_channel_peak(src, p)) {
            reset_zoom();
            return;
        }
        min_peak = p;
        max_peak = p;
    }

    // Frame all active R/G/B sky peaks + current stretch bounds so separated twilight channels stay visible
    double ref_bp = black_pt_;
    double ref_wp = white_pt_;
    if (unlinked_active_ && is_color_) {
        ref_bp = std::min({static_cast<double>(black_rgb_[0]), static_cast<double>(black_rgb_[1]), static_cast<double>(black_rgb_[2])});
        ref_wp = std::max({static_cast<double>(white_rgb_[0]), static_cast<double>(white_rgb_[1]), static_cast<double>(white_rgb_[2])});
    }

    double lo = std::min(min_peak - 0.05, ref_bp - 0.01);
    double hi = std::max(max_peak + 0.09, (ref_wp < 0.98) ? (ref_wp + 0.01) : (max_peak + 0.09));
    if (hi - lo < 0.04) {
        const double mid = 0.5 * (min_peak + max_peak);
        lo = mid - 0.02;
        hi = mid + 0.02;
    }
    if (hi - lo > 0.72) {
        lo = min_peak - 0.06;
        hi = max_peak + 0.10;
    }
    view_min_ = std::clamp(lo, 0.0, 0.96);
    view_max_ = std::clamp(hi, view_min_ + 0.04, 1.0);
    peak_zoom_ = true;
    update();
}

void HistogramWidget::reset_zoom() {
    peak_zoom_ = false;
    view_min_ = 0.0;
    view_max_ = 1.0;
    update();
}

double HistogramWidget::value_to_plot_x(double norm_val, const QRectF& pr) const {
    const double span = std::max(0.001, view_max_ - view_min_);
    const double rel = (norm_val - view_min_) / span;
    return pr.left() + rel * pr.width();
}

double HistogramWidget::plot_x_to_value(double px, const QRectF& pr) const {
    const double rel = std::clamp((px - pr.left()) / std::max(1.0, pr.width()), 0.0, 1.0);
    return std::clamp(view_min_ + rel * (view_max_ - view_min_), 0.0, 1.0);
}

void HistogramWidget::clear() {
    bins_.clear();
    bins_r_.clear();
    bins_g_.clear();
    bins_b_.clear();
    is_color_ = false;
    unlinked_active_ = false;
    peak_pct_ = {0.0f, 0.0f, 0.0f};
    clip_pct_ = {0.0f, 0.0f, 0.0f};
    black_rgb_ = {0.0f, 0.0f, 0.0f};
    white_rgb_ = {1.0f, 1.0f, 1.0f};
    update();
}

QRectF HistogramWidget::plot_rect() const {
    const QRectF frameRect = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
    return QRectF(frameRect.left() + 3.0,
                  frameRect.top() + 3.0,
                  std::max(40.0, frameRect.width() - kRightToolbarWidth - 6.0),
                  frameRect.height() - 6.0);
}

QRectF HistogramWidget::button_rect(int index) const {
    const QRectF frameRect = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
    const qreal tbLeft = frameRect.right() - kRightToolbarWidth + 3.0;
    const qreal tbTop = frameRect.top() + 4.0;
    const qreal btnSize = 20.0;
    const qreal gap = 3.0;
    const int row = index / 2;
    const int col = index % 2;
    return QRectF(tbLeft + col * (btnSize + gap),
                  tbTop + row * (btnSize + gap),
                  btnSize,
                  btnSize);
}

int HistogramWidget::hit_test_button(const QPointF& pos) const {
    for (int i = 0; i < 6; ++i) {
        if (button_rect(i).contains(pos)) {
            return i;
        }
    }
    return -1;
}

HistogramWidget::DragHandle HistogramWidget::hit_test_handle(const QPointF& pos) const {
    const QRectF pr = plot_rect();
    if (!pr.adjusted(-6.0, 0.0, 6.0, 0.0).contains(pos)) {
        return DragHandle::None;
    }
    const qreal bx = value_to_plot_x(black_pt_, pr);
    const qreal wx = value_to_plot_x(white_pt_, pr);
    const double mid_ratio = std::pow(0.5, gamma_);
    const double mid_val = black_pt_ + mid_ratio * (white_pt_ - black_pt_);
    const qreal mx = value_to_plot_x(mid_val, pr);

    const qreal db = std::abs(pos.x() - bx);
    const qreal dm = std::abs(pos.x() - mx);
    const qreal dw = std::abs(pos.x() - wx);

    const qreal threshold = 9.0;
    if (dm <= threshold && dm <= db && dm <= dw) return DragHandle::MidGamma;
    if (db <= threshold && db <= dw) return DragHandle::Black;
    if (dw <= threshold) return DragHandle::White;
    return DragHandle::None;
}

void HistogramWidget::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && plot_rect().contains(event->position())) {
        toggle_peak_zoom();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

void HistogramWidget::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        const QPointF pos = event->position();
        int btn = hit_test_button(pos);
        if (btn >= 0) {
            if (btn == 0) {
                stretch_enabled_ = !stretch_enabled_;
                emit stretch_enabled_toggled(stretch_enabled_);
            } else if (btn == 1) {
                invert_enabled_ = !invert_enabled_;
                emit invert_toggled(invert_enabled_);
            } else if (btn == 2) {
                auto_stretch_ = !auto_stretch_;
                emit auto_stretch_toggled(auto_stretch_);
            } else if (btn == 3) {
                log_scale_ = !log_scale_;
            } else if (btn == 4) {
                black_pt_ = 0.0;
                white_pt_ = 1.0;
                gamma_ = 1.0;
                auto_stretch_ = false;
                stretch_enabled_ = true;
                reset_zoom();
                emit reset_stretch_requested();
            } else if (btn == 5) {
                emit save_requested();
            }
            update();
            return;
        }

        DragHandle h = hit_test_handle(pos);
        if (h != DragHandle::None) {
            active_drag_ = h;
            auto_stretch_ = false;
            setCursor(Qt::SplitHCursor);
            return;
        }
    }
    QWidget::mousePressEvent(event);
}

void HistogramWidget::mouseMoveEvent(QMouseEvent* event) {
    const QPointF pos = event->position();
    if (active_drag_ != DragHandle::None) {
        const QRectF pr = plot_rect();
        const double norm_val = plot_x_to_value(pos.x(), pr);
        // Allow ultra-fine 0.2% stretch window for daylight / young crescent hilal
        constexpr double kMinSpan = 0.002;
        if (active_drag_ == DragHandle::Black) {
            black_pt_ = std::clamp(norm_val, 0.0, white_pt_ - kMinSpan);
        } else if (active_drag_ == DragHandle::White) {
            white_pt_ = std::clamp(norm_val, black_pt_ + kMinSpan, 1.0);
        } else if (active_drag_ == DragHandle::MidGamma) {
            const double span = std::max(kMinSpan, white_pt_ - black_pt_);
            const double rel = std::clamp((norm_val - black_pt_) / span, 0.08, 0.92);
            // rel = 0.5^gamma => gamma = log(rel) / log(0.5)
            gamma_ = std::clamp(std::log(rel) / std::log(0.5), 0.10, 3.00);
        }
        emit stretch_changed(black_pt_, white_pt_, gamma_);
        setToolTip(QString("Black: %1% | Gamma: %2 | White: %3%")
                       .arg(black_pt_ * 100.0, 0, 'f', 1)
                       .arg(gamma_, 0, 'f', 2)
                       .arg(white_pt_ * 100.0, 0, 'f', 1));
        update();
        return;
    }

    int btn = hit_test_button(pos);
    if (btn != hovered_btn_) {
        hovered_btn_ = btn;
        if (btn == 0) setToolTip("Enable / Disable Display Stretch");
        else if (btn == 1) setToolTip("Invert Display");
        else if (btn == 2) setToolTip("Auto-Stretch Histogram (STF Hilal)");
        else if (btn == 3) setToolTip("Toggle Logarithmic / Linear Histogram Scale");
        else if (btn == 4) setToolTip("Reset Display Stretch & Zoom to Default");
        else if (btn == 5) setToolTip("Quick Capture / Save Stretched Snapshot");
        else if (is_color_) {
            setToolTip(QString("RGB Peak: R %1% | G %2% | B %3% (Clip: R %4% G %5% B %6%)\n"
                               "Stretch: B %7% | G %8 | W %9%%10 - Double-click plot for Peak Zoom")
                           .arg(peak_pct_[0], 0, 'f', 0)
                           .arg(peak_pct_[1], 0, 'f', 0)
                           .arg(peak_pct_[2], 0, 'f', 0)
                           .arg(clip_pct_[0], 0, 'f', 1)
                           .arg(clip_pct_[1], 0, 'f', 1)
                           .arg(clip_pct_[2], 0, 'f', 1)
                           .arg(black_pt_ * 100.0, 0, 'f', 1)
                           .arg(gamma_, 0, 'f', 2)
                           .arg(white_pt_ * 100.0, 0, 'f', 1)
                           .arg(unlinked_active_ ? " [Unlinked RGB]" : ""));
        } else {
            setToolTip(QString("Peak: L %1% (Clip: %2%) | Stretch: B %3% | G %4 | W %5% - Double-click plot for Peak Zoom")
                           .arg(peak_pct_[0], 0, 'f', 0)
                           .arg(clip_pct_[0], 0, 'f', 1)
                           .arg(black_pt_ * 100.0, 0, 'f', 1)
                           .arg(gamma_, 0, 'f', 2)
                           .arg(white_pt_ * 100.0, 0, 'f', 1));
        }
        update();
    }

    if (btn >= 0) {
        setCursor(Qt::PointingHandCursor);
    } else if (hit_test_handle(pos) != DragHandle::None) {
        setCursor(Qt::SplitHCursor);
    } else {
        setCursor(Qt::ArrowCursor);
    }
    QWidget::mouseMoveEvent(event);
}

void HistogramWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && active_drag_ != DragHandle::None) {
        active_drag_ = DragHandle::None;
        setCursor(Qt::ArrowCursor);
        update();
    }
    QWidget::mouseReleaseEvent(event);
}

void HistogramWidget::leaveEvent(QEvent* event) {
    hovered_btn_ = -1;
    if (active_drag_ == DragHandle::None) {
        setCursor(Qt::ArrowCursor);
    }
    update();
    QWidget::leaveEvent(event);
}

void HistogramWidget::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const auto& colors = ThemeManager::instance().current_colors();
    const ThemeType theme = ThemeManager::instance().current_theme();
    const bool is_night_red = (theme == ThemeType::NightRed);
    const bool is_light = (theme == ThemeType::Light);
    const QRectF frameRect = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    const QRectF pr = plot_rect();

    // Theme-aware outer frame & plot background
    QPainterPath clipPath;
    clipPath.addRoundedRect(frameRect, 4.0, 4.0);
    p.setClipPath(clipPath);
    p.fillRect(frameRect, QColor(colors.surface));

    const QColor plotBg = is_night_red ? QColor("#040000")
                        : (is_light ? QColor("#F5F5F5") : QColor("#09090B"));
    p.fillRect(pr, plotBg);

    // Quarter grid lines inside plot
    QColor gridCol(colors.border);
    gridCol.setAlpha(is_light ? 140 : 85);
    p.setPen(QPen(gridCol, 1.0, Qt::DotLine));
    for (int i = 1; i <= 3; ++i) {
        const qreal gx = pr.left() + (pr.width() * i) / 4.0;
        p.drawLine(QPointF(gx, pr.top()), QPointF(gx, pr.bottom()));
    }

    // Draw RGB or Mono histogram curves inside plot_rect
    const bool has_rgb = is_color_ && !bins_r_.empty() && !bins_g_.empty() && !bins_b_.empty();
    const bool has_data = has_rgb || !bins_.empty();
    if (has_data) {
        const auto& r_vec = has_rgb ? bins_r_ : bins_;
        const auto& g_vec = has_rgb ? bins_g_ : bins_;
        const auto& b_vec = has_rgb ? bins_b_ : bins_;

        uint32_t max_bin = 1;
        auto scan_max = [&](const std::vector<uint32_t>& vec) {
            for (size_t i = 1; i + 1 < vec.size(); ++i) {
                if (vec[i] > max_bin) max_bin = vec[i];
            }
        };
        if (has_rgb) {
            scan_max(r_vec);
            scan_max(g_vec);
            scan_max(b_vec);
        } else {
            scan_max(bins_);
        }
        if (max_bin <= 1) {
            for (uint32_t v : r_vec) max_bin = std::max(max_bin, v);
            if (has_rgb) {
                for (uint32_t v : g_vec) max_bin = std::max(max_bin, v);
                for (uint32_t v : b_vec) max_bin = std::max(max_bin, v);
            }
        }

        const qreal h = pr.height();
        const double log_max = std::log1p(static_cast<double>(max_bin));

        auto draw_channel_curve = [&](const std::vector<uint32_t>& vec, const QColor& line_col, int fill_alpha, int stroke_alpha) {
            if (vec.size() < 2) return;
            QPainterPath linePath;
            QPainterPath fillPath;
            bool started = false;
            qreal first_x = pr.left();
            qreal last_x = pr.right();

            for (size_t i = 0; i < vec.size(); ++i) {
                const double bin_norm = static_cast<double>(i) / static_cast<double>(vec.size() - 1);
                const qreal x = value_to_plot_x(bin_norm, pr);
                qreal norm = 0.0;
                if (log_scale_ && log_max > 0.0) {
                    norm = std::log1p(static_cast<double>(vec[i])) / log_max;
                } else {
                    norm = static_cast<qreal>(vec[i]) / static_cast<qreal>(max_bin);
                }
                const qreal bar_h = std::clamp(norm * (h - 14.0), 0.0, h - 14.0);
                const qreal y = pr.bottom() - 1.0 - bar_h;
                if (!started) {
                    first_x = x;
                    linePath.moveTo(x, y);
                    fillPath.moveTo(x, pr.bottom());
                    fillPath.lineTo(x, y);
                    started = true;
                } else {
                    linePath.lineTo(x, y);
                    fillPath.lineTo(x, y);
                }
                last_x = x;
            }
            if (!started) return;
            fillPath.lineTo(last_x, pr.bottom());
            fillPath.lineTo(first_x, pr.bottom());
            fillPath.closeSubpath();

            QLinearGradient grad(0, pr.top(), 0, pr.bottom());
            QColor topFill = line_col;
            topFill.setAlpha(fill_alpha);
            QColor botFill = line_col;
            botFill.setAlpha(6);
            grad.setColorAt(0.0, topFill);
            grad.setColorAt(1.0, botFill);

            p.fillPath(fillPath, grad);
            QColor strokeCol = line_col;
            strokeCol.setAlpha(stroke_alpha);
            p.setPen(QPen(strokeCol, 1.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawPath(linePath);
        };

        p.save();
        p.setClipRect(pr);
        if (!has_rgb) {
            // Mono camera: crisp neutral luminance curve (never falsely red)
            const QColor monoCol = is_night_red ? QColor("#FF2A2A")
                                 : (is_light ? QColor("#374151") : QColor("#E5E5E5"));
            draw_channel_curve(bins_, monoCol, is_light ? 56 : 52, 235);
        } else if (is_night_red) {
            // Night Red: 3 distinct pure-red shades (zero green/blue light emission)
            draw_channel_curve(b_vec, QColor("#8F1010"), 34, 195);
            draw_channel_curve(g_vec, QColor("#CC1B1B"), 36, 210);
            draw_channel_curve(r_vec, QColor("#FF3333"), 40, 230);
        } else {
            // Color RGB: balanced translucency so overlapping channels stay distinguishable
            const QColor colB = is_light ? QColor("#2563EB") : QColor("#3B82F6");
            const QColor colG = is_light ? QColor("#16A34A") : QColor("#22C55E");
            const QColor colR = is_light ? QColor("#DC2626") : QColor("#EF4444");
            draw_channel_curve(b_vec, colB, 36, 215);
            draw_channel_curve(g_vec, colG, 36, 215);
            draw_channel_curve(r_vec, colR, 36, 215);
        }
        p.restore();
    }

    // Draw Transfer Curve, Unlinked RGB Per-Channel Ticks, & Draggable Vertical Dashed Lines
    {
        p.save();
        p.setClipRect(pr);

        const qreal w = pr.width();
        const qreal h = pr.height();
        const qreal bx = value_to_plot_x(black_pt_, pr);
        const qreal wx = value_to_plot_x(white_pt_, pr);
        const double mid_ratio = std::pow(0.5, gamma_);
        const double mid_val = black_pt_ + mid_ratio * (white_pt_ - black_pt_);
        const qreal mx = value_to_plot_x(mid_val, pr);

        const QColor curveLineCol = is_night_red ? QColor("#FF4444")
                                  : (is_light ? QColor("#D97706") : QColor("#FACC15"));
        const QColor curveDashCol = is_night_red ? QColor("#C01818")
                                  : (is_light ? QColor("#B45309") : QColor("#CA8A04"));

        // Per-channel Black/White tick markers when Unlinked RGB Auto-Stretch is active
        if (unlinked_active_ && has_rgb && stretch_enabled_) {
            const std::array<QColor, 3> chCols = is_night_red
                ? std::array<QColor, 3>{QColor("#FF3333"), QColor("#CC1B1B"), QColor("#8F1010")}
                : (is_light
                    ? std::array<QColor, 3>{QColor("#DC2626"), QColor("#16A34A"), QColor("#2563EB")}
                    : std::array<QColor, 3>{QColor("#EF4444"), QColor("#22C55E"), QColor("#3B82F6")});
            for (int c = 0; c < 3; ++c) {
                QColor tickCol = chCols[c];
                tickCol.setAlpha(210);
                p.setPen(QPen(tickCol, 1.5, Qt::SolidLine));
                const qreal cbx = value_to_plot_x(std::clamp(static_cast<double>(black_rgb_[c]), 0.0, 1.0), pr);
                const qreal cwx = value_to_plot_x(std::clamp(static_cast<double>(white_rgb_[c]), 0.0, 1.0), pr);
                const qreal tick_h = 8.0 + c * 2.5;
                p.drawLine(QPointF(cbx, pr.bottom() - tick_h), QPointF(cbx, pr.bottom()));
                p.drawLine(QPointF(cwx, pr.top()), QPointF(cwx, pr.top() + tick_h));
            }
        }

        // 1. Vertical dashed lines: Black Point, Mid-tone (Gamma), White Point
        QPen dashPen(curveDashCol, 1.35, Qt::DashLine);
        dashPen.setDashPattern({4.0, 3.0});
        p.setPen(dashPen);
        p.drawLine(QPointF(bx, pr.top()), QPointF(bx, pr.bottom()));
        p.drawLine(QPointF(mx, pr.top()), QPointF(mx, pr.bottom()));
        p.drawLine(QPointF(wx, pr.top()), QPointF(wx, pr.bottom()));

        // 2. Smooth Transfer Curve
        QPainterPath curvePath;
        const int steps = 96;
        for (int i = 0; i <= steps; ++i) {
            const double screen_rel = static_cast<double>(i) / steps;
            const qreal x = pr.left() + screen_rel * w;
            const double t = view_min_ + screen_rel * (view_max_ - view_min_);
            double out_y = t;
            if (stretch_enabled_) {
                if (t <= black_pt_) {
                    out_y = 0.0;
                } else if (t >= white_pt_) {
                    out_y = 1.0;
                } else {
                    const double norm = (t - black_pt_) / std::max(0.0005, white_pt_ - black_pt_);
                    out_y = std::pow(norm, 1.0 / std::max(0.10, gamma_));
                }
            }
            if (invert_enabled_) {
                out_y = 1.0 - out_y;
            }
            const qreal y = pr.bottom() - 1.0 - out_y * (h - 2.0);
            if (i == 0) {
                curvePath.moveTo(x, y);
            } else {
                curvePath.lineTo(x, y);
            }
        }
        p.setPen(QPen(curveLineCol, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(curvePath);

        // 3. Compact Top HUD inside plot: RGB/Mono peak readout + Unlinked / Zoom / Clip badges
        QFont hudFont = p.font();
        hudFont.setPointSize(7);
        hudFont.setBold(true);
        p.setFont(hudFont);

        QColor badgeBg = is_night_red ? QColor(28, 3, 3, 215)
                       : (is_light ? QColor(255, 255, 255, 220) : QColor(18, 18, 22, 205));
        qreal leftCursor = pr.left() + 3.0;
        if (peak_zoom_) {
            QString zlabel = QString("Z %1-%2%")
                                 .arg(view_min_ * 100.0, 0, 'f', 0)
                                 .arg(view_max_ * 100.0, 0, 'f', 0);
            const qreal zw = std::max<qreal>(54.0, QFontMetricsF(hudFont).horizontalAdvance(zlabel) + 8.0);
            QRectF zrect(leftCursor, pr.top() + 2.0, zw, 13.0);
            p.fillRect(zrect, badgeBg);
            p.setPen(QColor(colors.info));
            p.drawText(zrect, Qt::AlignCenter, zlabel);
            leftCursor = zrect.right() + 3.0;
        }

        if (has_data) {
            if (has_rgb) {
                const QString rTxt = QString("R%1").arg(peak_pct_[0], 0, 'f', 0);
                const QString gTxt = QString("G%1").arg(peak_pct_[1], 0, 'f', 0);
                const QString bTxt = QString("B%1").arg(peak_pct_[2], 0, 'f', 0);
                QFontMetricsF fm(hudFont);
                const qreal rw = fm.horizontalAdvance(rTxt);
                const qreal gw = fm.horizontalAdvance(gTxt);
                const qreal bw = fm.horizontalAdvance(bTxt);
                const qreal totalW = rw + gw + bw + 14.0;
                QRectF pillRect(leftCursor, pr.top() + 2.0, totalW, 13.0);
                p.fillRect(pillRect, badgeBg);
                qreal tx = pillRect.left() + 3.0;
                p.setPen(is_night_red ? QColor("#FF3333") : (is_light ? QColor("#DC2626") : QColor("#F87171")));
                p.drawText(QRectF(tx, pillRect.top(), rw + 1.0, pillRect.height()), Qt::AlignVCenter | Qt::AlignLeft, rTxt);
                tx += rw + 4.0;
                p.setPen(is_night_red ? QColor("#CC1B1B") : (is_light ? QColor("#15803D") : QColor("#4ADE80")));
                p.drawText(QRectF(tx, pillRect.top(), gw + 1.0, pillRect.height()), Qt::AlignVCenter | Qt::AlignLeft, gTxt);
                tx += gw + 4.0;
                p.setPen(is_night_red ? QColor("#991212") : (is_light ? QColor("#1D4ED8") : QColor("#60A5FA")));
                p.drawText(QRectF(tx, pillRect.top(), bw + 1.0, pillRect.height()), Qt::AlignVCenter | Qt::AlignLeft, bTxt);
                leftCursor = pillRect.right() + 3.0;
            } else {
                const QString lTxt = QString("L%1%").arg(peak_pct_[0], 0, 'f', 0);
                const qreal lw = QFontMetricsF(hudFont).horizontalAdvance(lTxt) + 8.0;
                QRectF pillRect(leftCursor, pr.top() + 2.0, lw, 13.0);
                p.fillRect(pillRect, badgeBg);
                p.setPen(QColor(colors.text));
                p.drawText(pillRect, Qt::AlignCenter, lTxt);
                leftCursor = pillRect.right() + 3.0;
            }
        }

        // Right-aligned status badges inside plot: CLIP warning and/or UNL (Unlinked RGB)
        qreal rightCursor = pr.right() - 3.0;
        const float max_clip = has_rgb
            ? std::max({clip_pct_[0], clip_pct_[1], clip_pct_[2]})
            : clip_pct_[0];
        if (has_data && max_clip >= 0.5f) {
            const QString cTxt = "CLIP";
            const qreal cw = QFontMetricsF(hudFont).horizontalAdvance(cTxt) + 8.0;
            QRectF crect(rightCursor - cw, pr.top() + 2.0, cw, 13.0);
            p.fillRect(crect, QColor(colors.danger_bg));
            p.setPen(QColor(colors.danger));
            p.drawText(crect, Qt::AlignCenter, cTxt);
            rightCursor = crect.left() - 3.0;
        }
        if (unlinked_active_ && has_rgb && stretch_enabled_ && (rightCursor - leftCursor) > 36.0) {
            const QString uTxt = "UNL";
            const qreal uw = QFontMetricsF(hudFont).horizontalAdvance(uTxt) + 8.0;
            QRectF urect(rightCursor - uw, pr.top() + 2.0, uw, 13.0);
            p.fillRect(urect, badgeBg);
            p.setPen(QColor(colors.warn));
            p.drawText(urect, Qt::AlignCenter, uTxt);
        }
        p.restore();
    }

    // Plot border (theme-aware)
    p.setPen(QPen(QColor(colors.border), 1.0));
    p.setBrush(Qt::NoBrush);
    p.drawRect(pr);

    // Draw Right-Side 2-Column Action Button Bar (Theme-aware: Dark / Light / Night Red)
    const QColor btnBaseBg(colors.surface2);
    const QColor btnHoverBg(colors.hover);
    const QColor btnIdleBorder(colors.border);
    const QColor btnActiveBorder(colors.accent);
    const QColor iconIdle(colors.text);
    const QColor iconMuted(colors.muted);
    const QColor iconSuccess(colors.success);
    const QColor iconWarn(colors.warn);
    const QColor iconInfo(colors.info);

    for (int i = 0; i < 6; ++i) {
        const QRectF br = button_rect(i);
        const bool is_hovered = (hovered_btn_ == i);
        bool is_active = false;
        if (i == 0) is_active = stretch_enabled_;
        else if (i == 1) is_active = invert_enabled_;
        else if (i == 2) is_active = auto_stretch_;
        else if (i == 3) is_active = log_scale_;

        QColor bg = is_hovered ? btnHoverBg : btnBaseBg;
        QColor border = is_active ? btnActiveBorder : btnIdleBorder;
        if (i == 0 && stretch_enabled_) {
            border = iconSuccess;
        }
        p.fillRect(br, bg);
        p.setPen(QPen(border, is_active ? 1.3 : 1.0));
        p.drawRect(br);

        const QPointF c = br.center();
        if (i == 0) {
            // Power / Stretch Enable icon: Circle with vertical bar
            const QColor pCol = stretch_enabled_ ? iconSuccess : iconMuted;
            p.setPen(QPen(pCol, 1.8));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(c, 5.5, 5.5);
            p.drawLine(QPointF(c.x(), c.y() - 3.5), QPointF(c.x(), c.y() + 3.5));
        } else if (i == 1) {
            // Invert icon: Half-filled circle
            const QColor iCol = invert_enabled_ ? iconWarn : iconIdle;
            p.setPen(QPen(iCol, 1.4));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(c, 5.5, 5.5);
            QPainterPath halfPath;
            halfPath.moveTo(c.x(), c.y() - 5.5);
            halfPath.arcTo(QRectF(c.x() - 5.5, c.y() - 5.5, 11.0, 11.0), 90.0, 180.0);
            halfPath.closeSubpath();
            p.fillPath(halfPath, iCol);
        } else if (i == 2) {
            // Auto-Stretch Lightning icon
            const QColor aCol = auto_stretch_ ? iconWarn : iconIdle;
            QPainterPath bolt;
            bolt.moveTo(c.x() + 1.0, c.y() - 6.0);
            bolt.lineTo(c.x() - 4.0, c.y() + 0.5);
            bolt.lineTo(c.x() + 0.2, c.y() + 0.5);
            bolt.lineTo(c.x() - 1.2, c.y() + 6.0);
            bolt.lineTo(c.x() + 4.0, c.y() - 0.5);
            bolt.lineTo(c.x() - 0.2, c.y() - 0.5);
            bolt.closeSubpath();
            p.setPen(QPen(aCol, 1.2));
            p.setBrush(auto_stretch_ ? aCol : Qt::NoBrush);
            p.drawPath(bolt);
        } else if (i == 3) {
            // Log Scale / Padlock icon
            const QColor lCol = log_scale_ ? iconInfo : iconMuted;
            p.setPen(QPen(lCol, 1.4));
            p.setBrush(Qt::NoBrush);
            QRectF body(c.x() - 4.5, c.y() - 0.5, 9.0, 6.5);
            p.drawRoundedRect(body, 1.0, 1.0);
            p.drawArc(QRectF(c.x() - 3.0, c.y() - 5.5, 6.0, 6.0), 0, 180 * 16);
            p.drawPoint(QPointF(c.x(), c.y() + 2.5));
        } else if (i == 4) {
            // Reset circular arrow icon
            p.setPen(QPen(iconIdle, 1.6));
            p.setBrush(Qt::NoBrush);
            p.drawArc(QRectF(c.x() - 5.0, c.y() - 5.0, 10.0, 10.0), 45 * 16, 270 * 16);
            QPainterPath arrow;
            arrow.moveTo(c.x() - 3.5, c.y() - 4.0);
            arrow.lineTo(c.x() - 6.0, c.y() - 1.0);
            arrow.lineTo(c.x() - 1.5, c.y() - 1.0);
            arrow.closeSubpath();
            p.fillPath(arrow, iconIdle);
        } else if (i == 5) {
            // Save / Quick Capture floppy disk icon
            const QColor sCol = iconInfo;
            p.setPen(QPen(sCol, 1.3));
            p.setBrush(Qt::NoBrush);
            QRectF disk(c.x() - 5.0, c.y() - 5.0, 10.0, 10.0);
            p.drawRoundedRect(disk, 1.2, 1.2);
            p.drawRect(QRectF(c.x() - 3.0, c.y() - 5.0, 5.5, 3.5));
            p.fillRect(QRectF(c.x() - 3.2, c.y() + 0.5, 6.4, 4.2), sCol);
        }
    }

    p.setClipping(false);
    p.setPen(QPen(QColor(colors.border), 1.0));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(frameRect, 4.0, 4.0);
}

} // namespace sabit::ui
