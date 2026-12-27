#ifndef SABIT_MOUNT_ASCOM_MOUNT_H
#define SABIT_MOUNT_ASCOM_MOUNT_H

#include "src/mount/imount.h"

#include <atomic>
#include <future>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

namespace sabit::mount {

class AscomMount : public IMount {
public:
    AscomMount();
    ~AscomMount() override;

    core::Result<MountCapabilities> connect(const MountId& id, const astro::Site& site) override;
    void disconnect() override;

    [[nodiscard]] bool is_connected() const override;
    [[nodiscard]] MountCapabilities capabilities() const override;
    [[nodiscard]] MountTelemetry telemetry() const override;

    void update_observer_site(const astro::Site& site) override;

    core::Result<void> slew_to_alt_az(double alt_deg, double az_deg) override;
    core::Result<void> slew_to_equatorial(double ra_hours, double dec_deg) override;
    core::Result<void> sync_to_alt_az(double alt_deg, double az_deg) override;
    core::Result<void> sync_to_equatorial(double ra_hours, double dec_deg) override;
    core::Result<void> abort_slew() override;
    core::Result<void> set_tracking(bool enabled) override;
    core::Result<void> set_park(bool park) override;

    static std::vector<MountId> enumerate_mounts();
    static core::Result<void> show_driver_setup(const std::string& prog_id);

private:
    enum class CmdType {
        SlewAltAz,
        SlewEquatorial,
        SyncAltAz,
        SyncEquatorial,
        AbortSlew,
        SetTracking,
        SetPark,
        UpdateSite
    };

    struct Command {
        CmdType type{CmdType::AbortSlew};
        double arg1{0.0};
        double arg2{0.0};
        bool bool_arg{false};
        astro::Site site_arg{};
        std::shared_ptr<std::promise<core::Result<void>>> promise;
    };

    struct OpenCancelGate {
        std::mutex mtx;
        bool cancelled{false};
        bool attached{false};
    };

    core::Result<void> enqueue_command(Command cmd, int timeout_ms = 8000);
    void mount_worker_loop(
        std::shared_ptr<std::promise<core::Result<MountCapabilities>>> open_promise,
        std::shared_ptr<OpenCancelGate> cancel_gate,
        std::string pid_copy,
        std::string disp_name_copy,
        astro::Site site_copy);

    std::string prog_id_;
    std::string display_name_;
    astro::Site site_{};

    MountCapabilities caps_{};
    MountTelemetry telemetry_{};

    std::atomic<bool> worker_running_{false};
    std::atomic<bool> connected_{false};
    std::atomic<bool> counted_in_global_{false};
    std::atomic<bool> abort_requested_{false};
    std::thread worker_thread_;

    std::mutex cmd_mutex_;
    std::queue<Command> cmd_queue_;
    mutable std::mutex state_mutex_;
};

} // namespace sabit::mount

#endif // SABIT_MOUNT_ASCOM_MOUNT_H
