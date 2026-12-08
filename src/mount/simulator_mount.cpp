#include "src/mount/simulator_mount.h"
#include "src/astro/ephemeris.h"
#include "src/core/logger.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace sabit::mount {

namespace {

double normalize_az_360(double az) {
    az = std::fmod(az, 360.0);
    if (az < 0.0) az += 360.0;
    return az;
}

double shortest_az_delta(double from_az, double to_az) {
    double d = normalize_az_360(to_az) - normalize_az_360(from_az);
    if (d > 180.0) d -= 360.0;
    if (d < -180.0) d += 360.0;
    return d;
}

} // namespace

SimulatorMount::SimulatorMount() = default;

SimulatorMount::~SimulatorMount() {
    disconnect();
}

std::vector<MountId> SimulatorMount::enumerate_mounts() {
    return {
        MountId{
            .driver = "sim",
            .id = "sabit_virtual_mount",
            .name = "Sabit Virtual Telescope Mount (Simulator)"
        }
    };
}

core::Result<MountCapabilities> SimulatorMount::connect(const MountId& id, const astro::Site& site) {
    disconnect();

    const bool st4_only_mode = (id.id == "st4_only_test");

    {
        std::lock_guard<std::mutex> lock(mutex_);
        site_ = site;
        slew_active_ = false;

        caps_ = MountCapabilities{};
        caps_.driver_version = "1.2.0-sim";

        telemetry_ = MountTelemetry{};
        telemetry_.connected = true;
        telemetry_.driver_id = id.id.empty() ? "sabit_virtual_mount" : id.id;
        telemetry_.updated_utc = core::Clock::now_utc();
        telemetry_.updated_steady = std::chrono::steady_clock::now();

        if (st4_only_mode) {
            caps_.driver_name = "ST4 Pulse-Guide Relay (No Pointing)";
            caps_.description = "Simulated ST4-only guide interface without absolute encoders";
            caps_.can_pulse_guide = true;
            caps_.has_alt_az_readback = false;
            caps_.has_ra_dec_readback = false;
            caps_.is_st4_or_guider_only = true;

            telemetry_.mount_name = caps_.driver_name;
            telemetry_.valid_coords = false;
            telemetry_.is_st4_or_guider_only = true;
            telemetry_.status_message = "ST4-Only: No absolute Alt/Az encoders (use ASCOM Telescope or PlateSolve)";
        } else {
            caps_.driver_name = id.name.empty() ? "Sabit Virtual Telescope Mount (Simulator)" : id.name;
            caps_.description = "Simulated GoTo Alt-Az/Equatorial telescope mount for hilal workflow verification";
            caps_.can_slew = true;
            caps_.can_slew_async = true;
            caps_.can_slew_alt_az = true;
            caps_.can_slew_alt_az_async = true;
            caps_.can_sync = true;
            caps_.can_sync_alt_az = true;
            caps_.can_park = true;
            caps_.can_unpark = true;
            caps_.can_set_tracking = true;
            caps_.can_pulse_guide = true;
            caps_.has_alt_az_readback = true;
            caps_.has_ra_dec_readback = true;
            caps_.is_st4_or_guider_only = false;

            // Initialize pointed near the live topocentric Moon (+0.02 deg / ~1.2 arcmin realistic offset)
            auto phen = astro::EphemerisCalculator::compute_phenomena(site_, telemetry_.updated_utc);
            telemetry_.mount_name = caps_.driver_name;
            telemetry_.altitude_deg = std::clamp(phen.moon.altitude_deg + 0.015, -89.0, 89.0);
            telemetry_.azimuth_deg = normalize_az_360(phen.moon.azimuth_deg + 0.015);
            telemetry_.ra_hours = phen.moon.ra_hours;
            telemetry_.dec_deg = phen.moon.dec_deg;
            telemetry_.tracking = true;
            telemetry_.slewing = false;
            telemetry_.at_park = false;
            telemetry_.valid_coords = true;
            telemetry_.is_st4_or_guider_only = false;
            telemetry_.status_message = "Tracking (Simulator)";
        }
    }

    MountCapabilities caps_snap;
    std::string drv_id;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        caps_snap = caps_;
        drv_id = telemetry_.driver_id;
    }

    connected_.store(true);
    running_.store(true);
    sim_thread_ = std::thread(&SimulatorMount::simulation_loop, this);

    SABIT_LOG_INFO("[Mount] Connected: ", caps_snap.driver_name, " (sim:", drv_id, ")");
    return core::Result<MountCapabilities>::ok(caps_snap);
}

void SimulatorMount::disconnect() {
    running_.store(false);
    if (sim_thread_.joinable()) {
        sim_thread_.join();
    }
    connected_.store(false);
    std::lock_guard<std::mutex> lock(mutex_);
    telemetry_.connected = false;
    telemetry_.slewing = false;
    telemetry_.valid_coords = false;
    slew_active_ = false;
    telemetry_.status_message = "Disconnected";
}

bool SimulatorMount::is_connected() const {
    return connected_.load();
}

MountCapabilities SimulatorMount::capabilities() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return caps_;
}

MountTelemetry SimulatorMount::telemetry() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return telemetry_;
}

void SimulatorMount::update_observer_site(const astro::Site& site) {
    std::lock_guard<std::mutex> lock(mutex_);
    site_ = site;
}

core::Result<void> SimulatorMount::slew_to_alt_az(double alt_deg, double az_deg) {
    if (!connected_.load()) {
        return core::Result<void>::err(core::ErrorCode::InvalidState, "Mount is not connected");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (caps_.is_st4_or_guider_only || !caps_.can_slew_alt_az) {
        return core::Result<void>::err(core::ErrorCode::Unsupported, "Mount does not support Alt/Az GoTo slewing (ST4-only)");
    }
    if (telemetry_.at_park) {
        telemetry_.at_park = false;
    }
    target_alt_deg_ = std::clamp(alt_deg, -90.0, 90.0);
    target_az_deg_ = normalize_az_360(az_deg);
    slew_is_equatorial_ = false;
    slew_active_ = true;
    telemetry_.slewing = true;
    telemetry_.status_message = "Slewing (Alt/Az)...";
    return core::Result<void>::ok();
}

core::Result<void> SimulatorMount::slew_to_equatorial(double ra_hours, double dec_deg) {
    if (!connected_.load()) {
        return core::Result<void>::err(core::ErrorCode::InvalidState, "Mount is not connected");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (caps_.is_st4_or_guider_only || !caps_.can_slew) {
        return core::Result<void>::err(core::ErrorCode::Unsupported, "Mount does not support Equatorial GoTo slewing");
    }
    if (telemetry_.at_park) {
        telemetry_.at_park = false;
    }
    target_ra_hours_ = std::fmod(ra_hours + 24.0, 24.0);
    target_dec_deg_ = std::clamp(dec_deg, -90.0, 90.0);

    double alt = 0.0, az = 0.0;
    astro::EphemerisCalculator::equatorial_to_horizontal(
        site_, core::Clock::now_utc(), target_ra_hours_ * 15.0, target_dec_deg_, alt, az);
    target_alt_deg_ = alt;
    target_az_deg_ = az;
    slew_is_equatorial_ = true;
    slew_active_ = true;
    telemetry_.slewing = true;
    telemetry_.status_message = "Slewing (RA/Dec)...";
    return core::Result<void>::ok();
}

core::Result<void> SimulatorMount::sync_to_alt_az(double alt_deg, double az_deg) {
    if (!connected_.load()) {
        return core::Result<void>::err(core::ErrorCode::InvalidState, "Mount is not connected");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (caps_.is_st4_or_guider_only || !caps_.can_sync_alt_az) {
        return core::Result<void>::err(core::ErrorCode::Unsupported, "Mount does not support Alt/Az Sync");
    }
    slew_active_ = false;
    telemetry_.slewing = false;
    telemetry_.altitude_deg = std::clamp(alt_deg, -90.0, 90.0);
    telemetry_.azimuth_deg = normalize_az_360(az_deg);
    telemetry_.updated_utc = core::Clock::now_utc();
    telemetry_.updated_steady = std::chrono::steady_clock::now();
    telemetry_.status_message = "Synced (Alt/Az)";
    return core::Result<void>::ok();
}

core::Result<void> SimulatorMount::sync_to_equatorial(double ra_hours, double dec_deg) {
    if (!connected_.load()) {
        return core::Result<void>::err(core::ErrorCode::InvalidState, "Mount is not connected");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (caps_.is_st4_or_guider_only || !caps_.can_sync) {
        return core::Result<void>::err(core::ErrorCode::Unsupported, "Mount does not support Equatorial Sync");
    }
    slew_active_ = false;
    telemetry_.slewing = false;
    telemetry_.ra_hours = std::fmod(ra_hours + 24.0, 24.0);
    telemetry_.dec_deg = std::clamp(dec_deg, -90.0, 90.0);
    auto now = core::Clock::now_utc();
    astro::EphemerisCalculator::equatorial_to_horizontal(
        site_, now, telemetry_.ra_hours * 15.0, telemetry_.dec_deg,
        telemetry_.altitude_deg, telemetry_.azimuth_deg);
    telemetry_.updated_utc = now;
    telemetry_.updated_steady = std::chrono::steady_clock::now();
    telemetry_.status_message = "Synced (RA/Dec)";
    return core::Result<void>::ok();
}

core::Result<void> SimulatorMount::abort_slew() {
    if (!connected_.load()) {
        return core::Result<void>::err(core::ErrorCode::InvalidState, "Mount is not connected");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    slew_active_ = false;
    telemetry_.slewing = false;
    telemetry_.status_message = telemetry_.tracking ? "Aborted (Tracking)" : "Aborted (Idle)";
    return core::Result<void>::ok();
}

core::Result<void> SimulatorMount::set_tracking(bool enabled) {
    if (!connected_.load()) {
        return core::Result<void>::err(core::ErrorCode::InvalidState, "Mount is not connected");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (caps_.is_st4_or_guider_only) {
        return core::Result<void>::err(core::ErrorCode::Unsupported, "ST4-only mount cannot toggle ASCOM tracking");
    }
    telemetry_.tracking = enabled;
    if (!slew_active_) {
        telemetry_.status_message = enabled ? "Tracking (Simulator)" : "Idle (Tracking Off)";
    }
    return core::Result<void>::ok();
}

core::Result<void> SimulatorMount::set_park(bool park) {
    if (!connected_.load()) {
        return core::Result<void>::err(core::ErrorCode::InvalidState, "Mount is not connected");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (caps_.is_st4_or_guider_only) {
        return core::Result<void>::err(core::ErrorCode::Unsupported, "ST4-only mount does not support Park");
    }
    telemetry_.at_park = park;
    if (park) {
        slew_active_ = false;
        telemetry_.slewing = false;
        telemetry_.tracking = false;
        telemetry_.altitude_deg = 0.0;
        telemetry_.azimuth_deg = 0.0;
        telemetry_.status_message = "Parked";
    } else {
        telemetry_.status_message = "Unparked";
    }
    return core::Result<void>::ok();
}

void SimulatorMount::simulation_loop() {
    while (running_.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        if (!running_.load()) break;

        std::lock_guard<std::mutex> lock(mutex_);
        const auto now_utc = core::Clock::now_utc();
        const auto now_steady = std::chrono::steady_clock::now();
        telemetry_.updated_utc = now_utc;
        telemetry_.updated_steady = now_steady;

        if (caps_.is_st4_or_guider_only) {
            continue;
        }

        if (slew_active_) {
            const double d_alt = target_alt_deg_ - telemetry_.altitude_deg;
            const double d_az = shortest_az_delta(telemetry_.azimuth_deg, target_az_deg_);
            const double max_step = 4.5; // deg per 80ms (~56 deg/s smooth fast sim slew)

            if (std::abs(d_alt) <= 0.01 && std::abs(d_az) <= 0.01) {
                telemetry_.altitude_deg = target_alt_deg_;
                telemetry_.azimuth_deg = target_az_deg_;
                if (slew_is_equatorial_) {
                    telemetry_.ra_hours = target_ra_hours_;
                    telemetry_.dec_deg = target_dec_deg_;
                }
                slew_active_ = false;
                telemetry_.slewing = false;
                telemetry_.status_message = telemetry_.tracking ? "Tracking (On Target)" : "On Target (Idle)";
            } else {
                telemetry_.altitude_deg += std::clamp(d_alt, -max_step, max_step);
                telemetry_.azimuth_deg = normalize_az_360(telemetry_.azimuth_deg + std::clamp(d_az, -max_step, max_step));
            }
        }
    }
}

} // namespace sabit::mount
