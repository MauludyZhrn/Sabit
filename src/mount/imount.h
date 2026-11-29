#ifndef SABIT_MOUNT_IMOUNT_H
#define SABIT_MOUNT_IMOUNT_H

#include "src/astro/site.h"
#include "src/core/clock.h"
#include "src/core/result.h"

#include <chrono>
#include <string>
#include <vector>

namespace sabit::mount {

struct MountId {
    std::string driver; // "ascom" or "sim"
    std::string id;     // ASCOM ProgID (e.g. "EQMOD.Telescope") or simulator id
    std::string name;   // Friendly display name
};

struct MountCapabilities {
    std::string driver_name;
    std::string description;
    std::string driver_version;

    bool can_slew{false};
    bool can_slew_async{false};
    bool can_slew_alt_az{false};
    bool can_slew_alt_az_async{false};
    bool can_sync{false};
    bool can_sync_alt_az{false};
    bool can_park{false};
    bool can_unpark{false};
    bool can_set_tracking{false};
    bool can_pulse_guide{false};

    bool has_alt_az_readback{false};
    bool has_ra_dec_readback{false};
    bool is_st4_or_guider_only{false};

    [[nodiscard]] bool can_provide_pointing() const {
        return !is_st4_or_guider_only && (has_alt_az_readback || has_ra_dec_readback);
    }
};

struct MountTelemetry {
    bool connected{false};
    bool valid_coords{false};
    bool coords_from_equatorial{false};
    bool is_st4_or_guider_only{false};

    double altitude_deg{0.0};
    double azimuth_deg{0.0};
    double ra_hours{0.0};
    double dec_deg{0.0};

    bool tracking{false};
    bool slewing{false};
    bool at_park{false};

    std::string driver_id;
    std::string mount_name;
    std::string status_message;

    core::Clock::TimePoint updated_utc{};
    std::chrono::steady_clock::time_point updated_steady{};
};

class IMount {
public:
    virtual ~IMount() = default;

    virtual core::Result<MountCapabilities> connect(const MountId& id, const astro::Site& site) = 0;
    virtual void disconnect() = 0;

    [[nodiscard]] virtual bool is_connected() const = 0;
    [[nodiscard]] virtual MountCapabilities capabilities() const = 0;
    [[nodiscard]] virtual MountTelemetry telemetry() const = 0;

    virtual void update_observer_site(const astro::Site& site) = 0;

    virtual core::Result<void> slew_to_alt_az(double alt_deg, double az_deg) = 0;
    virtual core::Result<void> slew_to_equatorial(double ra_hours, double dec_deg) = 0;
    virtual core::Result<void> sync_to_alt_az(double alt_deg, double az_deg) = 0;
    virtual core::Result<void> sync_to_equatorial(double ra_hours, double dec_deg) = 0;
    virtual core::Result<void> abort_slew() = 0;
    virtual core::Result<void> set_tracking(bool enabled) = 0;
    virtual core::Result<void> set_park(bool park) = 0;
};

} // namespace sabit::mount

#endif // SABIT_MOUNT_IMOUNT_H
