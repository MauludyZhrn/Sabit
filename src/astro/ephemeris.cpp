#include "src/astro/ephemeris.h"
#include <cmath>
#include <algorithm>
#include <mutex>
#include <iomanip>
#include <sstream>

namespace sabit::astro {

static constexpr double kPi = 3.14159265358979323846;
static constexpr double kDegToRad = kPi / 180.0;
static constexpr double kRadToDeg = 180.0 / kPi;
static constexpr double kAuInKm = 149597870.7;
// Dynamical Time offset Delta-T = TT - UT (~69.2 s for 2025-2027)
static constexpr double kDeltaTDays = 69.2 / 86400.0;

static inline double julian_centuries_tt(double jd_ut) {
    return ((jd_ut + kDeltaTDays) - 2451545.0) / 36525.0;
}

static inline double normalize_deg(double d) {
    d = std::fmod(d, 360.0);
    if (d < 0.0) d += 360.0;
    return d;
}

static inline double normalize_rad(double r) {
    r = std::fmod(r, 2.0 * kPi);
    if (r < 0.0) r += 2.0 * kPi;
    return r;
}

double EphemerisCalculator::to_julian_day(core::Clock::TimePoint tp) {
    auto duration = tp.time_since_epoch();
    auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(duration).count();
    return 2440587.5 + (static_cast<double>(millis) / 86400000.0);
}

core::Clock::TimePoint EphemerisCalculator::from_julian_day(double jd) {
    auto millis = static_cast<int64_t>((jd - 2440587.5) * 86400000.0 + 0.5);
    return core::Clock::TimePoint(std::chrono::milliseconds(millis));
}

double EphemerisCalculator::atmospheric_refraction(double true_alt_deg, double pressure_mbar, double temp_c) {
    if (true_alt_deg < -5.0) return 0.0;
    // Saemundsson / Bennett formula for true to apparent altitude
    double h = std::max(-2.0, true_alt_deg);
    double r_arcmin = 1.02 / std::tan((h + 10.3 / (h + 5.11)) * kDegToRad);
    double p_corr = pressure_mbar / 1010.0;
    double t_corr = 283.0 / (273.0 + temp_c);
    return (r_arcmin * p_corr * t_corr) / 60.0; // in degrees
}

void EphemerisCalculator::solar_coords_geocentric(double T, double& ra_rad, double& dec_rad, double& dist_au, double& ecl_lon_deg) {
    // Meeus Chapter 25
    double L0 = normalize_deg(280.46646 + 36000.76983 * T + 0.0003032 * T * T);
    double M = normalize_deg(357.52911 + 35999.05029 * T - 0.0001537 * T * T);
    double e = 0.016708634 - 0.000042037 * T - 0.0000001267 * T * T;

    double M_rad = M * kDegToRad;
    double C = (1.914602 - 0.004817 * T - 0.000014 * T * T) * std::sin(M_rad)
             + (0.019993 - 0.000101 * T) * std::sin(2.0 * M_rad)
             + 0.000289 * std::sin(3.0 * M_rad);

    double sun_true_lon = L0 + C;
    double v = M + C;
    dist_au = (1.000001018 * (1.0 - e * e)) / (1.0 + e * std::cos(v * kDegToRad));

    // Apparent longitude corrected for nutation & aberration
    double omega = 125.04 - 1934.136 * T;
    double lambda = sun_true_lon - 0.00569 - 0.00478 * std::sin(omega * kDegToRad);
    ecl_lon_deg = normalize_deg(lambda);

    // Obliquity of ecliptic
    double eps0 = 23.439291 - 0.0130042 * T - 1.64e-7 * T * T + 5.04e-7 * T * T * T;
    double eps = eps0 + 0.00256 * std::cos(omega * kDegToRad);

    double lambda_rad = lambda * kDegToRad;
    double eps_rad = eps * kDegToRad;

    ra_rad = normalize_rad(std::atan2(std::cos(eps_rad) * std::sin(lambda_rad), std::cos(lambda_rad)));
    dec_rad = std::asin(std::sin(eps_rad) * std::sin(lambda_rad));
}

void EphemerisCalculator::lunar_coords_geocentric(double T, double& ra_rad, double& dec_rad, double& dist_km, double& ecl_lon_deg, double& hp_deg) {
    // Meeus Chapter 47
    double Lp = normalize_deg(218.3164477 + 481267.88123421 * T);
    double D  = normalize_deg(297.8501921 + 445267.1114034 * T);
    double M  = normalize_deg(357.5291092 + 35999.0502909 * T);
    double Mp = normalize_deg(134.9633964 + 477198.8675055 * T);
    double F  = normalize_deg(93.2720950 + 483202.0175233 * T);

    double D_r  = D * kDegToRad;
    double M_r  = M * kDegToRad;
    double Mp_r = Mp * kDegToRad;
    double F_r  = F * kDegToRad;

    // Periodic terms for longitude (Sigma l)
    double sl = 6.288774 * std::sin(Mp_r)
              + 1.274027 * std::sin(2.0 * D_r - Mp_r)
              + 0.658314 * std::sin(2.0 * D_r)
              + 0.213618 * std::sin(2.0 * Mp_r)
              - 0.185116 * std::sin(M_r)
              - 0.114332 * std::sin(2.0 * F_r)
              + 0.058793 * std::sin(2.0 * D_r - 2.0 * Mp_r)
              + 0.057066 * std::sin(2.0 * D_r - M_r - Mp_r)
              + 0.053322 * std::sin(2.0 * D_r + Mp_r)
              + 0.045758 * std::sin(2.0 * D_r - M_r)
              - 0.040923 * std::sin(M_r - Mp_r)
              - 0.034720 * std::sin(D_r)
              - 0.030383 * std::sin(M_r + Mp_r)
              + 0.015327 * std::sin(2.0 * D_r - 2.0 * F_r)
              - 0.012528 * std::sin(2.0 * F_r + Mp_r)
              + 0.010980 * std::sin(2.0 * F_r - Mp_r);

    // Periodic terms for latitude (Sigma b)
    double sb = 5.128122 * std::sin(F_r)
              + 0.280602 * std::sin(Mp_r + F_r)
              + 0.277693 * std::sin(Mp_r - F_r)
              + 0.173237 * std::sin(2.0 * D_r - F_r)
              + 0.055413 * std::sin(2.0 * D_r - Mp_r + F_r)
              + 0.046271 * std::sin(2.0 * D_r - Mp_r - F_r)
              + 0.032573 * std::sin(2.0 * D_r + F_r)
              + 0.017198 * std::sin(2.0 * Mp_r + F_r);

    // Periodic terms for distance in km
    double sr = -20954.2 * std::cos(Mp_r)
              - 3699.1 * std::cos(2.0 * D_r - Mp_r)
              - 2955.9 * std::cos(2.0 * D_r)
              - 569.9 * std::cos(2.0 * Mp_r)
              + 246.2 * std::cos(2.0 * D_r - 2.0 * Mp_r)
              - 152.1 * std::cos(2.0 * D_r - M_r - Mp_r)
              - 170.7 * std::cos(2.0 * D_r + Mp_r)
              - 204.6 * std::cos(2.0 * D_r - M_r)
              - 129.6 * std::cos(M_r - Mp_r)
              + 108.7 * std::cos(D_r);

    dist_km = 385000.56 + sr;
    double lambda = normalize_deg(Lp + sl);
    double beta = sb;
    ecl_lon_deg = lambda;

    hp_deg = std::asin(6378.137 / dist_km) * kRadToDeg;

    double eps0 = 23.439291 - 0.0130042 * T;
    double eps_rad = eps0 * kDegToRad;
    double lam_rad = lambda * kDegToRad;
    double bet_rad = beta * kDegToRad;

    double sin_dec = std::sin(bet_rad) * std::cos(eps_rad) + std::cos(bet_rad) * std::sin(eps_rad) * std::sin(lam_rad);
    dec_rad = std::asin(sin_dec);

    double y = std::sin(lam_rad) * std::cos(eps_rad) - std::tan(bet_rad) * std::sin(eps_rad);
    double x = std::cos(lam_rad);
    ra_rad = normalize_rad(std::atan2(y, x));
}

void EphemerisCalculator::to_topocentric(
    const Site& site,
    double jd,
    double ra_geo_rad,
    double dec_geo_rad,
    double dist_km,
    double hp_deg,
    BodyPosition& out_pos
) {
    // Greenwich Mean Sidereal Time
    double T = (jd - 2451545.0) / 36525.0;
    double theta0 = 280.46061837 + 360.98564736629 * (jd - 2451545.0) + 0.000387933 * T * T - (T * T * T) / 38710000.0;
    theta0 = normalize_deg(theta0);

    // Local Sidereal Time
    double lst_deg = normalize_deg(theta0 + site.longitude);
    double lst_rad = lst_deg * kDegToRad;

    // Hour angle
    double H_geo_rad = normalize_rad(lst_rad - ra_geo_rad);

    // Observer geocentric coords
    double phi_rad = site.latitude * kDegToRad;
    double u = std::atan(0.99664719 * std::tan(phi_rad));
    double rho_sin_phi = 0.99664719 * std::sin(u) + (site.elevation_m / 6378140.0) * std::sin(phi_rad);
    double rho_cos_phi = std::cos(u) + (site.elevation_m / 6378140.0) * std::cos(phi_rad);

    // Horizontal parallax
    double pi_rad = hp_deg * kDegToRad;

    // Parallax correction in RA and Dec
    double delta_ra = std::atan2(
        -rho_cos_phi * std::sin(pi_rad) * std::sin(H_geo_rad),
        std::cos(dec_geo_rad) - rho_cos_phi * std::sin(pi_rad) * std::cos(H_geo_rad)
    );

    double ra_topo_rad = normalize_rad(ra_geo_rad + delta_ra);
    double H_topo_rad = normalize_rad(H_geo_rad - delta_ra);

    double tan_dec_topo = ((std::sin(dec_geo_rad) - rho_sin_phi * std::sin(pi_rad)) * std::cos(delta_ra)) /
                          (std::cos(dec_geo_rad) - rho_cos_phi * std::sin(pi_rad) * std::cos(H_geo_rad));
    double dec_topo_rad = std::atan(tan_dec_topo);

    // Altitude and Azimuth
    double sin_h = std::sin(phi_rad) * std::sin(dec_topo_rad) +
                   std::cos(phi_rad) * std::cos(dec_topo_rad) * std::cos(H_topo_rad);
    sin_h = std::clamp(sin_h, -1.0, 1.0);
    double h_geom_rad = std::asin(sin_h);
    double h_geom_deg = h_geom_rad * kRadToDeg;

    double y_az = std::sin(H_topo_rad);
    double x_az = std::cos(H_topo_rad) * std::sin(phi_rad) - std::tan(dec_topo_rad) * std::cos(phi_rad);
    double az_rad = normalize_rad(std::atan2(y_az, x_az) + kPi); // 0 = North

    out_pos.geometric_alt_deg = h_geom_deg;
    out_pos.azimuth_deg = az_rad * kRadToDeg;
    out_pos.ra_hours = (ra_topo_rad * kRadToDeg) / 15.0;
    out_pos.dec_deg = dec_topo_rad * kRadToDeg;
    out_pos.distance_km = dist_km;
    out_pos.parallax_deg = hp_deg;

    // Semidiameter: Moon ~ 358473400 / dist_km arcsec
    out_pos.semidiameter_arcmin = (358473.4 / dist_km) * (60.0 / 3600.0);

    if (site.refraction) {
        double refr = atmospheric_refraction(h_geom_deg);
        out_pos.altitude_deg = h_geom_deg + refr;
    } else {
        out_pos.altitude_deg = h_geom_deg;
    }
}

MoonPhenomena EphemerisCalculator::compute_phenomena(const Site& site, core::Clock::TimePoint tp) {
    double jd = to_julian_day(tp);
    double T = julian_centuries_tt(jd);

    double sun_ra, sun_dec, sun_dist_au, sun_ecl_lon;
    solar_coords_geocentric(T, sun_ra, sun_dec, sun_dist_au, sun_ecl_lon);

    double moon_ra, moon_dec, moon_dist_km, moon_ecl_lon, moon_hp;
    lunar_coords_geocentric(T, moon_ra, moon_dec, moon_dist_km, moon_ecl_lon, moon_hp);

    MoonPhenomena p;
    p.timestamp_utc = tp;

    // Sun parallax is negligible (~8.79 arcsec)
    double sun_hp = (8.794 / 3600.0);
    to_topocentric(site, jd, sun_ra, sun_dec, sun_dist_au * kAuInKm, sun_hp, p.sun);
    p.sun.semidiameter_arcmin = 16.0;

    to_topocentric(site, jd, moon_ra, moon_dec, moon_dist_km, moon_hp, p.moon);

    // Geocentric elongation
    double cos_geo_elong = std::sin(sun_dec) * std::sin(moon_dec) +
                           std::cos(sun_dec) * std::cos(moon_dec) * std::cos(sun_ra - moon_ra);
    p.geocentric_elongation_deg = std::acos(std::clamp(cos_geo_elong, -1.0, 1.0)) * kRadToDeg;

    // Topocentric elongation & ARCV computed from unrefracted topocentric geometric altitudes
    // (avoids ~0.33 deg horizon refraction bias in MABIMS / Odeh visibility criteria)
    double sun_alt_r = p.sun.geometric_alt_deg * kDegToRad;
    double sun_az_r = p.sun.azimuth_deg * kDegToRad;
    double moon_alt_r = p.moon.geometric_alt_deg * kDegToRad;
    double moon_az_r = p.moon.azimuth_deg * kDegToRad;

    double cos_topo_elong = std::sin(sun_alt_r) * std::sin(moon_alt_r) +
                            std::cos(sun_alt_r) * std::cos(moon_alt_r) * std::cos(sun_az_r - moon_az_r);
    p.elongation_deg = std::acos(std::clamp(cos_topo_elong, -1.0, 1.0)) * kRadToDeg;

    // Phase angle i and illumination fraction k
    double d_moon_au = moon_dist_km / kAuInKm;
    double elong_rad = p.elongation_deg * kDegToRad;
    double phase_r = std::atan2(sun_dist_au * std::sin(elong_rad), d_moon_au - sun_dist_au * std::cos(elong_rad));
    p.phase_angle_deg = phase_r * kRadToDeg;
    p.illumination_fraction = (1.0 + std::cos(phase_r)) * 0.5;

    // Crescent width W in arcminutes (Odeh criteria): W = semidiameter * (1 - cos(elongation))
    p.crescent_width_arcmin = p.moon.semidiameter_arcmin * (1.0 - std::cos(elong_rad));

    p.arcv_deg = p.moon.geometric_alt_deg - p.sun.geometric_alt_deg;
    p.daz_deg = std::abs(p.moon.azimuth_deg - p.sun.azimuth_deg);
    if (p.daz_deg > 180.0) p.daz_deg = 360.0 - p.daz_deg;

    // Find preceding ijtima (conjunction) to compute exact real-time moon age
    auto ijtima_tp = find_preceding_ijtima(tp);
    auto age_ms = std::chrono::duration_cast<std::chrono::milliseconds>(tp - ijtima_tp).count();
    p.moon_age_hours = static_cast<double>(age_ms) / 3600000.0;
    if (p.moon_age_hours < 0.0) {
        p.moon_age_hours = 0.0;
    }

    return p;
}

core::Clock::TimePoint EphemerisCalculator::find_preceding_ijtima(core::Clock::TimePoint tp) {
    double jd_now = to_julian_day(tp);

    // Cache the last computed synodic window [ijtima_jd, ijtima_jd + 28.5 days) so per-frame
    // compute_phenomena() skips 12 Newton-Raphson iterations in O(1) (PERF-005).
    static std::mutex g_ijtima_cache_mutex;
    static bool g_ijtima_cached = false;
    static double g_cached_ijtima_jd = 0.0;
    {
        std::lock_guard<std::mutex> lk(g_ijtima_cache_mutex);
        if (g_ijtima_cached && jd_now >= g_cached_ijtima_jd && (jd_now - g_cached_ijtima_jd) < 28.5) {
            return from_julian_day(g_cached_ijtima_jd);
        }
    }

    double T0 = julian_centuries_tt(jd_now);

    double s_ra0, s_dec0, s_dist0, s_lon0;
    solar_coords_geocentric(T0, s_ra0, s_dec0, s_dist0, s_lon0);

    double m_ra0, m_dec0, m_dist0, m_lon0, m_hp0;
    lunar_coords_geocentric(T0, m_ra0, m_dec0, m_dist0, m_lon0, m_hp0);

    // Synodic angle in [0, 360) since last conjunction
    double synodic_deg = normalize_deg(m_lon0 - s_lon0);
    double jd = jd_now - (synodic_deg / 12.190749);

    auto refine_conjunction = [&](double& jd_est) {
        for (int iter = 0; iter < 12; ++iter) {
            double T = julian_centuries_tt(jd_est);
            double s_ra, s_dec, s_dist, s_lon;
            solar_coords_geocentric(T, s_ra, s_dec, s_dist, s_lon);

            double m_ra, m_dec, m_dist, m_lon, m_hp;
            lunar_coords_geocentric(T, m_ra, m_dec, m_dist, m_lon, m_hp);

            double diff = m_lon - s_lon;
            while (diff > 180.0) diff -= 360.0;
            while (diff < -180.0) diff += 360.0;

            double dt_days = diff / 12.190749;
            jd_est -= dt_days;

            if (std::abs(dt_days) < (1.0 / 86400.0)) {
                break;
            }
        }
    };

    refine_conjunction(jd);
    if (jd > jd_now) {
        jd -= 29.53058886;
        refine_conjunction(jd);
    }

    {
        std::lock_guard<std::mutex> lk(g_ijtima_cache_mutex);
        g_cached_ijtima_jd = jd;
        g_ijtima_cached = true;
    }

    return from_julian_day(jd);
}

core::Clock::TimePoint EphemerisCalculator::find_ijtima(int year, int month, int day) {
    // Standard Gregorian JD at 12:00 UTC of that date
    double a = std::floor((14.0 - month) / 12.0);
    double y = year + 4800.0 - a;
    double m = month + 12.0 * a - 3.0;
    double jd = day + std::floor((153.0 * m + 2.0) / 5.0) + 365.0 * y + std::floor(y / 4.0)
              - std::floor(y / 100.0) + std::floor(y / 400.0) - 32045.0;

    // Newton-Raphson to find delta_lon == 0
    for (int iter = 0; iter < 12; ++iter) {
        double T = julian_centuries_tt(jd);
        double s_ra, s_dec, s_dist, s_lon;
        solar_coords_geocentric(T, s_ra, s_dec, s_dist, s_lon);

        double m_ra, m_dec, m_dist, m_lon, m_hp;
        lunar_coords_geocentric(T, m_ra, m_dec, m_dist, m_lon, m_hp);

        double diff = m_lon - s_lon;
        while (diff > 180.0) diff -= 360.0;
        while (diff < -180.0) diff += 360.0;

        // Relative speed of Moon vs Sun is ~12.19 deg/day
        double dt_days = diff / 12.190749;
        jd -= dt_days;

        if (std::abs(dt_days) < (1.0 / 86400.0)) { // accurate to 1 second
            break;
        }
    }

    return from_julian_day(jd);
}

core::Clock::TimePoint EphemerisCalculator::find_sunset(const Site& site, int year, int month, int day) {
    // Dip of horizon from elevation (arcmin): d = 1.76 * sqrt(h)
    double dip_deg = (1.76 * std::sqrt(std::max(0.0, site.elevation_m))) / 60.0;
    // Upper limb of Sun touches apparent horizon at geometric altitude:
    // -0.8333 deg (34' refraction + 16' semidiameter) - dip
    double h0_deg = -(0.8333 + dip_deg);

    // Initial estimate for 18:00 local time
    double approx_utc_hour = 18.0 - site.timezone_offset_hours;
    double a = std::floor((14.0 - month) / 12.0);
    double y = year + 4800.0 - a;
    double m = month + 12.0 * a - 3.0;
    double jd = day + std::floor((153.0 * m + 2.0) / 5.0) + 365.0 * y + std::floor(y / 4.0)
              - std::floor(y / 100.0) + std::floor(y / 400.0) - 32045.0 - 0.5 + (approx_utc_hour / 24.0);

    auto eval_sun_diff = [&](double jd_test) -> double {
        double T = julian_centuries_tt(jd_test);
        double s_ra, s_dec, s_dist, s_lon;
        solar_coords_geocentric(T, s_ra, s_dec, s_dist, s_lon);
        BodyPosition sun_pos;
        to_topocentric(site, jd_test, s_ra, s_dec, s_dist * kAuInKm, 8.794 / 3600.0, sun_pos);
        return sun_pos.geometric_alt_deg - h0_deg;
    };

    constexpr double kEps = 0.001; // ~1.44 minutes
    for (int iter = 0; iter < 12; ++iter) {
        double diff = eval_sun_diff(jd);
        double deriv = (eval_sun_diff(jd + kEps) - eval_sun_diff(jd - kEps)) / (2.0 * kEps);
        double step_days = 0.0;
        if (deriv < -10.0) {
            step_days = std::clamp(-diff / deriv, -0.15, 0.15);
        } else {
            double fallback_rate = std::max(60.0, 360.0 * std::cos(site.latitude * kDegToRad));
            step_days = std::clamp(diff / fallback_rate, -0.15, 0.15);
        }
        jd += step_days;
        if (std::abs(step_days) < (0.5 / 86400.0)) break;
    }

    return from_julian_day(jd);
}

core::Clock::TimePoint EphemerisCalculator::find_moonset_around_jd(const Site& site, double jd_sunset) {
    double dip_deg = (1.76 * std::sqrt(std::max(0.0, site.elevation_m))) / 60.0;

    // Evaluate (topocentric geometric altitude - setting threshold).
    // Note: to_topocentric() ALREADY subtracts lunar horizontal parallax, so the upper limb
    // setting criterion in topocentric geometric altitude is -(refraction + semidiameter + dip).
    auto eval_moon_diff = [&](double jd_test) -> double {
        double T = julian_centuries_tt(jd_test);
        double m_ra, m_dec, m_dist, m_lon, m_hp;
        EphemerisCalculator::lunar_coords_geocentric(T, m_ra, m_dec, m_dist, m_lon, m_hp);

        BodyPosition moon_pos;
        EphemerisCalculator::to_topocentric(site, jd_test, m_ra, m_dec, m_dist, m_hp, moon_pos);

        double h0_deg = -(0.5667 + 0.2725 * m_hp + dip_deg);
        return moon_pos.geometric_alt_deg - h0_deg;
    };

    // Scan a +/-12.5h window around sunset in 14.4-minute steps to bracket the downward
    // horizon crossing closest to sunset (guarantees convergence on the setting branch).
    constexpr double kScanStep = 0.01; // 14.4 min
    const double t_start = jd_sunset - 0.52;
    const double t_end = jd_sunset + 0.54;

    bool found_bracket = false;
    double best_lo = jd_sunset;
    double best_hi = jd_sunset + kScanStep;
    double best_dist = 1e9;

    double prev_t = t_start;
    double prev_f = eval_moon_diff(prev_t);
    for (double t = t_start + kScanStep; t <= t_end; t += kScanStep) {
        double cur_f = eval_moon_diff(t);
        if (prev_f >= 0.0 && cur_f < 0.0) {
            double mid = 0.5 * (prev_t + t);
            double dist = std::abs(mid - jd_sunset);
            if (!found_bracket || dist < best_dist) {
                found_bracket = true;
                best_lo = prev_t;
                best_hi = t;
                best_dist = dist;
            }
        }
        prev_t = t;
        prev_f = cur_f;
    }

    if (found_bracket) {
        double lo = best_lo;
        double hi = best_hi;
        for (int iter = 0; iter < 24; ++iter) {
            double mid = 0.5 * (lo + hi);
            if (eval_moon_diff(mid) >= 0.0) {
                lo = mid;
            } else {
                hi = mid;
            }
            if ((hi - lo) < (0.25 / 86400.0)) break;
        }
        return EphemerisCalculator::from_julian_day(0.5 * (lo + hi));
    }

    // Fallback for high-latitude circumpolar edge cases: damped numerical Newton-Raphson
    double jd = jd_sunset;
    constexpr double kEps = 0.001;
    for (int iter = 0; iter < 12; ++iter) {
        double diff = eval_moon_diff(jd);
        double deriv = (eval_moon_diff(jd + kEps) - eval_moon_diff(jd - kEps)) / (2.0 * kEps);
        if (deriv >= -10.0) break;
        double step = std::clamp(-diff / deriv, -0.15, 0.15);
        jd += step;
        if (std::abs(step) < (0.5 / 86400.0)) break;
    }
    return EphemerisCalculator::from_julian_day(jd);
}

core::Clock::TimePoint EphemerisCalculator::find_moonset(const Site& site, int year, int month, int day) {
    auto sunset_tp = find_sunset(site, year, month, day);
    return find_moonset_around_jd(site, to_julian_day(sunset_tp));
}

EphemerisTimes EphemerisCalculator::compute_times(const Site& site, int year, int month, int day) {
    EphemerisTimes t;
    t.sunset_utc = find_sunset(site, year, month, day);
    t.moonset_utc = find_moonset_around_jd(site, to_julian_day(t.sunset_utc));

    auto lag_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t.moonset_utc - t.sunset_utc).count();
    t.lag_time_minutes = static_cast<double>(lag_ms) / 60000.0;

    t.ijtima_utc = find_ijtima(year, month, day);
    return t;
}

EphemerisTimes EphemerisCalculator::compute_times(const Site& site, core::Clock::TimePoint tp) {
    auto local_tp = tp + std::chrono::minutes(static_cast<int>(std::round(site.timezone_offset_hours * 60.0)));
    std::time_t tt = std::chrono::system_clock::to_time_t(local_tp);
    std::tm local_tm{};
#if defined(_WIN32)
    gmtime_s(&local_tm, &tt);
#else
    gmtime_r(&tt, &local_tm);
#endif
    int year = local_tm.tm_year + 1900;
    int month = local_tm.tm_mon + 1;
    int day = local_tm.tm_mday;

    EphemerisTimes t;
    t.sunset_utc = find_sunset(site, year, month, day);
    t.moonset_utc = find_moonset_around_jd(site, to_julian_day(t.sunset_utc));
    auto lag_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t.moonset_utc - t.sunset_utc).count();
    t.lag_time_minutes = static_cast<double>(lag_ms) / 60000.0;
    t.ijtima_utc = find_preceding_ijtima(tp);
    return t;
}

void EphemerisCalculator::equatorial_to_horizontal(
    const Site& site,
    core::Clock::TimePoint tp,
    double ra_deg,
    double dec_deg,
    double& out_alt_deg,
    double& out_az_deg) {

    const double jd = to_julian_day(tp);
    const double T = (jd - 2451545.0) / 36525.0;
    double theta0 = 280.46061837 + 360.98564736629 * (jd - 2451545.0)
                    + 0.000387933 * T * T - (T * T * T) / 38710000.0;
    theta0 = normalize_deg(theta0);

    const double lst_deg = normalize_deg(theta0 + site.longitude);
    const double H_rad = normalize_rad((lst_deg - ra_deg) * kDegToRad);
    const double phi_rad = site.latitude * kDegToRad;
    const double dec_rad = dec_deg * kDegToRad;

    double sin_h = std::sin(phi_rad) * std::sin(dec_rad)
                   + std::cos(phi_rad) * std::cos(dec_rad) * std::cos(H_rad);
    sin_h = std::clamp(sin_h, -1.0, 1.0);
    const double h_geom_deg = std::asin(sin_h) * kRadToDeg;

    // Multiply (y_az, x_az) by cos(dec) >= 0 to stay numerically safe near poles (dec = +/-90 deg)
    const double y_az = std::sin(H_rad) * std::cos(dec_rad);
    const double x_az = std::cos(H_rad) * std::cos(dec_rad) * std::sin(phi_rad)
                        - std::sin(dec_rad) * std::cos(phi_rad);
    const double az_rad = normalize_rad(std::atan2(y_az, x_az) + kPi); // 0 = North, 90 = East

    out_az_deg = az_rad * kRadToDeg;
    if (site.refraction) {
        out_alt_deg = h_geom_deg + atmospheric_refraction(h_geom_deg);
    } else {
        out_alt_deg = h_geom_deg;
    }
}

double EphemerisCalculator::angular_separation_deg(
    double alt1_deg,
    double az1_deg,
    double alt2_deg,
    double az2_deg) {

    const double d_alt = (alt2_deg - alt1_deg) * kDegToRad;
    const double d_az = (az2_deg - az1_deg) * kDegToRad;
    const double a1 = alt1_deg * kDegToRad;
    const double a2 = alt2_deg * kDegToRad;

    const double s_alt = std::sin(d_alt * 0.5);
    const double s_az = std::sin(d_az * 0.5);
    double h = s_alt * s_alt + std::cos(a1) * std::cos(a2) * s_az * s_az;
    h = std::clamp(h, 0.0, 1.0);
    return 2.0 * std::asin(std::sqrt(h)) * kRadToDeg;
}

void EphemerisCalculator::project_pixel_to_alt_az(
    double cx_px,
    double cy_px,
    int img_width,
    int img_height,
    double center_alt_deg,
    double center_az_deg,
    double pixel_scale_arcsec,
    double position_angle_deg,
    double& out_alt_deg,
    double& out_az_deg,
    double* out_offset_x_arcmin,
    double* out_offset_y_arcmin) {

    const double dx_px = cx_px - (static_cast<double>(img_width) * 0.5);
    // Image Y grows downward, whereas Altitude grows upward on the sky
    const double dy_up_px = (static_cast<double>(img_height) * 0.5) - cy_px;

    const double pa_rad = position_angle_deg * kDegToRad;
    const double cos_pa = std::cos(pa_rad);
    const double sin_pa = std::sin(pa_rad);

    const double rx_px = dx_px * cos_pa - dy_up_px * sin_pa;
    const double ry_px = dx_px * sin_pa + dy_up_px * cos_pa;

    const double safe_scale = std::max(0.0, pixel_scale_arcsec);
    const double off_x_arcmin = (rx_px * safe_scale) / 60.0;
    const double off_y_arcmin = (ry_px * safe_scale) / 60.0;

    if (out_offset_x_arcmin) *out_offset_x_arcmin = off_x_arcmin;
    if (out_offset_y_arcmin) *out_offset_y_arcmin = off_y_arcmin;

    const double d_alt_deg = off_y_arcmin / 60.0;
    const double cos_alt = std::max(0.05, std::cos(center_alt_deg * kDegToRad));
    const double d_az_deg = (off_x_arcmin / 60.0) / cos_alt;

    out_alt_deg = std::clamp(center_alt_deg + d_alt_deg, -90.0, 90.0);
    out_az_deg = normalize_deg(center_az_deg + d_az_deg);
}

} // namespace sabit::astro
