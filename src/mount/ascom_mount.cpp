#include "src/mount/ascom_mount.h"
#include "src/astro/ephemeris.h"
#include "src/core/clock.h"
#include "src/core/logger.h"

#include <windows.h>
#include <objbase.h>
#include <oleauto.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <set>

namespace sabit::mount {

namespace {

std::wstring utf8_to_wide(const std::string& str) {
    if (str.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, nullptr, 0);
    if (len <= 0) return {};
    std::wstring wstr(static_cast<size_t>(len - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, wstr.data(), len);
    return wstr;
}

std::string wide_to_utf8(const wchar_t* wstr) {
    if (!wstr || !*wstr) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), len, nullptr, nullptr);
    return out;
}

std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

void pump_sta_messages() {
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

HRESULT com_get_dispid(IDispatch* disp, const wchar_t* name, DISPID* out_id) {
    if (!disp || !name || !out_id) return E_INVALIDARG;
    LPOLESTR names[1] = {const_cast<LPOLESTR>(name)};
    return disp->GetIDsOfNames(IID_NULL, names, 1, LOCALE_USER_DEFAULT, out_id);
}

HRESULT com_get_property(IDispatch* disp, const wchar_t* name, VARIANT* out_result) {
    if (!disp || !out_result) return E_INVALIDARG;
    VariantInit(out_result);
    DISPID dispid = 0;
    HRESULT hr = com_get_dispid(disp, name, &dispid);
    if (FAILED(hr)) return hr;
    DISPPARAMS params = {nullptr, nullptr, 0, 0};
    return disp->Invoke(dispid, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_PROPERTYGET, &params, out_result, nullptr, nullptr);
}

HRESULT com_put_property(IDispatch* disp, const wchar_t* name, VARIANT val) {
    if (!disp) return E_INVALIDARG;
    DISPID dispid = 0;
    HRESULT hr = com_get_dispid(disp, name, &dispid);
    if (FAILED(hr)) return hr;

    DISPID propput_id = DISPID_PROPERTYPUT;
    DISPPARAMS params;
    params.rgvarg = &val;
    params.rgdispidNamedArgs = &propput_id;
    params.cArgs = 1;
    params.cNamedArgs = 1;
    return disp->Invoke(dispid, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_PROPERTYPUT, &params, nullptr, nullptr, nullptr);
}

bool com_try_get_bool(IDispatch* disp, const wchar_t* name, bool& out_val) {
    VARIANT v;
    if (SUCCEEDED(com_get_property(disp, name, &v))) {
        bool ok = false;
        if (v.vt == VT_BOOL) {
            out_val = (v.boolVal != VARIANT_FALSE);
            ok = true;
        } else if (v.vt == VT_I4) {
            out_val = (v.lVal != 0);
            ok = true;
        } else if (v.vt == VT_I2) {
            out_val = (v.iVal != 0);
            ok = true;
        }
        VariantClear(&v);
        return ok;
    }
    return false;
}

bool com_get_bool(IDispatch* disp, const wchar_t* name, bool default_val = false) {
    bool val = default_val;
    com_try_get_bool(disp, name, val);
    return val;
}

bool com_try_get_double(IDispatch* disp, const wchar_t* name, double& out_val) {
    VARIANT v;
    if (SUCCEEDED(com_get_property(disp, name, &v))) {
        VARIANT converted;
        VariantInit(&converted);
        bool ok = false;
        if (SUCCEEDED(VariantChangeType(&converted, &v, 0, VT_R8)) && std::isfinite(converted.dblVal)) {
            out_val = converted.dblVal;
            ok = true;
        }
        VariantClear(&converted);
        VariantClear(&v);
        return ok;
    }
    return false;
}

std::string com_get_string(IDispatch* disp, const wchar_t* name, const std::string& default_val = "") {
    VARIANT v;
    if (SUCCEEDED(com_get_property(disp, name, &v))) {
        std::string res = default_val;
        if (v.vt == VT_BSTR && v.bstrVal) {
            res = wide_to_utf8(v.bstrVal);
        }
        VariantClear(&v);
        return res;
    }
    return default_val;
}

HRESULT com_put_bool(IDispatch* disp, const wchar_t* name, bool val) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BOOL;
    v.boolVal = val ? VARIANT_TRUE : VARIANT_FALSE;
    return com_put_property(disp, name, v);
}

HRESULT com_put_double(IDispatch* disp, const wchar_t* name, double val) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_R8;
    v.dblVal = val;
    return com_put_property(disp, name, v);
}

HRESULT com_call_void_method(IDispatch* disp, const wchar_t* name) {
    if (!disp || !name) return E_INVALIDARG;
    DISPID dispid = 0;
    HRESULT hr = com_get_dispid(disp, name, &dispid);
    if (FAILED(hr)) return hr;
    DISPPARAMS params = {nullptr, nullptr, 0, 0};
    return disp->Invoke(dispid, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &params, nullptr, nullptr, nullptr);
}

// Calls a 2-double COM method(first_arg, second_arg).
// Note: IDispatch passes arguments in reverse order (args[0] = second_arg, args[1] = first_arg).
HRESULT com_call_two_doubles(IDispatch* disp, const wchar_t* name, double first_arg, double second_arg) {
    if (!disp || !name) return E_INVALIDARG;
    DISPID dispid = 0;
    HRESULT hr = com_get_dispid(disp, name, &dispid);
    if (FAILED(hr)) return hr;

    VARIANT args[2];
    VariantInit(&args[0]);
    args[0].vt = VT_R8;
    args[0].dblVal = second_arg;

    VariantInit(&args[1]);
    args[1].vt = VT_R8;
    args[1].dblVal = first_arg;

    DISPPARAMS params;
    params.rgvarg = args;
    params.rgdispidNamedArgs = nullptr;
    params.cArgs = 2;
    params.cNamedArgs = 0;
    return disp->Invoke(dispid, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &params, nullptr, nullptr, nullptr);
}

void enumerate_telescope_registry_root(
    HKEY root,
    const char* subkey_path,
    REGSAM sam_flags,
    std::vector<MountId>& out_list,
    std::set<std::string>& seen) {

    HKEY hKey = nullptr;
    if (RegOpenKeyExA(root, subkey_path, 0, KEY_READ | sam_flags, &hKey) != ERROR_SUCCESS || !hKey) {
        return;
    }

    char subkey_name[256];
    DWORD index = 0;
    DWORD name_len = sizeof(subkey_name);

    while (RegEnumKeyExA(hKey, index, subkey_name, &name_len, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
        std::string prog_id(subkey_name);
        if (!prog_id.empty() && seen.find(prog_id) == seen.end()) {
            HKEY hSub = nullptr;
            std::string friendly = prog_id;
            if (RegOpenKeyExA(hKey, subkey_name, 0, KEY_READ | sam_flags, &hSub) == ERROR_SUCCESS && hSub) {
                char val_buf[256] = {0};
                DWORD val_size = sizeof(val_buf) - 1;
                DWORD type = 0;
                if (RegQueryValueExA(hSub, nullptr, nullptr, &type, reinterpret_cast<LPBYTE>(val_buf), &val_size) == ERROR_SUCCESS &&
                    (type == REG_SZ || type == REG_EXPAND_SZ) && val_buf[0] != '\0') {
                    friendly = val_buf;
                }
                RegCloseKey(hSub);
            }
            seen.insert(prog_id);
            out_list.push_back(MountId{
                .driver = "ascom",
                .id = prog_id,
                .name = "ASCOM: " + friendly
            });
        }
        ++index;
        name_len = sizeof(subkey_name);
    }

    RegCloseKey(hKey);
}

std::atomic<int> g_connected_ascom_mounts{0};

} // namespace

AscomMount::AscomMount() = default;

AscomMount::~AscomMount() {
    disconnect();
}

std::vector<MountId> AscomMount::enumerate_mounts() {
    std::vector<MountId> list;
    std::set<std::string> seen;

    enumerate_telescope_registry_root(HKEY_LOCAL_MACHINE, "SOFTWARE\\ASCOM\\Telescope Drivers", KEY_WOW64_64KEY, list, seen);
    enumerate_telescope_registry_root(HKEY_LOCAL_MACHINE, "SOFTWARE\\ASCOM\\Telescope Drivers", KEY_WOW64_32KEY, list, seen);
    enumerate_telescope_registry_root(HKEY_LOCAL_MACHINE, "SOFTWARE\\WOW6432Node\\ASCOM\\Telescope Drivers", 0, list, seen);
    enumerate_telescope_registry_root(HKEY_CURRENT_USER,  "Software\\ASCOM\\Telescope Drivers", 0, list, seen);

    return list;
}

core::Result<void> AscomMount::show_driver_setup(const std::string& prog_id) {
    if (g_connected_ascom_mounts.load() > 0) {
        return core::Result<void>::err(
            core::ErrorCode::Busy,
            "Disconnect the ASCOM Telescope Mount before opening Driver Setup"
        );
    }

    std::string clean_id = prog_id;
    if (clean_id.rfind("ASCOM:", 0) == 0) {
        clean_id = clean_id.substr(6);
    }
    if (clean_id.empty()) {
        return core::Result<void>::err(core::ErrorCode::NotFound, "ASCOM Telescope ProgID is empty");
    }

    auto setup_promise = std::make_shared<std::promise<core::Result<void>>>();
    auto setup_future = setup_promise->get_future();

    std::thread sta_thread([clean_id, setup_promise]() {
        HRESULT hr_init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
        const bool should_uninit = SUCCEEDED(hr_init);

        CLSID clsid{};
        std::wstring w_prog_id = utf8_to_wide(clean_id);
        if (FAILED(CLSIDFromProgID(w_prog_id.c_str(), &clsid))) {
            setup_promise->set_value(core::Result<void>::err(
                core::ErrorCode::DriverMissing,
                "ASCOM Telescope ProgID is not registered: " + clean_id
            ));
            if (should_uninit) CoUninitialize();
            return;
        }

        IDispatch* disp = nullptr;
        HRESULT hr = CoCreateInstance(
            clsid, nullptr, CLSCTX_INPROC_SERVER | CLSCTX_LOCAL_SERVER,
            IID_IDispatch, reinterpret_cast<void**>(&disp));
        pump_sta_messages();
        if (FAILED(hr) || !disp) {
            setup_promise->set_value(core::Result<void>::err(
                core::ErrorCode::HardwareError,
                "Failed to instantiate ASCOM Telescope COM driver: " + clean_id
            ));
            if (should_uninit) CoUninitialize();
            return;
        }

        HRESULT hr_setup = com_call_void_method(disp, L"SetupDialog");
        pump_sta_messages();
        disp->Release();
        if (should_uninit) CoUninitialize();

        if (FAILED(hr_setup)) {
            setup_promise->set_value(core::Result<void>::err(
                core::ErrorCode::HardwareError,
                "ASCOM SetupDialog failed for mount: " + clean_id
            ));
            return;
        }

        setup_promise->set_value(core::Result<void>::ok());
    });

    while (setup_future.wait_for(std::chrono::milliseconds(15)) != std::future_status::ready) {
        pump_sta_messages();
    }
    if (sta_thread.joinable()) {
        sta_thread.join();
    }
    return setup_future.get();
}

core::Result<MountCapabilities> AscomMount::connect(const MountId& id, const astro::Site& site) {
    disconnect();

    std::string pid_copy;
    std::string disp_name_copy;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        prog_id_ = id.id;
        if (prog_id_.rfind("ASCOM:", 0) == 0) {
            prog_id_ = prog_id_.substr(6);
        }
        display_name_ = id.name.empty() ? ("ASCOM " + prog_id_) : id.name;
        site_ = site;
        caps_ = MountCapabilities{};
        telemetry_ = MountTelemetry{};
        telemetry_.driver_id = prog_id_;
        telemetry_.mount_name = display_name_;
        pid_copy = prog_id_;
        disp_name_copy = display_name_;
    }

    auto open_promise = std::make_shared<std::promise<core::Result<MountCapabilities>>>();
    auto open_future = open_promise->get_future();
    auto cancel_gate = std::make_shared<OpenCancelGate>();

    worker_running_.store(true);
    connected_.store(false);
    worker_thread_ = std::thread(
        &AscomMount::mount_worker_loop, this, open_promise, cancel_gate, pid_copy, disp_name_copy, site);

    auto start_wait = std::chrono::steady_clock::now();
    while (open_future.wait_for(std::chrono::milliseconds(15)) != std::future_status::ready) {
        pump_sta_messages();
        auto elapsed_s = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - start_wait).count();
        if (elapsed_s >= 15) {
            bool was_attached = false;
            {
                std::lock_guard<std::mutex> glk(cancel_gate->mtx);
                cancel_gate->cancelled = true;
                was_attached = cancel_gate->attached;
            }
            worker_running_.store(false);
            if (worker_thread_.joinable()) {
                if (was_attached) {
                    worker_thread_.join();
                } else {
                    // Worker has not yet attached to `this` and will exit cleanly without touching `this`
                    worker_thread_.detach();
                }
            }
            return core::Result<MountCapabilities>::err(
                core::ErrorCode::Timeout,
                "ASCOM Telescope connection timed out: " + pid_copy
            );
        }
    }

    auto res = open_future.get();
    if (!res.is_ok()) {
        worker_running_.store(false);
        if (worker_thread_.joinable()) {
            worker_thread_.join();
        }
        return res;
    }

    return res;
}

void AscomMount::disconnect() {
    worker_running_.store(false);
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    connected_.store(false);
    if (counted_in_global_.exchange(false)) {
        g_connected_ascom_mounts.fetch_sub(1);
    }
    std::lock_guard<std::mutex> lock(state_mutex_);
    telemetry_.connected = false;
    telemetry_.valid_coords = false;
    telemetry_.slewing = false;
    telemetry_.status_message = "Disconnected";
}

bool AscomMount::is_connected() const {
    return connected_.load();
}

MountCapabilities AscomMount::capabilities() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return caps_;
}

MountTelemetry AscomMount::telemetry() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return telemetry_;
}

core::Result<void> AscomMount::enqueue_command(Command cmd, int timeout_ms) {
    if (!connected_.load() || !worker_running_.load()) {
        return core::Result<void>::err(core::ErrorCode::InvalidState, "ASCOM mount is not connected");
    }
    cmd.promise = std::make_shared<std::promise<core::Result<void>>>();
    auto fut = cmd.promise->get_future();
    {
        std::lock_guard<std::mutex> lk(cmd_mutex_);
        cmd_queue_.push(std::move(cmd));
    }

    auto start = std::chrono::steady_clock::now();
    while (fut.wait_for(std::chrono::milliseconds(15)) != std::future_status::ready) {
        pump_sta_messages();
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        if (elapsed >= timeout_ms) {
            return core::Result<void>::err(core::ErrorCode::Timeout, "ASCOM mount command timed out");
        }
    }
    return fut.get();
}

void AscomMount::update_observer_site(const astro::Site& site) {
    {
        std::lock_guard<std::mutex> lk(state_mutex_);
        site_ = site;
    }
    if (connected_.load()) {
        Command cmd{};
        cmd.type = CmdType::UpdateSite;
        cmd.site_arg = site;
        (void)enqueue_command(std::move(cmd), 2000);
    }
}

core::Result<void> AscomMount::slew_to_alt_az(double alt_deg, double az_deg) {
    Command cmd{};
    cmd.type = CmdType::SlewAltAz;
    cmd.arg1 = alt_deg;
    cmd.arg2 = az_deg;
    return enqueue_command(std::move(cmd), 10000);
}

core::Result<void> AscomMount::slew_to_equatorial(double ra_hours, double dec_deg) {
    Command cmd{};
    cmd.type = CmdType::SlewEquatorial;
    cmd.arg1 = ra_hours;
    cmd.arg2 = dec_deg;
    return enqueue_command(std::move(cmd), 10000);
}

core::Result<void> AscomMount::sync_to_alt_az(double alt_deg, double az_deg) {
    Command cmd{};
    cmd.type = CmdType::SyncAltAz;
    cmd.arg1 = alt_deg;
    cmd.arg2 = az_deg;
    return enqueue_command(std::move(cmd), 5000);
}

core::Result<void> AscomMount::sync_to_equatorial(double ra_hours, double dec_deg) {
    Command cmd{};
    cmd.type = CmdType::SyncEquatorial;
    cmd.arg1 = ra_hours;
    cmd.arg2 = dec_deg;
    return enqueue_command(std::move(cmd), 5000);
}

core::Result<void> AscomMount::abort_slew() {
    abort_requested_.store(true);
    // Prioritize emergency abort: cancel any queued non-abort commands so AbortSlew executes immediately
    {
        std::lock_guard<std::mutex> lk(cmd_mutex_);
        while (!cmd_queue_.empty()) {
            auto dropped = std::move(cmd_queue_.front());
            cmd_queue_.pop();
            if (dropped.promise) {
                dropped.promise->set_value(core::Result<void>::err(core::ErrorCode::InvalidState, "Cancelled by Emergency AbortSlew"));
            }
        }
    }
    Command cmd{};
    cmd.type = CmdType::AbortSlew;
    return enqueue_command(std::move(cmd), 3000);
}

core::Result<void> AscomMount::set_tracking(bool enabled) {
    Command cmd{};
    cmd.type = CmdType::SetTracking;
    cmd.bool_arg = enabled;
    return enqueue_command(std::move(cmd), 3000);
}

core::Result<void> AscomMount::set_park(bool park) {
    Command cmd{};
    cmd.type = CmdType::SetPark;
    cmd.bool_arg = park;
    return enqueue_command(std::move(cmd), 8000);
}

void AscomMount::mount_worker_loop(
    std::shared_ptr<std::promise<core::Result<MountCapabilities>>> open_promise,
    std::shared_ptr<OpenCancelGate> cancel_gate,
    std::string pid,
    std::string disp_name,
    astro::Site cur_site) {
    // NOTE: Do NOT touch `this` until `cancel_gate->attached` is acquired, so a 15s connect() timeout can safely detach.
    HRESULT hr_init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    const bool should_uninit = SUCCEEDED(hr_init);

    auto is_cancelled = [&]() -> bool {
        if (!cancel_gate) return false;
        std::lock_guard<std::mutex> glk(cancel_gate->mtx);
        return cancel_gate->cancelled;
    };

    CLSID clsid{};
    std::wstring w_prog_id = utf8_to_wide(pid);
    if (FAILED(CLSIDFromProgID(w_prog_id.c_str(), &clsid))) {
        if (!is_cancelled() && open_promise) {
            open_promise->set_value(core::Result<MountCapabilities>::err(
                core::ErrorCode::DriverMissing,
                "ASCOM Telescope driver not registered: " + pid
            ));
        }
        if (should_uninit) CoUninitialize();
        return;
    }

    IDispatch* disp = nullptr;
    HRESULT hr = CoCreateInstance(
        clsid, nullptr, CLSCTX_INPROC_SERVER | CLSCTX_LOCAL_SERVER,
        IID_IDispatch, reinterpret_cast<void**>(&disp));
    pump_sta_messages();
    if (FAILED(hr) || !disp) {
        if (!is_cancelled() && open_promise) {
            open_promise->set_value(core::Result<MountCapabilities>::err(
                core::ErrorCode::HardwareError,
                "Failed to instantiate ASCOM Telescope COM driver: " + pid +
                " (ensure driver matches 64-bit or runs via ASCOM LocalServer / Device Hub)"
            ));
        }
        if (should_uninit) CoUninitialize();
        return;
    }

    hr = com_put_bool(disp, L"Connected", true);
    pump_sta_messages();
    if (FAILED(hr) || !com_get_bool(disp, L"Connected", false)) {
        disp->Release();
        if (!is_cancelled() && open_promise) {
            open_promise->set_value(core::Result<MountCapabilities>::err(
                core::ErrorCode::HardwareError,
                "ASCOM Telescope failed to connect (check COM port / mount power / ASCOM SetupDialog): " + pid
            ));
        }
        if (should_uninit) CoUninitialize();
        return;
    }

    // Atomically attach to `this` — if connect() timed out, tear down COM locally without touching `this`!
    if (cancel_gate) {
        std::lock_guard<std::mutex> glk(cancel_gate->mtx);
        if (cancel_gate->cancelled) {
            com_put_bool(disp, L"Connected", false);
            pump_sta_messages();
            disp->Release();
            if (should_uninit) CoUninitialize();
            return;
        }
        cancel_gate->attached = true;
    }

    // Best-effort site synchronization (ignore if mount hand-controller manages site read-only)
    (void)com_put_double(disp, L"SiteLatitude", cur_site.latitude);
    (void)com_put_double(disp, L"SiteLongitude", cur_site.longitude);
    (void)com_put_double(disp, L"SiteElevation", cur_site.elevation_m);

    MountCapabilities caps{};
    caps.driver_name = com_get_string(disp, L"Name", disp_name);
    if (caps.driver_name.empty()) caps.driver_name = disp_name;
    caps.description = com_get_string(disp, L"Description", "");
    caps.driver_version = com_get_string(disp, L"DriverVersion", "");

    caps.can_slew = com_get_bool(disp, L"CanSlew", false);
    caps.can_slew_async = com_get_bool(disp, L"CanSlewAsync", false);
    caps.can_slew_alt_az = com_get_bool(disp, L"CanSlewAltAz", false);
    caps.can_slew_alt_az_async = com_get_bool(disp, L"CanSlewAltAzAsync", false);
    caps.can_sync = com_get_bool(disp, L"CanSync", false);
    caps.can_sync_alt_az = com_get_bool(disp, L"CanSyncAltAz", false);
    caps.can_park = com_get_bool(disp, L"CanPark", false);
    caps.can_unpark = com_get_bool(disp, L"CanUnpark", false);
    caps.can_set_tracking = com_get_bool(disp, L"CanSetTracking", false);
    caps.can_pulse_guide = com_get_bool(disp, L"CanPulseGuide", false);

    // Probe coordinate readback & enforce ST4 / non-pointing guard
    double probe_alt = 0.0, probe_az = 0.0, probe_ra = 0.0, probe_dec = 0.0;
    const bool ok_alt = com_try_get_double(disp, L"Altitude", probe_alt) && probe_alt >= -90.0 && probe_alt <= 90.0;
    const bool ok_az = com_try_get_double(disp, L"Azimuth", probe_az) && probe_az >= -360.0 && probe_az <= 720.0;
    const bool ok_ra = com_try_get_double(disp, L"RightAscension", probe_ra) && probe_ra >= 0.0 && probe_ra <= 24.5;
    const bool ok_dec = com_try_get_double(disp, L"Declination", probe_dec) && probe_dec >= -90.0 && probe_dec <= 90.0;

    caps.has_alt_az_readback = (ok_alt && ok_az);
    caps.has_ra_dec_readback = (ok_ra && ok_dec);

    const std::string lower_meta = to_lower_ascii(pid + " " + caps.driver_name + " " + caps.description);
    const bool looks_st4_guider = (lower_meta.find("st4") != std::string::npos ||
                                   lower_meta.find("gpint") != std::string::npos ||
                                   lower_meta.find("guider") != std::string::npos);

    if (!caps.has_alt_az_readback && !caps.has_ra_dec_readback) {
        caps.is_st4_or_guider_only = true;
    } else if (looks_st4_guider && !caps.can_slew && !caps.can_slew_alt_az) {
        caps.is_st4_or_guider_only = true;
    }

    auto poll_once = [&]() {
        const bool is_hw_connected = com_get_bool(disp, L"Connected", false);
        if (!is_hw_connected) {
            connected_.store(false);
            if (counted_in_global_.exchange(false)) {
                g_connected_ascom_mounts.fetch_sub(1);
            }
            MountTelemetry t{};
            t.connected = false;
            t.driver_id = pid;
            t.mount_name = caps.driver_name;
            t.status_message = "Connection Lost";
            std::lock_guard<std::mutex> lk(state_mutex_);
            telemetry_ = t;
            return;
        }
        double alt = 0.0, az = 0.0, ra = 0.0, dec = 0.0;
        const bool got_alt = com_try_get_double(disp, L"Altitude", alt) && alt >= -90.0 && alt <= 90.0;
        const bool got_az = com_try_get_double(disp, L"Azimuth", az) && az >= -360.0 && az <= 720.0;
        const bool got_ra = com_try_get_double(disp, L"RightAscension", ra) && ra >= 0.0 && ra <= 24.5;
        const bool got_dec = com_try_get_double(disp, L"Declination", dec) && dec >= -90.0 && dec <= 90.0;

        const bool tracking = com_get_bool(disp, L"Tracking", false);
        const bool slewing = com_get_bool(disp, L"Slewing", false);
        const bool at_park = com_get_bool(disp, L"AtPark", false);
        const auto now_utc = core::Clock::now_utc();
        const auto now_steady = std::chrono::steady_clock::now();

        astro::Site site_local;
        {
            std::lock_guard<std::mutex> lk(state_mutex_);
            site_local = site_;
        }

        MountTelemetry t{};
        t.connected = true;
        t.driver_id = pid;
        t.mount_name = caps.driver_name;
        t.is_st4_or_guider_only = caps.is_st4_or_guider_only;
        t.tracking = tracking;
        t.slewing = slewing;
        t.at_park = at_park;
        t.updated_utc = now_utc;
        t.updated_steady = now_steady;

        if (got_ra && got_dec) {
            t.ra_hours = std::fmod(ra + 24.0, 24.0);
            t.dec_deg = dec;
        }

        if (caps.is_st4_or_guider_only) {
            t.valid_coords = false;
            t.status_message = "ST4/Guider-Only: No absolute Alt/Az pointing";
        } else if (got_alt && got_az) {
            double norm_az = std::fmod(az, 360.0);
            if (norm_az < 0.0) norm_az += 360.0;
            t.altitude_deg = alt;
            t.azimuth_deg = norm_az;
            t.coords_from_equatorial = false;
            t.valid_coords = true;
            t.status_message = at_park ? "Parked" : (slewing ? "Slewing..." : (tracking ? "Tracking" : "Idle"));
        } else if (got_ra && got_dec) {
            astro::EphemerisCalculator::equatorial_to_horizontal(
                site_local, now_utc, t.ra_hours * 15.0, t.dec_deg, t.altitude_deg, t.azimuth_deg);
            t.coords_from_equatorial = true;
            t.valid_coords = true;
            t.status_message = at_park ? "Parked" : (slewing ? "Slewing..." : (tracking ? "Tracking (RA/Dec->AltAz)" : "Idle"));
        } else {
            t.valid_coords = false;
            t.status_message = "Connected (Waiting for coordinates)";
        }

        std::lock_guard<std::mutex> lk(state_mutex_);
        telemetry_ = t;
    };

    {
        std::lock_guard<std::mutex> lk(state_mutex_);
        caps_ = caps;
    }
    poll_once();

    connected_.store(true);
    if (!counted_in_global_.exchange(true)) {
        g_connected_ascom_mounts.fetch_add(1);
    }

    if (caps.is_st4_or_guider_only) {
        SABIT_LOG_WARN("[Mount] Connected ASCOM driver appears ST4/Guider-only (no pointing coordinates): ", caps.driver_name);
    } else {
        SABIT_LOG_INFO("[Mount] Connected ASCOM Telescope: ", caps.driver_name,
                       " (AltAz=", caps.has_alt_az_readback ? "Y" : "N",
                       ", RADec=", caps.has_ra_dec_readback ? "Y" : "N", ")");
    }
    open_promise->set_value(core::Result<MountCapabilities>::ok(caps));

    auto last_poll = std::chrono::steady_clock::now();

    while (worker_running_.load()) {
        pump_sta_messages();

        // Drain pending mount commands
        while (true) {
            Command cmd{};
            bool has_cmd = false;
            {
                std::lock_guard<std::mutex> lk(cmd_mutex_);
                if (!cmd_queue_.empty()) {
                    cmd = std::move(cmd_queue_.front());
                    cmd_queue_.pop();
                    has_cmd = true;
                }
            }
            if (!has_cmd) break;

            core::Result<void> res = core::Result<void>::ok();
            switch (cmd.type) {
                case CmdType::SlewAltAz: {
                    if (caps.is_st4_or_guider_only) {
                        res = core::Result<void>::err(core::ErrorCode::Unsupported, "ST4-only mount cannot GoTo");
                        break;
                    }
                    if (!std::isfinite(cmd.arg1) || !std::isfinite(cmd.arg2) || cmd.arg1 < -90.0 || cmd.arg1 > 90.0) {
                        res = core::Result<void>::err(core::ErrorCode::OutOfRange, "Invalid Alt/Az target coordinates");
                        break;
                    }
                    double norm_az = std::fmod(cmd.arg2, 360.0);
                    if (norm_az < 0.0) norm_az += 360.0;
                    if (com_get_bool(disp, L"AtPark", false) && caps.can_unpark) {
                        (void)com_call_void_method(disp, L"Unpark");
                    }
                    // Per ASCOM ITelescopeV3 spec, SlewToAltAz throws InvalidOperationException if Tracking == True
                    if (caps.can_set_tracking && com_get_bool(disp, L"Tracking", false)) {
                        (void)com_put_bool(disp, L"Tracking", false);
                    }
                    // ASCOM signature: SlewToAltAzAsync(Azimuth, Altitude)
                    HRESULT hr_slew = E_NOTIMPL;
                    if (caps.can_slew_alt_az_async) {
                        hr_slew = com_call_two_doubles(disp, L"SlewToAltAzAsync", norm_az, cmd.arg1);
                    } else if (caps.can_slew_alt_az) {
                        hr_slew = com_call_two_doubles(disp, L"SlewToAltAz", norm_az, cmd.arg1);
                    }
                    if (FAILED(hr_slew)) {
                        res = core::Result<void>::err(core::ErrorCode::HardwareError,
                            "ASCOM SlewToAltAz failed (ensure mount supports Alt/Az slew or use Equatorial GoTo)");
                    }
                    break;
                }
                case CmdType::SlewEquatorial: {
                    if (caps.is_st4_or_guider_only) {
                        res = core::Result<void>::err(core::ErrorCode::Unsupported, "ST4-only mount cannot GoTo");
                        break;
                    }
                    if (!std::isfinite(cmd.arg1) || !std::isfinite(cmd.arg2) || cmd.arg2 < -90.0 || cmd.arg2 > 90.0) {
                        res = core::Result<void>::err(core::ErrorCode::OutOfRange, "Invalid RA/Dec target coordinates");
                        break;
                    }
                    double norm_ra = std::fmod(cmd.arg1, 24.0);
                    if (norm_ra < 0.0) norm_ra += 24.0;
                    if (com_get_bool(disp, L"AtPark", false) && caps.can_unpark) {
                        (void)com_call_void_method(disp, L"Unpark");
                    }
                    if (caps.can_set_tracking) {
                        (void)com_put_bool(disp, L"Tracking", true);
                    }
                    // ASCOM signature: SlewToCoordinatesAsync(RightAscensionHours, DeclinationDeg)
                    HRESULT hr_slew = E_NOTIMPL;
                    if (caps.can_slew_async) {
                        hr_slew = com_call_two_doubles(disp, L"SlewToCoordinatesAsync", norm_ra, cmd.arg2);
                    } else if (caps.can_slew) {
                        hr_slew = com_call_two_doubles(disp, L"SlewToCoordinates", norm_ra, cmd.arg2);
                    }
                    if (FAILED(hr_slew)) {
                        res = core::Result<void>::err(core::ErrorCode::HardwareError, "ASCOM SlewToCoordinates failed");
                    }
                    break;
                }
                case CmdType::SyncAltAz: {
                    if (!caps.can_sync_alt_az) {
                        res = core::Result<void>::err(core::ErrorCode::Unsupported, "Mount does not support SyncToAltAz");
                    } else if (!std::isfinite(cmd.arg1) || !std::isfinite(cmd.arg2) || cmd.arg1 < -90.0 || cmd.arg1 > 90.0) {
                        res = core::Result<void>::err(core::ErrorCode::OutOfRange, "Invalid Alt/Az sync coordinates");
                    } else {
                        double norm_az = std::fmod(cmd.arg2, 360.0);
                        if (norm_az < 0.0) norm_az += 360.0;
                        if (FAILED(com_call_two_doubles(disp, L"SyncToAltAz", norm_az, cmd.arg1))) {
                            res = core::Result<void>::err(core::ErrorCode::HardwareError, "ASCOM SyncToAltAz failed");
                        }
                    }
                    break;
                }
                case CmdType::SyncEquatorial: {
                    if (!caps.can_sync) {
                        res = core::Result<void>::err(core::ErrorCode::Unsupported, "Mount does not support SyncToCoordinates");
                    } else if (!std::isfinite(cmd.arg1) || !std::isfinite(cmd.arg2) || cmd.arg2 < -90.0 || cmd.arg2 > 90.0) {
                        res = core::Result<void>::err(core::ErrorCode::OutOfRange, "Invalid RA/Dec sync coordinates");
                    } else {
                        double norm_ra = std::fmod(cmd.arg1, 24.0);
                        if (norm_ra < 0.0) norm_ra += 24.0;
                        if (FAILED(com_call_two_doubles(disp, L"SyncToCoordinates", norm_ra, cmd.arg2))) {
                            res = core::Result<void>::err(core::ErrorCode::HardwareError, "ASCOM SyncToCoordinates failed");
                        }
                    }
                    break;
                }
                case CmdType::AbortSlew: {
                    abort_requested_.store(false);
                    if (FAILED(com_call_void_method(disp, L"AbortSlew"))) {
                        res = core::Result<void>::err(core::ErrorCode::HardwareError, "ASCOM AbortSlew failed");
                    }
                    break;
                }
                case CmdType::SetTracking: {
                    if (!caps.can_set_tracking) {
                        res = core::Result<void>::err(core::ErrorCode::Unsupported, "Mount does not support setting Tracking");
                    } else if (FAILED(com_put_bool(disp, L"Tracking", cmd.bool_arg))) {
                        res = core::Result<void>::err(core::ErrorCode::HardwareError, "ASCOM set Tracking failed");
                    }
                    break;
                }
                case CmdType::SetPark: {
                    HRESULT hr_p = cmd.bool_arg
                        ? com_call_void_method(disp, L"Park")
                        : com_call_void_method(disp, L"Unpark");
                    if (FAILED(hr_p)) {
                        res = core::Result<void>::err(core::ErrorCode::HardwareError, "ASCOM Park/Unpark failed");
                    }
                    break;
                }
                case CmdType::UpdateSite: {
                    (void)com_put_double(disp, L"SiteLatitude", cmd.site_arg.latitude);
                    (void)com_put_double(disp, L"SiteLongitude", cmd.site_arg.longitude);
                    (void)com_put_double(disp, L"SiteElevation", cmd.site_arg.elevation_m);
                    break;
                }
            }

            if (cmd.promise) {
                cmd.promise->set_value(std::move(res));
            }
            if (!abort_requested_.load()) {
                poll_once();
                last_poll = std::chrono::steady_clock::now();
            }
        }

        auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_poll).count() >= 400) {
            poll_once();
            last_poll = now;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }

    // Drain any remaining commands with error before shutting down
    {
        std::lock_guard<std::mutex> lk(cmd_mutex_);
        while (!cmd_queue_.empty()) {
            auto c = std::move(cmd_queue_.front());
            cmd_queue_.pop();
            if (c.promise) {
                c.promise->set_value(core::Result<void>::err(core::ErrorCode::InvalidState, "Mount disconnecting"));
            }
        }
    }

    (void)com_put_bool(disp, L"Connected", false);
    pump_sta_messages();
    disp->Release();
    if (should_uninit) CoUninitialize();
}

} // namespace sabit::mount
