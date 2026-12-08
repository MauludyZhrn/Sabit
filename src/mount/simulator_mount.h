#ifndef SABIT_MOUNT_SIMULATOR_MOUNT_H
#define SABIT_MOUNT_SIMULATOR_MOUNT_H

#include "src/mount/imount.h"
#include <atomic>
#include <mutex>
#include <thread>

namespace sabit::mount {

class SimulatorMount : public IMount {
public:
    SimulatorMount();
    ~SimulatorMount() override;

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

private:
    void simulation_loop();

    mutable std::mutex mutex_;
    astro::Site site_{};
    MountCapabilities caps_{};
    MountTelemetry telemetry_{};

    std::atomic<bool> connected_{false};
    std::atomic<bool> running_{false};
    std::thread sim_thread_;

    // Slew target state (protected by mutex_)
    bool slew_active_{false};
    bool slew_is_equatorial_{false};
    double target_alt_deg_{0.0};
    double target_az_deg_{0.0};
    double target_ra_hours_{0.0};
    double target_dec_deg_{0.0};
};

} // namespace sabit::mount

#endif // SABIT_MOUNT_SIMULATOR_MOUNT_H
