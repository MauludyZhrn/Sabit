#include "src/camera/ascom/ascom_camera.h"
#include "src/core/clock.h"
#include "src/core/logger.h"
#include "src/imaging/debayer.h"

#include <windows.h>
#include <objbase.h>
#include <oleauto.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>

namespace sabit::camera {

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
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), len, nullptr, nullptr);
    return out;
}

std::string lower_copy(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string extract_and_free_excepinfo(HRESULT hr, EXCEPINFO& excep) {
    std::string desc;
    std::string src;
    if (excep.pfnDeferredFillIn) {
        excep.pfnDeferredFillIn(&excep);
    }
    if (excep.bstrDescription) {
        desc = wide_to_utf8(excep.bstrDescription);
        SysFreeString(excep.bstrDescription);
        excep.bstrDescription = nullptr;
    }
    if (excep.bstrSource) {
        src = wide_to_utf8(excep.bstrSource);
        SysFreeString(excep.bstrSource);
        excep.bstrSource = nullptr;
    }
    if (excep.bstrHelpFile) {
        SysFreeString(excep.bstrHelpFile);
        excep.bstrHelpFile = nullptr;
    }

    if (!desc.empty()) {
        return desc;
    }
    if (!src.empty()) {
        return src;
    }
    if (FAILED(hr)) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "HRESULT 0x%08lX", static_cast<unsigned long>(hr));
        return std::string(buf);
    }
    return {};
}

HRESULT com_get_dispid(IDispatch* disp, const wchar_t* name, DISPID* out_id) {
    if (!disp || !name || !out_id) return E_INVALIDARG;
    LPOLESTR names[1] = {const_cast<LPOLESTR>(name)};
    return disp->GetIDsOfNames(IID_NULL, names, 1, LOCALE_USER_DEFAULT, out_id);
}

HRESULT com_get_property(IDispatch* disp, const wchar_t* name, VARIANT* out_result, std::string* out_err = nullptr) {
    if (!disp || !out_result) return E_INVALIDARG;
    VariantInit(out_result);
    DISPID dispid = 0;
    HRESULT hr = com_get_dispid(disp, name, &dispid);
    if (FAILED(hr)) return hr;

    DISPPARAMS params = {nullptr, nullptr, 0, 0};
    EXCEPINFO excep{};
    hr = disp->Invoke(dispid, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_PROPERTYGET, &params, out_result, &excep, nullptr);
    std::string detail = extract_and_free_excepinfo(hr, excep);
    if (FAILED(hr) && out_err && !detail.empty()) {
        *out_err = std::move(detail);
    }
    return hr;
}

HRESULT com_put_property(IDispatch* disp, const wchar_t* name, VARIANT val, std::string* out_err = nullptr) {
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

    EXCEPINFO excep{};
    hr = disp->Invoke(dispid, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_PROPERTYPUT, &params, nullptr, &excep, nullptr);
    std::string detail = extract_and_free_excepinfo(hr, excep);
    if (FAILED(hr) && out_err && !detail.empty()) {
        *out_err = std::move(detail);
    }
    return hr;
}

bool com_get_bool(IDispatch* disp, const wchar_t* name, bool default_val = false) {
    VARIANT v;
    if (SUCCEEDED(com_get_property(disp, name, &v))) {
        bool res = default_val;
        if (v.vt == VT_BOOL) res = (v.boolVal != VARIANT_FALSE);
        else if (v.vt == VT_I4) res = (v.lVal != 0);
        else if (v.vt == VT_I2) res = (v.iVal != 0);
        VariantClear(&v);
        return res;
    }
    return default_val;
}

bool com_get_long_checked(IDispatch* disp, const wchar_t* name, long& out_val) {
    VARIANT v;
    if (SUCCEEDED(com_get_property(disp, name, &v))) {
        VARIANT converted;
        VariantInit(&converted);
        bool ok = SUCCEEDED(VariantChangeType(&converted, &v, 0, VT_I4));
        if (ok) {
            out_val = converted.lVal;
        }
        VariantClear(&converted);
        VariantClear(&v);
        return ok;
    }
    return false;
}

long com_get_long(IDispatch* disp, const wchar_t* name, long default_val = 0) {
    long val = default_val;
    if (com_get_long_checked(disp, name, val)) {
        return val;
    }
    return default_val;
}

bool com_get_double_checked(IDispatch* disp, const wchar_t* name, double& out_val) {
    VARIANT v;
    if (SUCCEEDED(com_get_property(disp, name, &v))) {
        VARIANT converted;
        VariantInit(&converted);
        bool ok = SUCCEEDED(VariantChangeType(&converted, &v, 0, VT_R8));
        if (ok && std::isfinite(converted.dblVal)) {
            out_val = converted.dblVal;
        } else {
            ok = false;
        }
        VariantClear(&converted);
        VariantClear(&v);
        return ok;
    }
    return false;
}

double com_get_double(IDispatch* disp, const wchar_t* name, double default_val = 0.0) {
    double val = default_val;
    if (com_get_double_checked(disp, name, val)) {
        return val;
    }
    return default_val;
}

std::vector<std::string> com_get_string_list(IDispatch* disp, const wchar_t* name) {
    std::vector<std::string> items;
    VARIANT v;
    if (FAILED(com_get_property(disp, name, &v))) {
        return items;
    }

    SAFEARRAY* psa = nullptr;
    if ((v.vt & VT_ARRAY) && v.parray) {
        psa = v.parray;
    } else if (v.vt == (VT_BYREF | VT_VARIANT) && v.pvarVal && (v.pvarVal->vt & VT_ARRAY)) {
        psa = v.pvarVal->parray;
    }

    if (psa && SafeArrayGetDim(psa) == 1) {
        long lb = 0, ub = -1;
        if (SUCCEEDED(SafeArrayGetLBound(psa, 1, &lb)) && SUCCEEDED(SafeArrayGetUBound(psa, 1, &ub)) && ub >= lb) {
            VARTYPE elem_vt = VT_EMPTY;
            SafeArrayGetVartype(psa, &elem_vt);
            for (long i = lb; i <= ub; ++i) {
                if (elem_vt == VT_BSTR) {
                    BSTR bstr = nullptr;
                    if (SUCCEEDED(SafeArrayGetElement(psa, &i, &bstr)) && bstr) {
                        items.push_back(wide_to_utf8(bstr));
                        SysFreeString(bstr);
                    }
                } else if (elem_vt == VT_VARIANT) {
                    VARIANT elem;
                    VariantInit(&elem);
                    if (SUCCEEDED(SafeArrayGetElement(psa, &i, &elem))) {
                        VARIANT str_v;
                        VariantInit(&str_v);
                        if (SUCCEEDED(VariantChangeType(&str_v, &elem, 0, VT_BSTR)) && str_v.bstrVal) {
                            items.push_back(wide_to_utf8(str_v.bstrVal));
                        }
                        VariantClear(&str_v);
                        VariantClear(&elem);
                    }
                }
            }
        }
    } else if (v.vt == VT_DISPATCH && v.pdispVal) {
        // ASCOM .NET ArrayList returned as IDispatch (Count + Item(i))
        long count = com_get_long(v.pdispVal, L"Count", 0);
        DISPID item_id = 0;
        if (count > 0 && count <= 256 && SUCCEEDED(com_get_dispid(v.pdispVal, L"Item", &item_id))) {
            for (long i = 0; i < count; ++i) {
                VARIANT arg;
                VariantInit(&arg);
                arg.vt = VT_I4;
                arg.lVal = i;
                DISPPARAMS dp{};
                dp.rgvarg = &arg;
                dp.cArgs = 1;
                VARIANT res;
                VariantInit(&res);
                EXCEPINFO ex{};
                HRESULT hr_item = v.pdispVal->Invoke(item_id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_PROPERTYGET | DISPATCH_METHOD, &dp, &res, &ex, nullptr);
                extract_and_free_excepinfo(hr_item, ex);
                if (SUCCEEDED(hr_item)) {
                    VARIANT str_v;
                    VariantInit(&str_v);
                    if (SUCCEEDED(VariantChangeType(&str_v, &res, 0, VT_BSTR)) && str_v.bstrVal) {
                        items.push_back(wide_to_utf8(str_v.bstrVal));
                    }
                    VariantClear(&str_v);
                }
                VariantClear(&res);
            }
        }
    }

    VariantClear(&v);
    return items;
}

HRESULT com_put_bool(IDispatch* disp, const wchar_t* name, bool val, std::string* out_err = nullptr) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BOOL;
    v.boolVal = val ? VARIANT_TRUE : VARIANT_FALSE;
    return com_put_property(disp, name, v, out_err);
}

HRESULT com_put_short(IDispatch* disp, const wchar_t* name, short val, std::string* out_err = nullptr) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_I2;
    v.iVal = val;
    return com_put_property(disp, name, v, out_err);
}

HRESULT com_put_long(IDispatch* disp, const wchar_t* name, long val, std::string* out_err = nullptr) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_I4;
    v.lVal = val;
    return com_put_property(disp, name, v, out_err);
}

HRESULT com_put_double(IDispatch* disp, const wchar_t* name, double val, std::string* out_err = nullptr) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_R8;
    v.dblVal = val;
    return com_put_property(disp, name, v, out_err);
}

HRESULT com_call_start_exposure(IDispatch* disp, double duration_sec, bool light_frame = true, std::string* out_err = nullptr) {
    if (!disp) return E_INVALIDARG;
    DISPID dispid = 0;
    HRESULT hr = com_get_dispid(disp, L"StartExposure", &dispid);
    if (FAILED(hr)) return hr;

    // Note: IDispatch arguments are passed in reverse order!
    VARIANT args[2];
    VariantInit(&args[0]);
    args[0].vt = VT_BOOL;
    args[0].boolVal = light_frame ? VARIANT_TRUE : VARIANT_FALSE;

    VariantInit(&args[1]);
    args[1].vt = VT_R8;
    args[1].dblVal = duration_sec;

    DISPPARAMS params;
    params.rgvarg = args;
    params.rgdispidNamedArgs = nullptr;
    params.cArgs = 2;
    params.cNamedArgs = 0;

    EXCEPINFO excep{};
    hr = disp->Invoke(dispid, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &params, nullptr, &excep, nullptr);
    std::string detail = extract_and_free_excepinfo(hr, excep);
    if (FAILED(hr) && out_err && !detail.empty()) {
        *out_err = std::move(detail);
    }
    return hr;
}

HRESULT com_call_void_method(IDispatch* disp, const wchar_t* name, std::string* out_err = nullptr) {
    if (!disp || !name) return E_INVALIDARG;
    DISPID dispid = 0;
    HRESULT hr = com_get_dispid(disp, name, &dispid);
    if (FAILED(hr)) return hr;

    DISPPARAMS params = {nullptr, nullptr, 0, 0};
    EXCEPINFO excep{};
    hr = disp->Invoke(dispid, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &params, nullptr, &excep, nullptr);
    std::string detail = extract_and_free_excepinfo(hr, excep);
    if (FAILED(hr) && out_err && !detail.empty()) {
        *out_err = std::move(detail);
    }
    return hr;
}

// Pump pending STA Windows messages on the COM thread (required by DSLR EDSDK/Nikon/WIA and LocalServer ASCOM drivers)
void pump_sta_messages() {
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

void enumerate_registry_root(HKEY root, const char* subkey_path, REGSAM sam_flags, std::vector<CameraId>& out_list, std::set<std::string>& seen) {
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
            out_list.push_back(CameraId{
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

std::atomic<int> g_connected_ascom_count{0};

} // namespace

uint16_t scale_to_u16(int32_t value, int32_t max_adu) {
    if (value <= 0) {
        return 0;
    }
    if (max_adu > 0 && max_adu < 65535) {
        const int32_t clamped = std::min(value, max_adu);
        return static_cast<uint16_t>((static_cast<int64_t>(clamped) * 65535 + (max_adu / 2)) / max_adu);
    }
    return static_cast<uint16_t>(std::clamp<int32_t>(value, 0, 65535));
}

std::string AscomCamera::format_ascom_error(
    const std::string& prog_id,
    const std::string& operation,
    const std::string& raw_detail,
    uint32_t hresult) {

    std::string msg = "ASCOM " + operation + " failed (" + prog_id + ")";
    if (!raw_detail.empty()) {
        msg += ": " + raw_detail;
    } else if (hresult != 0) {
        char hr_buf[32];
        std::snprintf(hr_buf, sizeof(hr_buf), "0x%08X", hresult);
        msg += " (HRESULT " + std::string(hr_buf) + ")";
    }

    const std::string low = lower_copy(raw_detail);
    if (low.find("comm_port_is_in_use") != std::string::npos || low.find("port is in use") != std::string::npos) {
        msg += "\n\nHint: Close Canon EOS Utility / Nikon software or other apps holding the camera USB port.";
    } else if (low.find("wheel needs to be") != std::string::npos || low.find("aemode") != std::string::npos) {
        msg += "\n\nHint: Turn the DSLR mode dial to M (Manual) or B (Bulb), then retry.";
    } else if (low.find("sequence contains no elements") != std::string::npos || low.find("getselectedisovalue") != std::string::npos) {
        msg += "\n\nHint: Set the DSLR mode dial to M or B (not CA/Auto), choose a manual ISO (e.g. 100-400), and disable Highlight Tone Priority (D+).";
    } else if (low.find("camera not connected") != std::string::npos || low.find("notconnected") != std::string::npos) {
        msg += "\n\nHint: Ensure the camera is powered ON, connected via a USB data cable, and camera Wi-Fi is OFF.";
    }
    return msg;
}

short AscomCamera::clamp_ascom_gain(
    double requested_gain,
    double min_gain,
    double max_gain,
    size_t gains_count) {

    double lo = min_gain;
    double hi = max_gain;
    if (gains_count > 0) {
        lo = 0.0;
        hi = static_cast<double>(gains_count - 1);
    } else if (hi < lo) {
        lo = 0.0;
        hi = 100.0;
    }
    double clamped = std::clamp(requested_gain, lo, hi);
    return static_cast<short>(std::lround(clamped));
}

AscomCamera::AscomCamera() = default;

AscomCamera::~AscomCamera() {
    close();
}

core::Result<void> AscomCamera::show_driver_setup(const std::string& prog_id) {
    if (g_connected_ascom_count.load() > 0) {
        return core::Result<void>::err(
            core::ErrorCode::Busy,
            "Cannot open ASCOM SetupDialog while camera is connected"
        );
    }

    std::string clean_id = prog_id;
    if (clean_id.rfind("ASCOM:", 0) == 0) {
        clean_id = clean_id.substr(6);
    }
    if (clean_id.empty()) {
        return core::Result<void>::err(
            core::ErrorCode::NotFound,
            "ASCOM ProgID is empty"
        );
    }

    auto run_setup_on_sta = [clean_id]() -> core::Result<void> {
        HRESULT hr_init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
        const bool should_uninit = (hr_init == S_OK || hr_init == S_FALSE);

        CLSID clsid{};
        std::wstring w_prog_id = utf8_to_wide(clean_id);
        HRESULT hr_clsid = CLSIDFromProgID(w_prog_id.c_str(), &clsid);
        if (FAILED(hr_clsid)) {
            if (should_uninit) CoUninitialize();
            return core::Result<void>::err(
                core::ErrorCode::DriverMissing,
                "ASCOM ProgID not registered on this system: " + clean_id
            );
        }

        IDispatch* disp = nullptr;
        HRESULT hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER | CLSCTX_LOCAL_SERVER, IID_IDispatch, reinterpret_cast<void**>(&disp));
        pump_sta_messages();
        if (FAILED(hr) || !disp) {
            if (should_uninit) CoUninitialize();
            std::string formatted = format_ascom_error(clean_id, "CoCreateInstance", {}, static_cast<uint32_t>(hr));
            SABIT_LOG_ERROR("[ASCOM] ", formatted);
            return core::Result<void>::err(core::ErrorCode::HardwareError, formatted);
        }

        std::string setup_err;
        HRESULT hr_setup = com_call_void_method(disp, L"SetupDialog", &setup_err);
        pump_sta_messages();
        disp->Release();
        if (should_uninit) CoUninitialize();

        if (FAILED(hr_setup)) {
            std::string formatted = format_ascom_error(clean_id, "SetupDialog", setup_err, static_cast<uint32_t>(hr_setup));
            SABIT_LOG_ERROR("[ASCOM] ", formatted);
            return core::Result<void>::err(core::ErrorCode::HardwareError, formatted);
        }

        return core::Result<void>::ok();
    };

    // Prefer running modal WinForms SetupDialog directly on the calling STA GUI thread (Qt main thread).
    // Only spawn a helper STA thread when invoked from an MTA background thread (RPC_E_CHANGED_MODE).
    HRESULT hr_probe = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (hr_probe == S_OK || hr_probe == S_FALSE) {
        auto res = run_setup_on_sta();
        CoUninitialize();
        return res;
    }

    auto setup_promise = std::make_shared<std::promise<core::Result<void>>>();
    auto setup_future = setup_promise->get_future();

    std::thread sta_thread([run_setup_on_sta, setup_promise]() {
        setup_promise->set_value(run_setup_on_sta());
    });

    while (setup_future.wait_for(std::chrono::milliseconds(15)) != std::future_status::ready) {
        pump_sta_messages();
    }
    if (sta_thread.joinable()) {
        sta_thread.join();
    }
    return setup_future.get();
}

std::vector<CameraId> AscomCamera::enumerate_cameras(bool include_fallback_defaults) {
    std::vector<CameraId> list;
    std::set<std::string> seen;

    enumerate_registry_root(HKEY_LOCAL_MACHINE, "SOFTWARE\\ASCOM\\Camera Drivers", KEY_WOW64_64KEY, list, seen);
    enumerate_registry_root(HKEY_LOCAL_MACHINE, "SOFTWARE\\ASCOM\\Camera Drivers", KEY_WOW64_32KEY, list, seen);
    enumerate_registry_root(HKEY_LOCAL_MACHINE, "SOFTWARE\\WOW6432Node\\ASCOM\\Camera Drivers", 0, list, seen);
    enumerate_registry_root(HKEY_CURRENT_USER,  "Software\\ASCOM\\Camera Drivers", 0, list, seen);

    if (list.empty() && include_fallback_defaults) {
        // Match Onyx OS get_ascom_cameras() default ProgIDs when ASCOM Platform registry entries are not populated
        const std::pair<const char*, const char*> defaults[] = {
            {"ASCOM.ASICamera1.Camera", "ASCOM: ASI Camera (1)"},
            {"ASCOM.ASICamera2.Camera", "ASCOM: ASI Camera (2)"},
            {"ASCOM.Simulator.Camera",  "ASCOM: OmniSim / V3 Simulator"},
            {"ASCOM.QHYCCD.Camera",     "ASCOM: QHYCCD-Cameras-Capture"}
        };
        for (const auto& [pid, name] : defaults) {
            list.push_back(CameraId{
                .driver = "ascom",
                .id = pid,
                .name = name
            });
        }
    }

    return list;
}

core::Result<CameraCaps> AscomCamera::open(const CameraId& id) {
    close();

    std::unique_lock<std::mutex> lock(state_mutex_);
    prog_id_ = id.id;
    // Strip "ASCOM:" prefix if present
    if (prog_id_.rfind("ASCOM:", 0) == 0) {
        prog_id_ = prog_id_.substr(6);
    }
    display_name_ = id.name.empty() ? ("ASCOM " + prog_id_) : id.name;

    active_settings_.exposure_us = 100000; // 100 ms default (clamped to driver ExposureMin/Max after connect)
    active_settings_.gain = std::nullopt;  // Read actual camera Gain/ISO index on connect instead of forcing 100
    active_settings_.wb_red = 50;
    active_settings_.wb_blue = 50;
    active_settings_.binning = 1;
    active_settings_.bit_depth = 16;

    auto open_promise = std::make_shared<std::promise<core::Result<CameraCaps>>>();
    auto open_future = open_promise->get_future();
    auto cancel_gate = std::make_shared<OpenCancelGate>();
    const std::string pid_copy = prog_id_;

    worker_running_.store(true);
    is_streaming_.store(false);
    is_disconnected_.store(false);

    worker_thread_ = std::thread(&AscomCamera::camera_worker_loop, this, open_promise, cancel_gate, pid_copy);
    lock.unlock();

    // Wait for the dedicated STA worker thread to connect once (pumping Windows messages so UI never shows "Not Responding")
    auto start_wait = std::chrono::steady_clock::now();
    while (open_future.wait_for(std::chrono::milliseconds(15)) != std::future_status::ready) {
        pump_sta_messages();
        auto elapsed_s = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - start_wait).count();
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
            return core::Result<CameraCaps>::err(
                core::ErrorCode::Timeout,
                "ASCOM DSLR/CCD driver connection timed out: " + pid_copy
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

    SABIT_LOG_INFO("Connected ASCOM Camera (Single Persistent STA Session): ", caps_.model, " (", caps_.max_width, "x", caps_.max_height, ")");
    return res;
}

void AscomCamera::close() {
    is_streaming_.store(false);
    worker_running_.store(false);
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (is_open_.exchange(false)) {
        g_connected_ascom_count.fetch_sub(1);
    }
    source_width_ = 0;
    source_height_ = 0;
    source_pixel_format_.clear();
    capture_width_ = 0;
    capture_height_ = 0;
    gain_names_.clear();
    uses_gain_index_ = false;
    is_dslr_raw_mode_ = false;
}

CameraCaps AscomCamera::caps() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return caps_;
}

CameraStatus AscomCamera::status() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    CameraStatus s{};
    s.is_connected = is_open_.load() && !is_disconnected_.load();
    s.is_streaming = is_streaming_.load();
    s.actual_fps = actual_fps_;
    s.frames_captured = frames_captured_;
    s.frames_dropped_hw = frames_dropped_hw_;
    s.sensor_temp_c = sensor_temp_c_;
    s.cooler_power_percent = cooler_power_pct_;
    s.source_width = source_width_;
    s.source_height = source_height_;
    s.source_fps = 0.0;
    s.source_pixel_format = source_pixel_format_;
    s.capture_width = capture_width_;
    s.capture_height = capture_height_;
    return s;
}

core::Result<CameraSettings> AscomCamera::apply(const CameraSettings& settings) {
    if (!is_open_.load()) {
        return core::Result<CameraSettings>::err(core::ErrorCode::InvalidState, "ASCOM Camera is not open");
    }

    int64_t min_exp_us = 100;
    int64_t max_exp_us = 3600000000LL;
    double min_g = 0.0;
    double max_g = 1000.0;
    size_t gains_cnt = 0;
    {
        std::lock_guard<std::mutex> slk(state_mutex_);
        min_exp_us = std::max<int64_t>(100, caps_.min_exposure_us);
        max_exp_us = std::max<int64_t>(min_exp_us, caps_.max_exposure_us);
        min_g = caps_.min_gain;
        max_g = caps_.max_gain;
        gains_cnt = gain_names_.size();
    }

    {
        std::lock_guard<std::mutex> lock(cmd_mutex_);
        if (settings.exposure_us.has_value()) {
            active_settings_.exposure_us = std::clamp<int64_t>(*settings.exposure_us, min_exp_us, max_exp_us);
        }
        if (settings.gain.has_value()) {
            active_settings_.gain = static_cast<double>(clamp_ascom_gain(*settings.gain, min_g, max_g, gains_cnt));
        }
        if (settings.wb_red.has_value()) {
            active_settings_.wb_red = std::clamp(*settings.wb_red, 0, 100);
        }
        if (settings.wb_blue.has_value()) {
            active_settings_.wb_blue = std::clamp(*settings.wb_blue, 0, 100);
        }
        if (settings.auto_exposure.has_value()) {
            active_settings_.auto_exposure = *settings.auto_exposure;
        }
        if (settings.auto_gain.has_value()) {
            active_settings_.auto_gain = *settings.auto_gain;
        }
        if (settings.bit_depth.has_value()) {
            active_settings_.bit_depth = (*settings.bit_depth == 8) ? 8 : 16;
        }

        if (settings.binning.has_value()) {
            active_settings_.binning = std::clamp(*settings.binning, 1, 4);
        }
        if (settings.cooler.has_value()) {
            active_settings_.cooler = settings.cooler;
        }

        // Coalesce pending commands without dropping previously queued fields
        while (!cmd_queue_.empty()) {
            auto stale = std::move(cmd_queue_.front());
            cmd_queue_.pop();
            if (stale.promise) {
                stale.promise->set_value(core::Result<CameraSettings>::ok(active_settings_));
            }
        }
        cmd_queue_.push(Command{active_settings_, nullptr});
        return core::Result<CameraSettings>::ok(active_settings_);
    }
}

core::Result<CameraSettings> AscomCamera::execute_apply_com(void* disp_ptr, const CameraSettings& req) {
    IDispatch* disp = reinterpret_cast<IDispatch*>(disp_ptr);
    if (!disp) {
        return core::Result<CameraSettings>::err(core::ErrorCode::InvalidState, "ASCOM IDispatch null");
    }

    if (req.exposure_us.has_value()) {
        int64_t exp = *req.exposure_us;
        if (exp < 1 || exp > 3600000000LL) {
            return core::Result<CameraSettings>::err(core::ErrorCode::OutOfRange, "Exposure out of range");
        }
        int64_t min_us = std::max<int64_t>(1, caps_.min_exposure_us);
        int64_t max_us = std::max<int64_t>(min_us, caps_.max_exposure_us);
        active_settings_.exposure_us = std::clamp<int64_t>(exp, min_us, max_us);
    }

    if (req.gain.has_value()) {
        short g = clamp_ascom_gain(*req.gain, caps_.min_gain, caps_.max_gain, gain_names_.size());
        if (caps_.capabilities.can_control_gain) {
            std::string gain_err;
            HRESULT hr_g = com_put_short(disp, L"Gain", g, &gain_err);
            if (FAILED(hr_g) && !gain_err.empty()) {
                SABIT_LOG_WARN("[ASCOM] Gain=", g, " rejected by ", prog_id_, ": ", gain_err);
            }
        }
        active_settings_.gain = static_cast<double>(g);
    }

    if (req.binning.has_value()) {
        short bin = static_cast<short>(std::clamp(*req.binning, 1, 4));
        if (!active_settings_.binning.has_value() || *active_settings_.binning != bin) {
            HRESULT hr_bx = com_put_short(disp, L"BinX", bin);
            HRESULT hr_by = com_put_short(disp, L"BinY", bin);
            if (SUCCEEDED(hr_bx) && SUCCEEDED(hr_by)) {
                long num_x = std::max<long>(1, caps_.max_width / bin);
                long num_y = std::max<long>(1, caps_.max_height / bin);
                com_put_long(disp, L"StartX", 0);
                com_put_long(disp, L"StartY", 0);
                com_put_long(disp, L"NumX", num_x);
                com_put_long(disp, L"NumY", num_y);
                active_settings_.binning = bin;
                {
                    std::lock_guard<std::mutex> slk(state_mutex_);
                    capture_width_ = static_cast<int>(num_x);
                    capture_height_ = static_cast<int>(num_y);
                }
            } else {
                SABIT_LOG_WARN("[ASCOM] Binning ", bin, "x", bin, " rejected by ", prog_id_, " (keeping previous binning)");
            }
        }
    }

    if (req.bit_depth.has_value()) {
        active_settings_.bit_depth = (*req.bit_depth == 8) ? 8 : 16;
    }

    if (req.cooler.has_value()) {
        const auto& c = *req.cooler;
        com_put_bool(disp, L"CoolerOn", c.enabled);
        if (c.enabled && c.target_c.has_value()) {
            com_put_double(disp, L"SetCCDTemperature", *c.target_c);
        }
        active_settings_.cooler = c;
    }

    return core::Result<CameraSettings>::ok(active_settings_);
}

core::Result<void> AscomCamera::start(FrameCallback on_frame) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!is_open_.load() || !worker_running_.load()) {
        return core::Result<void>::err(core::ErrorCode::InvalidState, "ASCOM Camera is not open");
    }
    frame_callback_ = std::move(on_frame);
    frames_captured_ = 0;
    frames_dropped_hw_ = 0;
    is_streaming_.store(true);
    return core::Result<void>::ok();
}

void AscomCamera::stop() {
    is_streaming_.store(false);
}

void AscomCamera::camera_worker_loop(
    std::shared_ptr<std::promise<core::Result<CameraCaps>>> open_promise,
    std::shared_ptr<OpenCancelGate> cancel_gate,
    std::string pid_copy) {
    // Initialize COM in STA mode on the dedicated worker thread (required by ASCOM DSLR & CCD drivers)
    // NOTE: Do NOT touch `this` until `cancel_gate->attached` is acquired, so a 15s open() timeout can safely detach.
    HRESULT hr_init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    bool should_uninit = SUCCEEDED(hr_init);

    auto is_cancelled = [&]() -> bool {
        if (!cancel_gate) return false;
        std::lock_guard<std::mutex> glk(cancel_gate->mtx);
        return cancel_gate->cancelled;
    };

    CLSID clsid{};
    std::wstring w_prog_id = utf8_to_wide(pid_copy);
    if (FAILED(CLSIDFromProgID(w_prog_id.c_str(), &clsid))) {
        if (!is_cancelled() && open_promise) {
            open_promise->set_value(core::Result<CameraCaps>::err(
                core::ErrorCode::DriverMissing,
                "ASCOM ProgID not registered on this system: " + pid_copy
            ));
        }
        if (should_uninit) CoUninitialize();
        return;
    }

    IDispatch* disp = nullptr;
    HRESULT hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER | CLSCTX_LOCAL_SERVER, IID_IDispatch, reinterpret_cast<void**>(&disp));
    pump_sta_messages();
    if (FAILED(hr) || !disp) {
        char hr_buf[32];
        std::snprintf(hr_buf, sizeof(hr_buf), "0x%08lX", static_cast<unsigned long>(hr));
        SABIT_LOG_ERROR("[ASCOM] CoCreateInstance failed for ", pid_copy, " hr=", hr_buf);
        if (!is_cancelled() && open_promise) {
            open_promise->set_value(core::Result<CameraCaps>::err(
                core::ErrorCode::HardwareError,
                "Failed to instantiate ASCOM driver COM object: " + pid_copy + " (HRESULT " + hr_buf + ")"
            ));
        }
        if (should_uninit) CoUninitialize();
        return;
    }

    std::string connect_err;
    hr = com_put_bool(disp, L"Connected", true, &connect_err);
    pump_sta_messages();
    if (FAILED(hr) || !com_get_bool(disp, L"Connected", false)) {
        std::string formatted = format_ascom_error(pid_copy, "Connected = True", connect_err, static_cast<uint32_t>(hr));
        SABIT_LOG_ERROR("[ASCOM] ", formatted);
        disp->Release();
        if (!is_cancelled() && open_promise) {
            open_promise->set_value(core::Result<CameraCaps>::err(
                core::ErrorCode::HardwareError,
                formatted
            ));
        }
        if (should_uninit) CoUninitialize();
        return;
    }

    // Atomically attach to `this` — if open() already timed out, tear down COM locally without touching `this`!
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

    // Enable FastReadout if supported by CCD/CMOS/DSLR driver for smoother live preview
    com_put_bool(disp, L"FastReadout", true);
    pump_sta_messages();

    long cam_x = com_get_long(disp, L"CameraXSize", 1920);
    long cam_y = com_get_long(disp, L"CameraYSize", 1080);
    long max_bin_x = com_get_long(disp, L"MaxBinX", 4);
    bool can_set_temp = com_get_bool(disp, L"CanSetCCDTemperature", false);
    can_abort_exposure_ = com_get_bool(disp, L"CanAbortExposure", false);
    long sensor_type = com_get_long(disp, L"SensorType", 0); // 0=Mono, 1=Color (RGB planes), 2=RGGB, 3=CMYG, 4=CMYG2, 5=LRGB
    long bayer_off_x = 0;
    long bayer_off_y = 0;
    if (sensor_type == 2) {
        // ASCOM: BayerOffsetX/Y shift the RGGB mosaic origin (throws for non-Bayer sensors)
        bayer_off_x = com_get_long(disp, L"BayerOffsetX", 0);
        bayer_off_y = com_get_long(disp, L"BayerOffsetY", 0);
    }
    long raw_max_adu = com_get_long(disp, L"MaxADU", 65535);
    max_adu_ = (raw_max_adu > 0) ? static_cast<int32_t>(raw_max_adu) : 65535;
    const bool is_live_view_adu = (max_adu_ <= 255);

    // Read real driver ExposureMin / ExposureMax (in seconds -> microseconds)
    double drv_exp_min_s = 0.001;
    double drv_exp_max_s = 3600.0;
    int64_t min_exp_us = 1000;
    int64_t max_exp_us = 3600000000LL;
    if (com_get_double_checked(disp, L"ExposureMin", drv_exp_min_s) && drv_exp_min_s > 0.0) {
        min_exp_us = std::clamp<int64_t>(static_cast<int64_t>(std::llround(drv_exp_min_s * 1e6)), 100, 60000000LL);
    }
    if (com_get_double_checked(disp, L"ExposureMax", drv_exp_max_s) && drv_exp_max_s > 0.0) {
        max_exp_us = std::clamp<int64_t>(static_cast<int64_t>(std::llround(drv_exp_max_s * 1e6)), min_exp_us, 3600000000LL);
    }

    // Read ASCOM Gain mode: either Gains string array (ISO index 0..N-1 on DSLR) or numeric GainMin..GainMax
    gain_names_ = com_get_string_list(disp, L"Gains");
    uses_gain_index_ = !gain_names_.empty();
    long gain_min = 0;
    long gain_max = 400;
    bool gain_ctrl_supported = true;
    if (uses_gain_index_) {
        gain_min = 0;
        gain_max = static_cast<long>(gain_names_.size() - 1);
        SABIT_LOG_INFO("[ASCOM] Gains/ISO index list detected (", gain_names_.size(),
                       " entries, index 0..", gain_max, ": ", gain_names_.front(), "..", gain_names_.back(), ")");
    } else {
        long gmin = 0, gmax = 0;
        bool has_gmin = com_get_long_checked(disp, L"GainMin", gmin);
        bool has_gmax = com_get_long_checked(disp, L"GainMax", gmax);
        if (has_gmin && has_gmax && gmax >= gmin) {
            gain_min = gmin;
            gain_max = gmax;
        } else {
            long cur_g = 0;
            if (com_get_long_checked(disp, L"Gain", cur_g)) {
                gain_min = 0;
                gain_max = std::max<long>(100, cur_g);
            } else {
                gain_ctrl_supported = false;
                gain_min = 0;
                gain_max = 0;
            }
        }
    }

    // Read current camera Gain/ISO index so initial apply never pushes an invalid hardcoded 100
    long initial_gain_val = gain_min;
    if (com_get_long_checked(disp, L"Gain", initial_gain_val)) {
        initial_gain_val = static_cast<long>(clamp_ascom_gain(
            static_cast<double>(initial_gain_val),
            static_cast<double>(gain_min),
            static_cast<double>(gain_max),
            gain_names_.size()
        ));
    }

    const std::string low_prog = lower_copy(prog_id_);
    const std::string low_name = lower_copy(display_name_);
    const bool is_dslr_driver = (low_prog.find("dslr") != std::string::npos ||
                                 low_name.find("dslr") != std::string::npos ||
                                 low_name.find("canon") != std::string::npos ||
                                 low_name.find("nikon") != std::string::npos);
    is_dslr_raw_mode_ = (is_dslr_driver && !is_live_view_adu);
    if (is_dslr_raw_mode_) {
        SABIT_LOG_WARN("[ASCOM DSLR] Connected in RAW shutter mode (MaxADU=", max_adu_,
                       ", LiveViewCaptureMode=false). Enforcing safe shutter cooldown pacing; enable LiveViewCaptureMode in ASCOM Driver Setup for continuous live preview.");
    }

    std::string pix_fmt = is_live_view_adu
        ? "LIVEVIEW8"
        : ((sensor_type == 1) ? "RGB16" : ((sensor_type == 2) ? "RGGB16" : "MONO16"));

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        caps_.model = display_name_;
        caps_.serial = prog_id_;
        caps_.driver = "ascom";
        caps_.sdk_version = "ASCOM COM Camera V2/V3";
        caps_.max_width = (cam_x > 0) ? static_cast<int>(cam_x) : 1920;
        caps_.max_height = (cam_y > 0) ? static_cast<int>(cam_y) : 1080;
        caps_.min_exposure_us = min_exp_us;
        caps_.max_exposure_us = max_exp_us;
        caps_.min_gain = static_cast<double>(gain_min);
        caps_.max_gain = static_cast<double>(gain_max);
        caps_.has_cooler = can_set_temp;
        // Only full-colour (1) and RGGB Bayer (2) sensors can be rendered as RGB;
        // CMYG / LRGB mosaics are treated as monochrome luminance.
        caps_.is_color = (sensor_type == 1 || sensor_type == 2);
        caps_.bayer = (sensor_type == 2)
            ? imaging::shift_bayer_pattern(core::BayerPattern::RGGB,
                                           static_cast<int>(bayer_off_x), static_cast<int>(bayer_off_y))
            : core::BayerPattern::None;

        source_width_ = caps_.max_width;
        source_height_ = caps_.max_height;
        source_pixel_format_ = pix_fmt;
        capture_width_ = source_width_;
        capture_height_ = source_height_;

        caps_.active_source_width = source_width_;
        caps_.active_source_height = source_height_;
        caps_.active_source_fps = 0.0;
        caps_.active_pixel_format = source_pixel_format_;
        caps_.supported_modes = {VideoMode{source_width_, source_height_, 0.0, source_pixel_format_}};

        caps_.supported_bins.clear();
        for (int b = 1; b <= std::clamp<int>(static_cast<int>(max_bin_x), 1, 4); ++b) {
            caps_.supported_bins.push_back(b);
        }
        caps_.supported_bit_depths = {8, 16};

        caps_.capabilities.can_control_exposure = true;
        caps_.capabilities.can_control_gain = gain_ctrl_supported;
        caps_.capabilities.can_control_wb = caps_.is_color;
        caps_.capabilities.can_control_roi = true;
        caps_.capabilities.can_control_pixel_format = true;
        caps_.capabilities.has_hardware_exposure = !is_live_view_adu;
        caps_.capabilities.has_hardware_gain = gain_ctrl_supported && !is_live_view_adu;
        caps_.capabilities.has_software_fallback = is_live_view_adu;
        caps_.capabilities.can_auto_exposure = false;
        caps_.capabilities.can_auto_gain = false;
        caps_.capabilities.can_crop_dslr_aspect = is_live_view_adu;
        caps_.capabilities.can_select_resolution = false;

        active_settings_.exposure_us = std::clamp<int64_t>(
            active_settings_.exposure_us.value_or(100000), min_exp_us, max_exp_us);
        active_settings_.gain = static_cast<double>(initial_gain_val);

        if (!is_open_) {
            is_open_ = true;
            g_connected_ascom_count.fetch_add(1);
        }
    }

    // Apply initial binning/ROI settings without overwriting camera's current Gain/ISO unless user changes it
    CameraSettings init_req = active_settings_;
    init_req.gain = std::nullopt;
    active_settings_.binning = std::nullopt;
    execute_apply_com(disp, init_req);
    pump_sta_messages();

    if (open_promise) {
        open_promise->set_value(core::Result<CameraCaps>::ok(caps_));
        open_promise.reset();
    }

    uint64_t seq = 0;
    auto last_fps_time = std::chrono::steady_clock::now();
    auto last_temp_time = std::chrono::steady_clock::now() - std::chrono::seconds(5);
    auto last_warn_time = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    uint64_t suppressed_warns = 0;
    uint64_t frames_in_second = 0;

    while (worker_running_.load()) {
        pump_sta_messages();

        // 1. Apply pending hardware commands on the COM thread
        {
            std::unique_lock<std::mutex> lock(cmd_mutex_);
            while (!cmd_queue_.empty()) {
                auto cmd = std::move(cmd_queue_.front());
                cmd_queue_.pop();
                lock.unlock();

                auto res = execute_apply_com(disp, cmd.settings);
                pump_sta_messages();
                if (cmd.promise) {
                    cmd.promise->set_value(res);
                }
                lock.lock();
            }
        }

        if (!is_streaming_.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            continue;
        }

        CameraSettings cur_settings{};
        {
            std::lock_guard<std::mutex> lock(cmd_mutex_);
            cur_settings = active_settings_;
        }

        double min_drv_s = static_cast<double>(std::max<int64_t>(100, caps_.min_exposure_us)) / 1e6;
        double max_drv_s = static_cast<double>(std::max<int64_t>(caps_.min_exposure_us, caps_.max_exposure_us)) / 1e6;
        double exp_sec = static_cast<double>(cur_settings.exposure_us.value_or(100000)) / 1e6;
        if (is_live_view_adu) {
            exp_sec = std::max(0.001, min_drv_s); // minimal duration for ASCOM.DSLR live view frame grab
        } else {
            exp_sec = std::clamp(exp_sec, std::max(0.001, min_drv_s), max_drv_s);
        }

        std::string start_err;
        HRESULT hr_start = com_call_start_exposure(disp, exp_sec, true, &start_err);
        if (FAILED(hr_start)) {
            auto now_warn = std::chrono::steady_clock::now();
            if (std::chrono::duration_cast<std::chrono::seconds>(now_warn - last_warn_time).count() >= 5) {
                SABIT_LOG_WARN("[ASCOM] ", format_ascom_error(prog_id_, "StartExposure", start_err, static_cast<uint32_t>(hr_start)),
                               " (suppressed: ", suppressed_warns, ")");
                last_warn_time = now_warn;
                suppressed_warns = 0;
            } else {
                ++suppressed_warns;
            }
            pump_sta_messages();
            std::this_thread::sleep_for(std::chrono::milliseconds(is_dslr_raw_mode_ ? 500 : 50));
            continue;
        }

        // Wait until ImageReady is True, pumping STA messages and watching for abort/settings changes
        auto exp_start = std::chrono::steady_clock::now();
        const double max_wait_s = std::max(6.0, exp_sec * 2.5 + 8.0);
        bool exposure_aborted = false;

        while (worker_running_.load() && is_streaming_.load()) {
            pump_sta_messages();
            if (com_get_bool(disp, L"ImageReady", false)) {
                break;
            }

            // If user changed settings during a long DSLR/CCD exposure (> 300ms), apply immediately
            {
                std::unique_lock<std::mutex> lock(cmd_mutex_);
                if (!cmd_queue_.empty()) {
                    auto cmd = std::move(cmd_queue_.front());
                    cmd_queue_.pop();
                    lock.unlock();

                    double prev_exp_s = exp_sec;
                    auto res = execute_apply_com(disp, cmd.settings);
                    if (cmd.promise) {
                        cmd.promise->set_value(res);
                    }
                    double new_exp_s = static_cast<double>(active_settings_.exposure_us.value_or(100000)) / 1e6;
                    if (prev_exp_s > 0.35 && new_exp_s < prev_exp_s * 0.6 && can_abort_exposure_) {
                        com_call_void_method(disp, L"AbortExposure");
                        pump_sta_messages();
                        exposure_aborted = true;
                        break;
                    }
                }
            }

            auto waited_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - exp_start).count();
            if (waited_s > max_wait_s) {
                auto now_warn = std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::seconds>(now_warn - last_warn_time).count() >= 5) {
                    SABIT_LOG_WARN("[ASCOM] Exposure wait timed out after ", waited_s, "s on: ", prog_id_, " (suppressed: ", suppressed_warns, ")");
                    last_warn_time = now_warn;
                    suppressed_warns = 0;
                } else {
                    ++suppressed_warns;
                }
                if (can_abort_exposure_) {
                    com_call_void_method(disp, L"AbortExposure");
                }
                exposure_aborted = true;
                break;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        if (!worker_running_.load() || !is_streaming_.load()) {
            if (can_abort_exposure_) {
                com_call_void_method(disp, L"AbortExposure");
                pump_sta_messages();
            }
            continue;
        }
        if (exposure_aborted) {
            continue;
        }

        // Retrieve ImageArray SAFEARRAY
        VARIANT var_img;
        if (SUCCEEDED(com_get_property(disp, L"ImageArray", &var_img))) {
            SAFEARRAY* psa = nullptr;
            if ((var_img.vt & VT_ARRAY) && var_img.parray) {
                psa = var_img.parray;
            } else if (var_img.vt == (VT_BYREF | VT_VARIANT) && var_img.pvarVal && (var_img.pvarVal->vt & VT_ARRAY)) {
                psa = var_img.pvarVal->parray;
            }

            if (psa) {
                UINT dims = SafeArrayGetDim(psa);
                if (dims >= 2) {
                    long lb1 = 0, ub1 = -1, lb2 = 0, ub2 = -1, lb3 = 0, ub3 = -1;
                    HRESULT hr_b1 = SafeArrayGetLBound(psa, 1, &lb1);
                    HRESULT hr_b2 = SafeArrayGetUBound(psa, 1, &ub1);
                    HRESULT hr_b3 = SafeArrayGetLBound(psa, 2, &lb2);
                    HRESULT hr_b4 = SafeArrayGetUBound(psa, 2, &ub2);
                    HRESULT hr_b5 = S_OK, hr_b6 = S_OK;
                    if (dims >= 3) {
                        hr_b5 = SafeArrayGetLBound(psa, 3, &lb3);
                        hr_b6 = SafeArrayGetUBound(psa, 3, &ub3);
                    }
                    if (FAILED(hr_b1) || FAILED(hr_b2) || FAILED(hr_b3) || FAILED(hr_b4) || FAILED(hr_b5) || FAILED(hr_b6)) {
                        VariantClear(&var_img);
                        continue;
                    }

                    int d1 = static_cast<int>(ub1 - lb1 + 1);
                    int d2 = static_cast<int>(ub2 - lb2 + 1);
                    int d3 = (dims >= 3) ? static_cast<int>(ub3 - lb3 + 1) : 1;

                    // Determine width, height, and channels (handles both [W][H], [W][H][3], and [3][W][H] DSLR arrays)
                    int w = d1;
                    int h = d2;
                    int ch = 1;
                    bool plane_major_rgb = false; // true if [W][H][3], false if [3][W][H]
                    if (dims >= 3) {
                        if (d3 == 3) {
                            w = d1;
                            h = d2;
                            ch = 3;
                            plane_major_rgb = true;
                        } else if (d1 == 3) {
                            ch = 3;
                            w = d2;
                            h = d3;
                            plane_major_rgb = false;
                        }
                    }

                    if (w > 0 && h > 0 && w <= 32768 && h <= 32768) {
                        void* raw_ptr = nullptr;
                        if (SUCCEEDED(SafeArrayAccessData(psa, &raw_ptr)) && raw_ptr) {
                            int bd = active_settings_.bit_depth.value_or(16);
                            core::Frame frame = core::Frame::create_allocated(w, h, ch, bd);
                            if (!frame.is_valid()) {
                                SafeArrayUnaccessData(psa);
                                VariantClear(&var_img);
                                continue;
                            }
                            frame.seq = ++seq;
                            // Binned Bayer data is no longer a valid colour mosaic; show it as luminance
                            const bool binned = active_settings_.binning.value_or(1) > 1;
                            frame.bayer = (ch == 3 || binned) ? core::BayerPattern::None : caps_.bayer;

                            VARTYPE elem_vt = VT_EMPTY;
                            if (FAILED(SafeArrayGetVartype(psa, &elem_vt)) || elem_vt == VT_EMPTY) {
                                const VARTYPE src_vt = (var_img.vt == (VT_BYREF | VT_VARIANT) && var_img.pvarVal)
                                    ? var_img.pvarVal->vt
                                    : var_img.vt;
                                elem_vt = static_cast<VARTYPE>(src_vt & ~VT_ARRAY & ~VT_BYREF);
                            }
                            uint16_t* dst = frame.pixels.get();

                            const size_t pixel_count = static_cast<size_t>(w) * static_cast<size_t>(h);
                            const size_t total_samples = pixel_count * static_cast<size_t>(ch);
                            const int32_t sample_max_adu = (elem_vt == VT_UI1 || elem_vt == VT_I1 || (elem_vt == VT_EMPTY && psa->cbElements == 1))
                                ? std::min<int32_t>(max_adu_, 255)
                                : max_adu_;

                            auto read_sample = [&](size_t idx) -> uint16_t {
                                int32_t v = 0;
                                if ((elem_vt == VT_I4 || elem_vt == VT_INT || elem_vt == VT_UI4 || (elem_vt == VT_EMPTY && psa->cbElements == 4)) && psa->cbElements >= sizeof(int32_t)) {
                                    v = static_cast<const int32_t*>(raw_ptr)[idx];
                                } else if ((elem_vt == VT_UI2 || (elem_vt == VT_EMPTY && psa->cbElements == 2)) && psa->cbElements >= sizeof(uint16_t)) {
                                    v = static_cast<int32_t>(static_cast<const uint16_t*>(raw_ptr)[idx]);
                                } else if (elem_vt == VT_I2 && psa->cbElements >= sizeof(int16_t)) {
                                    v = static_cast<int32_t>(static_cast<const int16_t*>(raw_ptr)[idx]);
                                } else if ((elem_vt == VT_UI1 || elem_vt == VT_I1 || (elem_vt == VT_EMPTY && psa->cbElements == 1)) && psa->cbElements >= 1) {
                                    v = static_cast<int32_t>(static_cast<const uint8_t*>(raw_ptr)[idx]);
                                } else if (elem_vt == VT_R8 && psa->cbElements >= sizeof(double)) {
                                    v = static_cast<int32_t>(std::lround(static_cast<const double*>(raw_ptr)[idx]));
                                } else if (elem_vt == VT_VARIANT && psa->cbElements >= sizeof(VARIANT)) {
                                    const VARIANT& var = static_cast<const VARIANT*>(raw_ptr)[idx];
                                    if (var.vt == VT_I4 || var.vt == VT_INT) v = var.lVal;
                                    else if (var.vt == VT_I2) v = var.iVal;
                                    else if (var.vt == VT_UI2) v = var.uiVal;
                                    else if (var.vt == VT_UI1) v = var.bVal;
                                    else if (var.vt == VT_R8) v = static_cast<int32_t>(std::lround(var.dblVal));
                                }
                                return scale_to_u16(v, sample_max_adu);
                            };

                            float trim_mult = 1.0f;
                            if (is_live_view_adu) {
                                int64_t exp_us = cur_settings.exposure_us.value_or(33333);
                                float ratio = static_cast<float>(exp_us) / 33333.0f;
                                trim_mult *= std::clamp(std::sqrt(ratio), 0.15f, 6.0f);
                                double g_db = cur_settings.gain.value_or(0.0);
                                if (g_db > 0.0) {
                                    trim_mult *= std::pow(10.0f, static_cast<float>(g_db) / 200.0f);
                                }
                            }

                            if (ch == 1) {
                                // Unsigned VT_UI2 only for raw memcpy (VT_I2 signed values must clamp negatives via read_sample!)
                                if (trim_mult == 1.0f && sample_max_adu > 255 && (elem_vt == VT_UI2 || (elem_vt == VT_EMPTY && psa->cbElements == 2))) {
                                    std::memcpy(dst, raw_ptr, total_samples * sizeof(uint16_t));
                                } else {
                                    for (size_t i = 0; i < total_samples; ++i) {
                                        uint16_t s = read_sample(i);
                                        if (trim_mult != 1.0f) {
                                            s = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(s * trim_mult), 0, 65535));
                                        }
                                        dst[i] = s;
                                    }
                                }

                                // Software white balance on the raw mosaic (R and B sites) for Bayer sensors
                                if (frame.bayer != core::BayerPattern::None) {
                                    const int wr = cur_settings.wb_red.value_or(50);
                                    const int wbl = cur_settings.wb_blue.value_or(50);
                                    if (wr != 50 || wbl != 50) {
                                        const float wb_r = 1.0f + (wr - 50) * 0.015f;
                                        const float wb_b = 1.0f + (wbl - 50) * 0.015f;
                                        // Colour at the four 2x2 sites: 0=R, 1=G, 2=B
                                        int site[2][2] = {{0, 1}, {1, 2}};
                                        switch (frame.bayer) {
                                            case core::BayerPattern::BGGR: site[0][0] = 2; site[0][1] = 1; site[1][0] = 1; site[1][1] = 0; break;
                                            case core::BayerPattern::GRBG: site[0][0] = 1; site[0][1] = 0; site[1][0] = 2; site[1][1] = 1; break;
                                            case core::BayerPattern::GBRG: site[0][0] = 1; site[0][1] = 2; site[1][0] = 0; site[1][1] = 1; break;
                                            default: break;
                                        }
                                        for (int yy = 0; yy < h; ++yy) {
                                            uint16_t* row = dst + static_cast<size_t>(yy) * w;
                                            for (int xx = 0; xx < w; ++xx) {
                                                const int c = site[yy & 1][xx & 1];
                                                if (c == 1) continue;
                                                const float m = (c == 0) ? wb_r : wb_b;
                                                row[xx] = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(row[xx] * m), 0, 65535));
                                            }
                                        }
                                    }
                                }
                            } else {
                                // 3-channel RGB DSLR frame (apply software WB & software exposure trim multipliers if adjusted)
                                float wb_r = 1.0f + (cur_settings.wb_red.value_or(50) - 50) * 0.015f;
                                float wb_b = 1.0f + (cur_settings.wb_blue.value_or(50) - 50) * 0.015f;
                                for (size_t i = 0; i < pixel_count; ++i) {
                                    uint16_t r_val = 0, g_val = 0, b_val = 0;
                                    if (plane_major_rgb) {
                                        r_val = read_sample(i);
                                        g_val = read_sample(pixel_count + i);
                                        b_val = read_sample(pixel_count * 2 + i);
                                    } else {
                                        r_val = read_sample(i * 3 + 0);
                                        g_val = read_sample(i * 3 + 1);
                                        b_val = read_sample(i * 3 + 2);
                                    }
                                    if (trim_mult != 1.0f) {
                                        r_val = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(r_val * trim_mult), 0, 65535));
                                        g_val = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(g_val * trim_mult), 0, 65535));
                                        b_val = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(b_val * trim_mult), 0, 65535));
                                    }
                                    dst[i * 3 + 0] = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(r_val * wb_r), 0, 65535));
                                    dst[i * 3 + 1] = g_val;
                                    dst[i * 3 + 2] = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(b_val * wb_b), 0, 65535));
                                }
                            }

                            SafeArrayUnaccessData(psa);

                            auto now = std::chrono::steady_clock::now();
                            if (caps_.has_cooler && std::chrono::duration_cast<std::chrono::milliseconds>(now - last_temp_time).count() >= 2000) {
                                sensor_temp_c_ = com_get_double(disp, L"CCDTemperature", sensor_temp_c_);
                                cooler_power_pct_ = static_cast<int>(com_get_double(disp, L"CoolerPower", 0.0));
                                last_temp_time = now;
                            }

                            frame.sensor_temp_c = sensor_temp_c_;
                            frame.exposure_us = cur_settings.exposure_us.value_or(100000);
                            frame.gain = cur_settings.gain.value_or(caps_.min_gain);
                            frame.binning = cur_settings.binning.value_or(1);
                            frame.source_width = source_width_;
                            frame.source_height = source_height_;
                            frame.source_fps = 0.0;
                            frame.timestamp_utc = core::Clock::now_utc();
                            frame.clock_sync = core::Clock::get_sync();

                            {
                                std::lock_guard<std::mutex> slk(state_mutex_);
                                capture_width_ = w;
                                capture_height_ = h;
                                ++frames_captured_;
                            }
                            ++frames_in_second;

                            auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_fps_time).count();
                            if (elapsed >= 1000) {
                                actual_fps_ = (static_cast<double>(frames_in_second) * 1000.0) / elapsed;
                                frames_in_second = 0;
                                last_fps_time = now;
                            }

                            if (frame_callback_) {
                                frame_callback_(frame);
                            }
                        }
                    }
                }
            }
            VariantClear(&var_img);
        }

        // Protect DSLR mechanical shutter when running in non-LiveView RAW capture mode
        if (is_dslr_raw_mode_) {
            for (int i = 0; i < 30 && worker_running_.load() && is_streaming_.load(); ++i) {
                pump_sta_messages();
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

    if (can_abort_exposure_) {
        com_call_void_method(disp, L"AbortExposure");
    }
    com_put_bool(disp, L"Connected", false);
    pump_sta_messages();
    disp->Release();
    if (should_uninit) CoUninitialize();
}

} // namespace sabit::camera
