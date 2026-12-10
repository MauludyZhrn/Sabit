#ifndef SABIT_UI_HISTOGRAM_WIDGET_H
#define SABIT_UI_HISTOGRAM_WIDGET_H

#include <QWidget>
#include <array>
#include <vector>
#include <cstdint>

namespace sabit::ui {

class HistogramWidget : public QWidget {
    Q_OBJECT
public:
    explicit HistogramWidget(QWidget* parent = nullptr);
    ~HistogramWidget() override = default;

    void update_histogram(const std::vector<uint32_t>& bins_256);
    void update_histogram_rgb(const std::vector<uint32_t>& bins_r,
                              const std::vector<uint32_t>& bins_g,
                              const std::vector<uint32_t>& bins_b,
                              const std::vector<uint32_t>& bins_lum = {},
                              bool is_color = true);
    void set_rgb_telemetry(const std::array<float, 3>& peak_pct,
                           const std::array<float, 3>& clip_pct,
                           bool unlinked_active,
                           const std::array<float, 3>& black_rgb,
                           const std::array<float, 3>& white_rgb);
    void set_stretch_points(double black_pt, double white_pt);
    void set_stretch_state(double black_pt, double white_pt, double gamma, bool enabled);
    void set_auto_stretch_active(bool active);
    void set_invert_active(bool active);
    void toggle_peak_zoom();
    void reset_zoom();
    [[nodiscard]] bool is_peak_zoom_active() const noexcept { return peak_zoom_; }
    void clear();

signals:
    void stretch_changed(double black_pt, double white_pt, double gamma);
    void stretch_enabled_toggled(bool enabled);
    void auto_stretch_toggled(bool enabled);
    void invert_toggled(bool enabled);
    void reset_stretch_requested();
    void save_requested();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    enum class DragHandle { None, Black, MidGamma, White };

    QRectF plot_rect() const;
    QRectF button_rect(int index) const;
    int hit_test_button(const QPointF& pos) const;
    DragHandle hit_test_handle(const QPointF& pos) const;
    double value_to_plot_x(double norm_val, const QRectF& pr) const;
    double plot_x_to_value(double px, const QRectF& pr) const;

    std::vector<uint32_t> bins_;
    std::vector<uint32_t> bins_r_;
    std::vector<uint32_t> bins_g_;
    std::vector<uint32_t> bins_b_;

    double black_pt_{0.0};
    double white_pt_{1.0};
    double gamma_{1.0};
    double view_min_{0.0};
    double view_max_{1.0};
    bool peak_zoom_{false};
    bool stretch_enabled_{true};
    bool auto_stretch_{false};
    bool invert_enabled_{false};
    bool log_scale_{true};
    bool is_color_{false};
    bool unlinked_active_{false};
    std::array<float, 3> peak_pct_{0.0f, 0.0f, 0.0f};
    std::array<float, 3> clip_pct_{0.0f, 0.0f, 0.0f};
    std::array<float, 3> black_rgb_{0.0f, 0.0f, 0.0f};
    std::array<float, 3> white_rgb_{1.0f, 1.0f, 1.0f};

    DragHandle active_drag_{DragHandle::None};
    int hovered_btn_{-1};
};

} // namespace sabit::ui

#endif // SABIT_UI_HISTOGRAM_WIDGET_H
