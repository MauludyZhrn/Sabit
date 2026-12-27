#include "src/camera/uvc/uvc_camera.h"
#include "src/core/clock.h"
#include "src/core/logger.h"

#include <windows.h>
#include <dshow.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <strmif.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <map>
#include <set>
#include <tuple>

#ifndef MF_LOW_LATENCY
// {9C27891A-ED7A-40E1-88E8-B22727A024EE}
static const GUID SABIT_MF_LOW_LATENCY = {0x9c27891a, 0xed7a, 0x40e1, {0x88, 0xe8, 0xb2, 0x27, 0x27, 0xa0, 0x24, 0xee}};
#define MF_LOW_LATENCY SABIT_MF_LOW_LATENCY
#endif

namespace sabit::camera {

namespace {

struct MFScope {
    bool com_owned{false};
    bool mf_started{false};
    MFScope() {
        HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
        com_owned = (hr == S_OK || hr == S_FALSE);
        mf_started = SUCCEEDED(MFStartup(MF_VERSION));
    }
    ~MFScope() {
        if (mf_started) MFShutdown();
        if (com_owned) CoUninitialize();
    }
};

std::string normalize_device_name(std::string s) {
    // Normalize full-width ampersand (\xEF\xBC\x86) to standard ASCII '&'
    const std::string fw_amp = "\xEF\xBC\x86";
    size_t pos = 0;
    while ((pos = s.find(fw_amp, pos)) != std::string::npos) {
        s.replace(pos, fw_amp.length(), "&");
        pos += 1;
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

std::string lower_ascii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string wide_to_utf8_clean(const WCHAR* wstr) {
    if (!wstr || !*wstr) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, NULL, 0, NULL, NULL);
    if (needed <= 1) return {};
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), needed, NULL, NULL);
    return normalize_device_name(out);
}

std::string subtype_to_string(const GUID& sub) {
    if (IsEqualGUID(sub, MFVideoFormat_YUY2)) return "YUY2";
    if (IsEqualGUID(sub, MFVideoFormat_MJPG)) return "MJPG";
    if (IsEqualGUID(sub, MFVideoFormat_NV12)) return "NV12";
    if (IsEqualGUID(sub, MFVideoFormat_RGB32)) return "RGB32";
    if (IsEqualGUID(sub, MFVideoFormat_ARGB32)) return "ARGB32";
    if (IsEqualGUID(sub, MFVideoFormat_RGB24)) return "RGB24";

    char fcc[5] = {
        static_cast<char>(sub.Data1 & 0xFF),
        static_cast<char>((sub.Data1 >> 8) & 0xFF),
        static_cast<char>((sub.Data1 >> 16) & 0xFF),
        static_cast<char>((sub.Data1 >> 24) & 0xFF),
        '\0'
    };
    bool printable = true;
    for (int i = 0; i < 4; ++i) {
        unsigned char ch = static_cast<unsigned char>(fcc[i]);
        if (!std::isalnum(ch) && ch != ' ') {
            printable = false;
            break;
        }
    }
    if (printable) {
        std::string s(fcc);
        while (!s.empty() && s.back() == ' ') s.pop_back();
        if (!s.empty()) return s;
    }
    return "RAW";
}

int pixel_format_priority(const std::string& fmt) {
    if (fmt == "YUY2") return 100;
    if (fmt == "NV12") return 90;
    if (fmt == "RGB32" || fmt == "ARGB32") return 80;
    if (fmt == "RGB24") return 75;
    if (fmt == "MJPG") return 70;
    if (fmt == "I420" || fmt == "IYUV" || fmt == "UYVY") return 60;
    return 30;
}

std::pair<int, int> compute_uvc_capture_dims(int src_w, int src_h, bool crop_dslr_pillarbox) {
    if (crop_dslr_pillarbox && src_w > 100 && src_h > 100) {
        int target_w = static_cast<int>(std::round(src_h * 1.5));
        target_w -= (target_w % 2);
        if (target_w > 0 && target_w < src_w) {
            return {target_w, src_h};
        }
    }
    return {src_w, src_h};
}

void set_mf_frame_rate(IMFMediaType* pType, double fps) {
    if (!pType || fps < 1.0 || fps > 240.0 || !std::isfinite(fps)) return;
    double rounded = std::round(fps);
    if (std::abs(fps - rounded) < 0.05) {
        MFSetAttributeRatio(pType, MF_MT_FRAME_RATE, static_cast<UINT32>(rounded), 1);
    } else {
        UINT32 num = static_cast<UINT32>(std::lround(fps * 1000.0));
        MFSetAttributeRatio(pType, MF_MT_FRAME_RATE, num, 1000);
    }
}

void enum_registry_dshow_filters(HKEY root_key, REGSAM sam_view, std::vector<CameraId>& list, std::set<std::string>& seen_lower) {
    const WCHAR* subkey = L"SOFTWARE\\Classes\\CLSID\\{860BB310-5D01-11d0-BD3B-00A0C911CE86}\\Instance";
    HKEY hInst = NULL;
    if (RegOpenKeyExW(root_key, subkey, 0, KEY_READ | sam_view, &hInst) != ERROR_SUCCESS) {
        return;
    }
    WCHAR child_name[256];
    DWORD idx = 0;
    while (true) {
        DWORD child_len = 256;
        if (RegEnumKeyExW(hInst, idx++, child_name, &child_len, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
            break;
        }
        HKEY hItem = NULL;
        if (RegOpenKeyExW(hInst, child_name, 0, KEY_READ | sam_view, &hItem) == ERROR_SUCCESS) {
            WCHAR fname[256] = {};
            DWORD cb = sizeof(fname);
            DWORD type = 0;
            if (RegQueryValueExW(hItem, L"FriendlyName", NULL, &type, reinterpret_cast<LPBYTE>(fname), &cb) == ERROR_SUCCESS &&
                (type == REG_SZ || type == REG_EXPAND_SZ)) {
                std::string clean = wide_to_utf8_clean(fname);
                std::string key = lower_ascii(clean);
                if (!clean.empty() && seen_lower.find(key) == seen_lower.end()) {
                    seen_lower.insert(key);
                    list.push_back(CameraId{
                        .driver = "uvc",
                        .id = "dshow:" + clean,
                        .name = clean
                    });
                }
            }
            RegCloseKey(hItem);
        }
    }
    RegCloseKey(hInst);
}

void enum_registry_pnp_video_classes(std::vector<CameraId>& list, std::set<std::string>& seen_lower) {
    // KSCATEGORY_VIDEO and KSCATEGORY_VIDEO_CAMERA store all connected & historical video capture hardware
    const WCHAR* class_paths[] = {
        L"SYSTEM\\CurrentControlSet\\Control\\DeviceClasses\\{6994AD05-93EF-11D0-A3CC-00A0C9223196}",
        L"SYSTEM\\CurrentControlSet\\Control\\DeviceClasses\\{e5323777-f976-4f5b-9b55-b94699c46e44}"
    };
    for (const WCHAR* base_path : class_paths) {
        HKEY hClass = NULL;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, base_path, 0, KEY_READ | KEY_WOW64_64KEY, &hClass) != ERROR_SUCCESS) {
            continue;
        }
        WCHAR dev_key_name[512];
        DWORD idx = 0;
        while (true) {
            DWORD dev_len = 512;
            if (RegEnumKeyExW(hClass, idx++, dev_key_name, &dev_len, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
                break;
            }
            std::wstring global_param = std::wstring(dev_key_name) + L"\\#GLOBAL\\Device Parameters";
            HKEY hParam = NULL;
            if (RegOpenKeyExW(hClass, global_param.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &hParam) == ERROR_SUCCESS) {
                WCHAR fname[256] = {};
                DWORD cb = sizeof(fname);
                DWORD type = 0;
                if (RegQueryValueExW(hParam, L"FriendlyName", NULL, &type, reinterpret_cast<LPBYTE>(fname), &cb) == ERROR_SUCCESS &&
                    (type == REG_SZ || type == REG_EXPAND_SZ)) {
                    std::string clean = wide_to_utf8_clean(fname);
                    std::string key = lower_ascii(clean);
                    if (!clean.empty() && seen_lower.find(key) == seen_lower.end()) {
                        seen_lower.insert(key);
                        list.push_back(CameraId{
                            .driver = "uvc",
                            .id = "pnp:" + clean,
                            .name = clean
                        });
                    }
                }
                RegCloseKey(hParam);
            }
        }
        RegCloseKey(hClass);
    }
}

} // namespace

UvcCamera::UvcCamera() {
    // MFStartup/MFShutdown is process-wide ref-counted; per-thread COM init/uninit is handled via MFScope
    // on each thread that enters open(), close(), execute_apply_hardware(), or worker_loop().
    mf_started_ = SUCCEEDED(MFStartup(MF_VERSION));
}

UvcCamera::~UvcCamera() {
    close();
    if (mf_started_) {
        MFShutdown();
        mf_started_ = false;
    }
}

void UvcCamera::release_mf_resources() {
    if (mf_reader_) {
        reinterpret_cast<IMFSourceReader*>(mf_reader_)->Release();
        mf_reader_ = nullptr;
    }
    if (mf_source_) {
        reinterpret_cast<IMFMediaSource*>(mf_source_)->Shutdown();
        reinterpret_cast<IMFMediaSource*>(mf_source_)->Release();
        mf_source_ = nullptr;
    }
}

std::vector<VideoMode> UvcCamera::deduplicate_modes(const std::vector<VideoMode>& raw_modes) {
    // Key: (width, height, rounded_fps) -> best VideoMode by pixel format priority
    std::map<std::tuple<int, int, int>, VideoMode> best_by_key;
    for (const auto& m : raw_modes) {
        if (m.width <= 0 || m.height <= 0) continue;
        VideoMode clean = m;
        if (!std::isfinite(clean.fps) || clean.fps < 0.0 || clean.fps > 240.0) {
            clean.fps = 0.0;
        }
        int fps_bucket = (clean.fps > 0.5) ? static_cast<int>(std::lround(clean.fps)) : 0;
        auto key = std::make_tuple(clean.width, clean.height, fps_bucket);
        auto it = best_by_key.find(key);
        if (it == best_by_key.end()) {
            best_by_key.emplace(key, std::move(clean));
        } else {
            int p_new = pixel_format_priority(clean.pixel_format);
            int p_old = pixel_format_priority(it->second.pixel_format);
            if (p_new > p_old || (p_new == p_old && clean.fps > it->second.fps)) {
                it->second = std::move(clean);
            }
        }
    }

    std::vector<VideoMode> result;
    result.reserve(best_by_key.size());
    for (auto& kv : best_by_key) {
        result.push_back(std::move(kv.second));
    }

    std::sort(result.begin(), result.end(), [](const VideoMode& a, const VideoMode& b) {
        const int64_t area_a = static_cast<int64_t>(a.width) * a.height;
        const int64_t area_b = static_cast<int64_t>(b.width) * b.height;
        if (area_a != area_b) return area_a > area_b;
        if (std::abs(a.fps - b.fps) > 0.25) return a.fps > b.fps;
        return pixel_format_priority(a.pixel_format) > pixel_format_priority(b.pixel_format);
    });

    return result;
}

std::vector<VideoMode> UvcCamera::build_resolution_fallback_order(
    const std::vector<VideoMode>& native_modes,
    int preferred_w,
    int preferred_h,
    double preferred_fps) {

    std::vector<VideoMode> modes = deduplicate_modes(native_modes);

    // If driver hides native media types, use a graceful multi-resolution ladder down to 480p
    if (modes.empty()) {
        std::vector<VideoMode> ladder;
        if (preferred_w > 0 && preferred_h > 0) {
            ladder.push_back(VideoMode{
                preferred_w, preferred_h,
                (preferred_fps >= 1.0 && preferred_fps <= 240.0) ? preferred_fps : 30.0,
                "YUY2"
            });
        }
        const VideoMode kDefaults[] = {
            {1920, 1080, 30.0, "YUY2"},
            {1280,  720, 30.0, "YUY2"},
            { 800,  600, 30.0, "YUY2"},
            { 720,  576, 25.0, "YUY2"},
            { 720,  480, 30.0, "YUY2"},
            { 640,  480, 30.0, "YUY2"}
        };
        for (const auto& d : kDefaults) {
            bool exists = false;
            for (const auto& m : ladder) {
                if (m.width == d.width && m.height == d.height) {
                    exists = true;
                    break;
                }
            }
            if (!exists) ladder.push_back(d);
        }
        return ladder;
    }

    auto auto_score = [](const VideoMode& m) -> int {
        int score = 0;
        const int64_t area = static_cast<int64_t>(m.width) * m.height;

        // Smooth real-time FPS is essential for live hilal focusing & AI tracking
        if (m.fps >= 24.0) score += 500;
        else if (m.fps >= 14.5) score += 360;
        else if (m.fps <= 0.1) score += 260;
        else if (m.fps >= 9.5) score += 160;

        // Resolution ranking without assuming 1080p exists (supports 480p-only devices naturally)
        if (m.width == 1920 && m.height == 1080) score += 400;
        else if (m.width == 1280 && m.height == 720) score += 340;
        else if (area > 1920LL * 1080LL) score += 280;
        else score += std::clamp<int>(static_cast<int>(area / 6000), 60, 360);

        score += pixel_format_priority(m.pixel_format);
        score += std::clamp<int>(static_cast<int>(std::lround(m.fps)), 0, 60);
        return score;
    };

    // Case A: Explicit requested resolution -> exact matches first, then graceful step-down fallback
    if (preferred_w > 0 && preferred_h > 0) {
        const int64_t pref_area = static_cast<int64_t>(preferred_w) * preferred_h;
        std::vector<VideoMode> exact;
        std::vector<VideoMode> step_down;
        std::vector<VideoMode> step_up;

        for (const auto& m : modes) {
            if (m.width == preferred_w && m.height == preferred_h) {
                exact.push_back(m);
            } else if (static_cast<int64_t>(m.width) * m.height <= pref_area) {
                step_down.push_back(m);
            } else {
                step_up.push_back(m);
            }
        }

        std::sort(exact.begin(), exact.end(), [preferred_fps](const VideoMode& a, const VideoMode& b) {
            if (preferred_fps >= 1.0) {
                double da = std::abs(a.fps - preferred_fps);
                double db = std::abs(b.fps - preferred_fps);
                if (std::abs(da - db) > 0.25) return da < db;
            } else if (std::abs(a.fps - b.fps) > 0.25) {
                return a.fps > b.fps;
            }
            return pixel_format_priority(a.pixel_format) > pixel_format_priority(b.pixel_format);
        });

        std::sort(step_down.begin(), step_down.end(), [&](const VideoMode& a, const VideoMode& b) {
            int64_t aa = static_cast<int64_t>(a.width) * a.height;
            int64_t ab = static_cast<int64_t>(b.width) * b.height;
            if (aa != ab) return aa > ab;
            return auto_score(a) > auto_score(b);
        });

        std::sort(step_up.begin(), step_up.end(), [&](const VideoMode& a, const VideoMode& b) {
            int64_t aa = static_cast<int64_t>(a.width) * a.height;
            int64_t ab = static_cast<int64_t>(b.width) * b.height;
            if (aa != ab) return aa < ab;
            return auto_score(a) > auto_score(b);
        });

        std::vector<VideoMode> ordered;
        ordered.reserve(modes.size());
        ordered.insert(ordered.end(), exact.begin(), exact.end());
        ordered.insert(ordered.end(), step_down.begin(), step_down.end());
        ordered.insert(ordered.end(), step_up.begin(), step_up.end());
        return ordered;
    }

    // Case B: Automatic mode selection based purely on device-advertised native modes
    std::sort(modes.begin(), modes.end(), [&](const VideoMode& a, const VideoMode& b) {
        int sa = auto_score(a);
        int sb = auto_score(b);
        if (sa != sb) return sa > sb;
        int64_t aa = static_cast<int64_t>(a.width) * a.height;
        int64_t ab = static_cast<int64_t>(b.width) * b.height;
        if (aa != ab) return aa > ab;
        return a.fps > b.fps;
    });

    return modes;
}

std::vector<CameraId> UvcCamera::enumerate_cameras() {
    std::vector<CameraId> list;
    std::set<std::string> seen_lower;
    MFScope scope;

    // 1. Active Media Foundation Video Capture Sources
    IMFAttributes* pAttributes = nullptr;
    if (SUCCEEDED(MFCreateAttributes(&pAttributes, 1))) {
        if (SUCCEEDED(pAttributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID))) {
            IMFActivate** ppDevices = nullptr;
            UINT32 count = 0;
            if (SUCCEEDED(MFEnumDeviceSources(pAttributes, &ppDevices, &count)) && count > 0) {
                for (UINT32 i = 0; i < count; ++i) {
                    WCHAR* name = nullptr;
                    UINT32 len = 0;
                    std::string friendly_name = "UVC Camera " + std::to_string(i);
                    if (SUCCEEDED(ppDevices[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &len)) && name) {
                        std::string clean = wide_to_utf8_clean(name);
                        if (!clean.empty()) friendly_name = clean;
                        CoTaskMemFree(name);
                    }
                    std::string key = lower_ascii(friendly_name);
                    if (seen_lower.find(key) == seen_lower.end()) {
                        seen_lower.insert(key);
                        list.push_back(CameraId{
                            .driver = "uvc",
                            .id = std::to_string(i),
                            .name = friendly_name
                        });
                    }
                    ppDevices[i]->Release();
                }
                CoTaskMemFree(ppDevices);
            }
        }
        pAttributes->Release();
    }

    // 2. DirectShow System Device Enumerator (CLSID_VideoInputDeviceCategory) — matches SharpCap DirectShow enumeration
    ICreateDevEnum* pDevEnum = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_SystemDeviceEnum, NULL, CLSCTX_INPROC_SERVER, IID_ICreateDevEnum, reinterpret_cast<void**>(&pDevEnum))) && pDevEnum) {
        IEnumMoniker* pEnum = nullptr;
        if (pDevEnum->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &pEnum, 0) == S_OK && pEnum) {
            IMoniker* pMoniker = nullptr;
            ULONG fetched = 0;
            while (pEnum->Next(1, &pMoniker, &fetched) == S_OK && pMoniker) {
                IPropertyBag* pPropBag = nullptr;
                if (SUCCEEDED(pMoniker->BindToStorage(0, 0, IID_IPropertyBag, reinterpret_cast<void**>(&pPropBag))) && pPropBag) {
                    VARIANT varName;
                    VariantInit(&varName);
                    if (SUCCEEDED(pPropBag->Read(L"FriendlyName", &varName, 0)) && varName.vt == VT_BSTR && varName.bstrVal) {
                        std::string clean = wide_to_utf8_clean(varName.bstrVal);
                        std::string key = lower_ascii(clean);
                        if (!clean.empty() && seen_lower.find(key) == seen_lower.end()) {
                            seen_lower.insert(key);
                            list.push_back(CameraId{
                                .driver = "uvc",
                                .id = "dshow:" + clean,
                                .name = clean
                            });
                        }
                    }
                    VariantClear(&varName);
                    pPropBag->Release();
                }
                pMoniker->Release();
            }
            pEnum->Release();
        }
        pDevEnum->Release();
    }

    // 3. Registered DirectShow Video Input Filters (64-bit, 32-bit WOW6432Node, and HKCU)
    enum_registry_dshow_filters(HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY, list, seen_lower);
    enum_registry_dshow_filters(HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY, list, seen_lower);
    enum_registry_dshow_filters(HKEY_CURRENT_USER, 0, list, seen_lower);

    // 4. Historical & PnP Video Capture DeviceClasses (detects cameras currently or previously connected to PC)
    enum_registry_pnp_video_classes(list, seen_lower);

    return list;
}

bool UvcCamera::enumerate_native_modes(IMFSourceReader* pReader, std::vector<VideoMode>& out_raw_modes) {
    out_raw_modes.clear();
    if (!pReader) return false;

    DWORD native_idx = 0;
    IMFMediaType* pNative = nullptr;
    while (SUCCEEDED(pReader->GetNativeMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), native_idx++, &pNative)) && pNative) {
        UINT32 nw = 0, nh = 0;
        if (SUCCEEDED(MFGetAttributeSize(pNative, MF_MT_FRAME_SIZE, &nw, &nh)) && nw > 0 && nh > 0) {
            UINT32 fr_num = 0, fr_den = 1;
            double fps = 0.0;
            if (SUCCEEDED(MFGetAttributeRatio(pNative, MF_MT_FRAME_RATE, &fr_num, &fr_den)) && fr_den > 0 && fr_num > 0) {
                fps = static_cast<double>(fr_num) / static_cast<double>(fr_den);
            }
            GUID n_sub = GUID_NULL;
            std::string fmt = "RAW";
            if (SUCCEEDED(pNative->GetGUID(MF_MT_SUBTYPE, &n_sub))) {
                fmt = subtype_to_string(n_sub);
            }
            out_raw_modes.push_back(VideoMode{
                static_cast<int>(nw),
                static_cast<int>(nh),
                fps,
                std::move(fmt)
            });
        }
        pNative->Release();
        pNative = nullptr;
    }

    return !out_raw_modes.empty();
}

bool UvcCamera::negotiate_media_type(
    IMFSourceReader* pReader,
    const std::vector<VideoMode>& fallback_order,
    int requested_w,
    int requested_h,
    bool& out_fallback_used) {

    out_fallback_used = false;
    if (!pReader) return false;

    const GUID kPreferredOutputs[] = {
        MFVideoFormat_YUY2,
        MFVideoFormat_RGB32,
        MFVideoFormat_RGB24,
        MFVideoFormat_NV12
    };

    for (size_t idx = 0; idx < fallback_order.size(); ++idx) {
        const auto& cand = fallback_order[idx];
        if (cand.width <= 0 || cand.height <= 0) continue;

        bool configured = false;

        // Pass 1: Configure explicit frame size + frame rate (then retry without explicit FPS if rejected)
        for (int pass = 0; pass < 2 && !configured; ++pass) {
            const bool apply_fps = (pass == 0 && cand.fps >= 1.0);
            if (pass == 0 && !apply_fps) continue;

            for (const GUID& out_sub : kPreferredOutputs) {
                IMFMediaType* pType = nullptr;
                if (FAILED(MFCreateMediaType(&pType)) || !pType) continue;

                pType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
                pType->SetGUID(MF_MT_SUBTYPE, out_sub);
                MFSetAttributeSize(pType, MF_MT_FRAME_SIZE, static_cast<UINT32>(cand.width), static_cast<UINT32>(cand.height));
                if (apply_fps) {
                    set_mf_frame_rate(pType, cand.fps);
                }

                HRESULT hr = pReader->SetCurrentMediaType(
                    static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
                    NULL,
                    pType
                );
                pType->Release();

                if (SUCCEEDED(hr)) {
                    configured = true;
                    break;
                }
            }
        }

        // Pass 2: If custom decoded output failed for this resolution, bind directly to matching native media type
        if (!configured) {
            DWORD n_idx = 0;
            IMFMediaType* pNative = nullptr;
            while (SUCCEEDED(pReader->GetNativeMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), n_idx++, &pNative)) && pNative) {
                UINT32 nw = 0, nh = 0;
                if (SUCCEEDED(MFGetAttributeSize(pNative, MF_MT_FRAME_SIZE, &nw, &nh)) &&
                    static_cast<int>(nw) == cand.width && static_cast<int>(nh) == cand.height) {
                    if (SUCCEEDED(pReader->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), NULL, pNative))) {
                        // Try asking MF Video Processor to deliver RGB32/YUY2 at the same frame size
                        for (const GUID& dec_sub : {MFVideoFormat_YUY2, MFVideoFormat_RGB32, MFVideoFormat_NV12}) {
                            IMFMediaType* pDec = nullptr;
                            if (SUCCEEDED(MFCreateMediaType(&pDec)) && pDec) {
                                pDec->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
                                pDec->SetGUID(MF_MT_SUBTYPE, dec_sub);
                                MFSetAttributeSize(pDec, MF_MT_FRAME_SIZE, nw, nh);
                                HRESULT hr_dec = pReader->SetCurrentMediaType(
                                    static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), NULL, pDec);
                                pDec->Release();
                                if (SUCCEEDED(hr_dec)) break;
                            }
                        }
                        configured = true;
                        pNative->Release();
                        break;
                    }
                }
                pNative->Release();
                pNative = nullptr;
            }
        }

        if (configured) {
            if (requested_w > 0 && requested_h > 0) {
                out_fallback_used = (cand.width != requested_w || cand.height != requested_h);
            } else {
                out_fallback_used = (idx > 0);
            }
            return true;
        }
    }

    return false;
}

bool UvcCamera::read_current_media_type(IMFSourceReader* pReader) {
    if (!pReader) return false;

    IMFMediaType* pCurType = nullptr;
    if (FAILED(pReader->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), &pCurType)) || !pCurType) {
        return false;
    }

    UINT32 width = 0;
    UINT32 height = 0;
    if (SUCCEEDED(MFGetAttributeSize(pCurType, MF_MT_FRAME_SIZE, &width, &height)) && width > 0 && height > 0) {
        source_width_ = static_cast<int>(width);
        source_height_ = static_cast<int>(height);
    }

    UINT32 fr_num = 0, fr_den = 1;
    double detected_fps = 0.0;
    if (SUCCEEDED(MFGetAttributeRatio(pCurType, MF_MT_FRAME_RATE, &fr_num, &fr_den)) && fr_den > 0 && fr_num > 0) {
        detected_fps = static_cast<double>(fr_num) / static_cast<double>(fr_den);
    }
    if (detected_fps < 0.5 && !caps_.supported_modes.empty()) {
        for (const auto& m : caps_.supported_modes) {
            if (m.width == source_width_ && m.height == source_height_ && m.fps >= 0.5) {
                detected_fps = m.fps;
                break;
            }
        }
    }
    source_fps_ = detected_fps;

    video_format_ = 0;
    source_pixel_format_ = "AUTO";
    GUID subtype = GUID_NULL;
    if (SUCCEEDED(pCurType->GetGUID(MF_MT_SUBTYPE, &subtype))) {
        source_pixel_format_ = subtype_to_string(subtype);
        if (IsEqualGUID(subtype, MFVideoFormat_RGB32) || IsEqualGUID(subtype, MFVideoFormat_ARGB32)) {
            video_format_ = 1;
        } else if (IsEqualGUID(subtype, MFVideoFormat_RGB24)) {
            video_format_ = 2;
        } else if (IsEqualGUID(subtype, MFVideoFormat_YUY2)) {
            video_format_ = 3;
        } else if (IsEqualGUID(subtype, MFVideoFormat_NV12)) {
            video_format_ = 4;
        }
    }

    default_stride_ = 0;
    UINT32 stride_u32 = 0;
    if (SUCCEEDED(pCurType->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride_u32))) {
        default_stride_ = static_cast<INT32>(stride_u32);
    }

    pCurType->Release();

    auto [cap_w, cap_h] = compute_uvc_capture_dims(source_width_, source_height_, crop_dslr_pillarbox_);
    capture_width_ = cap_w;
    capture_height_ = cap_h;

    return (source_width_ > 0 && source_height_ > 0);
}

void UvcCamera::update_caps_from_active_mode() {
    caps_.supported_modes = deduplicate_modes(raw_native_modes_);

    // Ensure the active negotiated mode is always represented in supported_modes
    if (source_width_ > 0 && source_height_ > 0) {
        bool found = false;
        for (const auto& m : caps_.supported_modes) {
            if (m.width == source_width_ && m.height == source_height_) {
                found = true;
                break;
            }
        }
        if (!found) {
            caps_.supported_modes.push_back(VideoMode{
                source_width_, source_height_, source_fps_, source_pixel_format_
            });
            caps_.supported_modes = deduplicate_modes(caps_.supported_modes);
        }
    }

    int max_w = source_width_;
    int max_h = source_height_;
    int64_t max_area = static_cast<int64_t>(max_w) * max_h;
    for (const auto& m : caps_.supported_modes) {
        int64_t a = static_cast<int64_t>(m.width) * m.height;
        if (a > max_area) {
            max_area = a;
            max_w = m.width;
            max_h = m.height;
        }
    }

    caps_.max_width = max_w > 0 ? max_w : 640;
    caps_.max_height = max_h > 0 ? max_h : 480;
    caps_.active_source_width = source_width_;
    caps_.active_source_height = source_height_;
    caps_.active_source_fps = source_fps_;
    caps_.active_pixel_format = source_pixel_format_;
    caps_.resolution_fallback_used = resolution_fallback_used_;
    caps_.capabilities.can_select_resolution = (caps_.supported_modes.size() > 1);
}

core::Result<CameraCaps> UvcCamera::open(const CameraId& id) {
    MFScope open_com_guard;
    stop();
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (is_open_.load()) {
        release_mf_resources();
        is_open_.store(false);
    }

    int requested_idx = -1;
    try {
        size_t pos = 0;
        int parsed = std::stoi(id.id, &pos);
        if (pos == id.id.size()) {
            requested_idx = parsed;
        }
    } catch (...) {
        requested_idx = -1;
    }
    device_name_ = id.name.empty() ? ("UVC Camera " + std::to_string(std::max(0, requested_idx))) : normalize_device_name(id.name);

    IMFAttributes* pAttributes = nullptr;
    HRESULT hr = MFCreateAttributes(&pAttributes, 1);
    if (FAILED(hr)) {
        return core::Result<CameraCaps>::err(core::Error(core::ErrorCode::HardwareError, "Failed to create MF attributes"));
    }

    hr = pAttributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    if (FAILED(hr)) {
        pAttributes->Release();
        return core::Result<CameraCaps>::err(core::Error(core::ErrorCode::HardwareError, "Failed to set MF attribute GUID"));
    }

    IMFActivate** ppDevices = nullptr;
    UINT32 count = 0;
    hr = MFEnumDeviceSources(pAttributes, &ppDevices, &count);
    pAttributes->Release();

    if (FAILED(hr) || count == 0) {
        return core::Result<CameraCaps>::err(core::Error(
            core::ErrorCode::NotFound,
            "Perangkat kamera '" + device_name_ + "' sedang tidak aktif atau belum terhubung ke port USB."
        ));
    }

    // Match by FriendlyName first (most reliable across re-plugging and mixed DirectShow/MF lists)
    int matched_idx = -1;
    std::string target_key = lower_ascii(device_name_);
    for (UINT32 i = 0; i < count; ++i) {
        WCHAR* name = nullptr;
        UINT32 len = 0;
        if (SUCCEEDED(ppDevices[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &len)) && name) {
            std::string clean = wide_to_utf8_clean(name);
            CoTaskMemFree(name);
            if (!target_key.empty() && lower_ascii(clean) == target_key) {
                matched_idx = static_cast<int>(i);
                device_name_ = clean;
                break;
            }
        }
    }

    if (matched_idx < 0 && requested_idx >= 0 && static_cast<UINT32>(requested_idx) < count) {
        matched_idx = requested_idx;
    }

    if (matched_idx < 0) {
        for (UINT32 i = 0; i < count; ++i) ppDevices[i]->Release();
        CoTaskMemFree(ppDevices);
        return core::Result<CameraCaps>::err(core::Error(
            core::ErrorCode::NotFound,
            "Kamera '" + device_name_ + "' terdaftar di sistem tetapi saat ini tidak aktif / belum dicolokkan."
        ));
    }

    device_index_ = matched_idx;
    IMFMediaSource* pSource = nullptr;
    hr = ppDevices[device_index_]->ActivateObject(IID_PPV_ARGS(&pSource));

    for (UINT32 i = 0; i < count; ++i) ppDevices[i]->Release();
    CoTaskMemFree(ppDevices);

    if (FAILED(hr) || !pSource) {
        return core::Result<CameraCaps>::err(core::Error(
            core::ErrorCode::HardwareError,
            "Gagal mengaktifkan '" + device_name_ + "' (Perangkat sedang dipakai aplikasi lain atau tidak merespons)."
        ));
    }

    mf_source_ = pSource;

    IMFAttributes* pReaderAttrs = nullptr;
    if (SUCCEEDED(MFCreateAttributes(&pReaderAttrs, 4))) {
        pReaderAttrs->SetUINT32(MF_LOW_LATENCY, TRUE);
        pReaderAttrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        pReaderAttrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    }

    IMFSourceReader* pReader = nullptr;
    hr = MFCreateSourceReaderFromMediaSource(pSource, pReaderAttrs, &pReader);
    if (pReaderAttrs) pReaderAttrs->Release();
    if (FAILED(hr) || !pReader) {
        release_mf_resources();
        return core::Result<CameraCaps>::err(core::Error(core::ErrorCode::HardwareError, "Failed to create MF Source Reader"));
    }
    mf_reader_ = pReader;

    // 1. Automatic HDMI/UVC resolution & frame-rate detection from device native media types
    raw_native_modes_.clear();
    source_width_ = 0;
    source_height_ = 0;
    source_fps_ = 0.0;
    source_pixel_format_.clear();
    capture_width_ = 0;
    capture_height_ = 0;
    resolution_fallback_used_ = false;

    enumerate_native_modes(pReader, raw_native_modes_);
    caps_.supported_modes = deduplicate_modes(raw_native_modes_);

    // 2. Automatic negotiation with graceful multi-resolution fallback (supports 480p-only devices cleanly)
    auto fallback_order = build_resolution_fallback_order(raw_native_modes_, 0, 0, 0.0);
    bool fallback_used = false;
    negotiate_media_type(pReader, fallback_order, 0, 0, fallback_used);
    resolution_fallback_used_ = fallback_used;

    // 3. Query actual negotiated HDMI/UVC resolution, FPS, pixel format, and stride
    if (!read_current_media_type(pReader)) {
        if (!fallback_order.empty()) {
            source_width_ = fallback_order.front().width;
            source_height_ = fallback_order.front().height;
            source_fps_ = fallback_order.front().fps;
            source_pixel_format_ = fallback_order.front().pixel_format;
        } else {
            source_width_ = 640;
            source_height_ = 480;
            source_fps_ = 30.0;
            source_pixel_format_ = "AUTO";
        }
        auto [cw, ch] = compute_uvc_capture_dims(source_width_, source_height_, crop_dslr_pillarbox_);
        capture_width_ = cw;
        capture_height_ = ch;
    }

    // 4. Probe hardware IAMCameraControl / IAMVideoProcAmp capabilities
    hw_exp_supported_ = false;
    hw_gain_supported_ = false;
    {
        IAMCameraControl* pCamControl = nullptr;
        if (SUCCEEDED(pSource->QueryInterface(IID_PPV_ARGS(&pCamControl))) && pCamControl) {
            long min_v = 0, max_v = 0, step_v = 0, def_v = 0, flags_v = 0;
            if (SUCCEEDED(pCamControl->GetRange(CameraControl_Exposure, &min_v, &max_v, &step_v, &def_v, &flags_v))) {
                hw_exp_supported_ = true;
            }
            pCamControl->Release();
        }
        IAMVideoProcAmp* pProcAmp = nullptr;
        if (SUCCEEDED(pSource->QueryInterface(IID_PPV_ARGS(&pProcAmp))) && pProcAmp) {
            long min_v = 0, max_v = 0, step_v = 0, def_v = 0, flags_v = 0;
            if (SUCCEEDED(pProcAmp->GetRange(VideoProcAmp_Gain, &min_v, &max_v, &step_v, &def_v, &flags_v))) {
                hw_gain_supported_ = true;
            }
            pProcAmp->Release();
        }
    }

    caps_.model = device_name_;
    caps_.serial = "UVC-" + std::to_string(device_index_);
    caps_.driver = "uvc";
    caps_.sdk_version = "MediaFoundation-2.0";
    caps_.min_exposure_us = 1000;
    caps_.max_exposure_us = 1000000;
    caps_.min_gain = 0.0;
    caps_.max_gain = 300.0;
    caps_.supported_bins = {1};
    caps_.supported_bit_depths = {8};
    caps_.has_cooler = false;
    caps_.is_color = true;
    caps_.bayer = core::BayerPattern::None;

    caps_.capabilities.can_control_exposure = true;
    caps_.capabilities.can_control_gain = true;
    caps_.capabilities.can_control_wb = true;
    caps_.capabilities.can_control_roi = false;
    caps_.capabilities.can_control_pixel_format = false;
    caps_.capabilities.has_hardware_exposure = hw_exp_supported_;
    caps_.capabilities.has_hardware_gain = hw_gain_supported_;
    caps_.capabilities.has_software_fallback = true;
    caps_.capabilities.can_auto_exposure = hw_exp_supported_;
    caps_.capabilities.can_auto_gain = hw_gain_supported_;
    caps_.capabilities.can_crop_dslr_aspect = true;

    update_caps_from_active_mode();

    {
        std::lock_guard<std::mutex> clk(cmd_mutex_);
        active_settings_.exposure_us = (source_fps_ >= 1.0)
            ? static_cast<int64_t>(std::lround(1000000.0 / source_fps_))
            : 33333;
        active_settings_.auto_exposure = false;
        active_settings_.gain = 0.0;
        active_settings_.auto_gain = false;
        active_settings_.wb_red = 50;
        active_settings_.wb_blue = 50;
        active_settings_.binning = 1;
        active_settings_.bit_depth = 8;
        active_settings_.roi = Roi{0, 0, source_width_, source_height_};
        active_settings_.target_width = source_width_;
        active_settings_.target_height = source_height_;
        active_settings_.target_fps = source_fps_;
    }

    is_open_.store(true);
    is_disconnected_.store(false);

    char log_buf[320];
    std::snprintf(log_buf, sizeof(log_buf),
        "UVC/HDMI connected '%s': detected %zu native modes | active Src=%dx%d @ %.1f fps (%s) | Cap=%dx%d%s",
        device_name_.c_str(),
        caps_.supported_modes.size(),
        source_width_, source_height_, source_fps_, source_pixel_format_.c_str(),
        capture_width_, capture_height_,
        resolution_fallback_used_ ? " [Auto-Fallback]" : "");
    SABIT_LOG_INFO(log_buf);

    return core::Result<CameraCaps>::ok(caps_);
}

void UvcCamera::close() {
    MFScope close_com_guard;
    stop();
    std::lock_guard<std::mutex> lock(state_mutex_);
    release_mf_resources();
    raw_native_modes_.clear();
    source_width_ = 0;
    source_height_ = 0;
    source_fps_ = 0.0;
    source_pixel_format_.clear();
    capture_width_ = 0;
    capture_height_ = 0;
    resolution_fallback_used_ = false;
    is_open_.store(false);
}

CameraCaps UvcCamera::caps() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return caps_;
}

CameraStatus UvcCamera::status() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    CameraStatus st{};
    st.is_connected = is_open_.load() && !is_disconnected_.load();
    st.is_streaming = is_streaming_.load();
    st.actual_fps = actual_fps_;
    st.frames_captured = frames_captured_;
    st.frames_dropped_hw = frames_dropped_hw_;
    st.source_width = source_width_;
    st.source_height = source_height_;
    st.source_fps = source_fps_;
    st.source_pixel_format = source_pixel_format_;
    st.capture_width = capture_width_;
    st.capture_height = capture_height_;
    return st;
}

core::Result<CameraSettings> UvcCamera::execute_apply_hardware(const CameraSettings& req, bool apply_mode) {
    MFScope apply_com_guard;
    if (!is_open_.load() || !mf_source_) {
        return core::Result<CameraSettings>::err(core::Error(core::ErrorCode::InvalidState, "Camera not open"));
    }

    IMFMediaSource* pSource = reinterpret_cast<IMFMediaSource*>(mf_source_);
    IMFSourceReader* pReader = reinterpret_cast<IMFSourceReader*>(mf_reader_);

    CameraSettings snap{};
    {
        std::lock_guard<std::mutex> clk(cmd_mutex_);
        if (req.wb_red.has_value()) {
            active_settings_.wb_red = std::clamp(*req.wb_red, 0, 100);
        }
        if (req.wb_blue.has_value()) {
            active_settings_.wb_blue = std::clamp(*req.wb_blue, 0, 100);
        }
        if (req.auto_exposure.has_value()) {
            active_settings_.auto_exposure = *req.auto_exposure;
        }
        if (req.exposure_us.has_value()) {
            active_settings_.exposure_us = std::clamp<int64_t>(*req.exposure_us, caps_.min_exposure_us, caps_.max_exposure_us);
        }
        if (req.auto_gain.has_value()) {
            active_settings_.auto_gain = *req.auto_gain;
        }
        if (req.gain.has_value()) {
            active_settings_.gain = std::clamp(*req.gain, caps_.min_gain, caps_.max_gain);
        }
        if (req.crop_dslr_pillarbox.has_value()) {
            crop_dslr_pillarbox_ = *req.crop_dslr_pillarbox;
            active_settings_.crop_dslr_pillarbox = crop_dslr_pillarbox_;
            auto [cw, ch] = compute_uvc_capture_dims(source_width_, source_height_, crop_dslr_pillarbox_);
            capture_width_ = cw;
            capture_height_ = ch;
        }
        snap = active_settings_;
    }

    // Live HDMI/UVC resolution & FPS mode switch with automatic fallback
    if (apply_mode && pReader && req.target_width.has_value() && req.target_height.has_value()) {
        const int req_w = std::max(0, *req.target_width);
        const int req_h = std::max(0, *req.target_height);
        const double req_fps = req.target_fps.value_or(0.0);

        const bool auto_mode = (req_w == 0 || req_h == 0);
        const bool differs = auto_mode ||
            (req_w != source_width_) ||
            (req_h != source_height_) ||
            (req_fps >= 1.0 && std::abs(req_fps - source_fps_) > 0.8);

        if (differs) {
            pReader->Flush(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM));
            auto order = build_resolution_fallback_order(raw_native_modes_, req_w, req_h, req_fps);
            bool fallback_used = false;
            negotiate_media_type(pReader, order, req_w, req_h, fallback_used);
            resolution_fallback_used_ = fallback_used;
            read_current_media_type(pReader);
            update_caps_from_active_mode();

            {
                std::lock_guard<std::mutex> clk(cmd_mutex_);
                active_settings_.target_width = source_width_;
                active_settings_.target_height = source_height_;
                active_settings_.target_fps = source_fps_;
                active_settings_.roi = Roi{0, 0, source_width_, source_height_};
                snap = active_settings_;
            }

            char mode_buf[256];
            std::snprintf(mode_buf, sizeof(mode_buf),
                "UVC/HDMI mode applied: requested %dx%d @ %.1f fps -> active Src=%dx%d @ %.1f fps (%s) | Cap=%dx%d%s",
                req_w, req_h, req_fps,
                source_width_, source_height_, source_fps_, source_pixel_format_.c_str(),
                capture_width_, capture_height_,
                resolution_fallback_used_ ? " [Fallback]" : "");
            SABIT_LOG_INFO(mode_buf);
        }
    }

    // Only apply hardware calls if hardware exposure is genuinely supported
    if (hw_exp_supported_) {
        IAMCameraControl* pCamControl = nullptr;
        if (SUCCEEDED(pSource->QueryInterface(IID_PPV_ARGS(&pCamControl))) && pCamControl) {
            bool auto_exp = snap.auto_exposure.value_or(true);
            if (auto_exp) {
                pCamControl->Set(CameraControl_Exposure, -5, CameraControl_Flags_Auto);
            } else {
                int64_t exp_us = snap.exposure_us.value_or(33333);
                double exp_sec = std::max(0.0001, static_cast<double>(exp_us) / 1e6);
                long exp_val = std::clamp<long>(static_cast<long>(std::lround(std::log2(exp_sec))), -13L, 0L);
                pCamControl->Set(CameraControl_Exposure, exp_val, CameraControl_Flags_Manual);
            }
            pCamControl->Release();
        }
    }

    // Only apply hardware calls if hardware gain is genuinely supported
    if (hw_gain_supported_) {
        IAMVideoProcAmp* pProcAmp = nullptr;
        if (SUCCEEDED(pSource->QueryInterface(IID_PPV_ARGS(&pProcAmp))) && pProcAmp) {
            bool auto_g = snap.auto_gain.value_or(false);
            if (auto_g) {
                pProcAmp->Set(VideoProcAmp_Gain, 0, VideoProcAmp_Flags_Auto);
            } else {
                long gain_val = static_cast<long>(snap.gain.value_or(0.0));
                pProcAmp->Set(VideoProcAmp_Gain, gain_val, VideoProcAmp_Flags_Manual);
            }
            pProcAmp->Release();
        }
    }

    return core::Result<CameraSettings>::ok(snap);
}

core::Result<CameraSettings> UvcCamera::apply(const CameraSettings& settings) {
    if (!is_open_.load()) {
        return core::Result<CameraSettings>::err(core::Error(core::ErrorCode::InvalidState, "UVC Camera is not connected"));
    }

    const bool mode_requested = settings.target_width.has_value() && settings.target_height.has_value();

    if (is_streaming_.load()) {
        std::lock_guard<std::mutex> lock(cmd_mutex_);
        if (settings.wb_red.has_value()) {
            active_settings_.wb_red = std::clamp(*settings.wb_red, 0, 100);
        }
        if (settings.wb_blue.has_value()) {
            active_settings_.wb_blue = std::clamp(*settings.wb_blue, 0, 100);
        }
        if (settings.auto_exposure.has_value()) {
            active_settings_.auto_exposure = *settings.auto_exposure;
        }
        if (settings.exposure_us.has_value()) {
            active_settings_.exposure_us = std::clamp<int64_t>(*settings.exposure_us, caps_.min_exposure_us, caps_.max_exposure_us);
        }
        if (settings.auto_gain.has_value()) {
            active_settings_.auto_gain = *settings.auto_gain;
        }
        if (settings.gain.has_value()) {
            active_settings_.gain = std::clamp(*settings.gain, caps_.min_gain, caps_.max_gain);
        }
        if (settings.crop_dslr_pillarbox.has_value()) {
            crop_dslr_pillarbox_ = *settings.crop_dslr_pillarbox;
            active_settings_.crop_dslr_pillarbox = crop_dslr_pillarbox_;
        }
        if (mode_requested) {
            active_settings_.target_width = settings.target_width;
            active_settings_.target_height = settings.target_height;
            active_settings_.target_fps = settings.target_fps;
        }

        // Preserve any pending resolution switch flag when coalescing rapid slider edits
        bool pending_mode = mode_requested;
        while (!cmd_queue_.empty()) {
            auto stale = std::move(cmd_queue_.front());
            cmd_queue_.pop();
            if (stale.has_mode_request) pending_mode = true;
            if (stale.promise) {
                stale.promise->set_value(core::Result<CameraSettings>::ok(active_settings_));
            }
        }
        cmd_queue_.push(Command{active_settings_, pending_mode, nullptr});
        return core::Result<CameraSettings>::ok(active_settings_);
    }

    std::lock_guard<std::mutex> lock(state_mutex_);
    return execute_apply_hardware(settings, mode_requested);
}

core::Result<void> UvcCamera::start(FrameCallback on_frame) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!is_open_) {
        return core::Result<void>::err(core::Error(core::ErrorCode::InvalidState, "Camera not open"));
    }
    if (is_streaming_.load()) {
        return core::Result<void>::ok();
    }
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }

    frame_callback_ = std::move(on_frame);
    is_streaming_.store(true);
    is_disconnected_.store(false);
    frames_captured_ = 0;
    frames_dropped_hw_ = 0;

    worker_thread_ = std::thread(&UvcCamera::worker_loop, this);
    return core::Result<void>::ok();
}

void UvcCamera::stop() {
    is_streaming_.store(false);
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (mf_reader_) {
            reinterpret_cast<IMFSourceReader*>(mf_reader_)->Flush(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM));
        }
        if (mf_source_) {
            // Shutdown media source to immediately unblock any stalled synchronous ReadSample()
            reinterpret_cast<IMFMediaSource*>(mf_source_)->Shutdown();
        }
    }
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
}

bool UvcCamera::try_reconnect() {
    const int delays_sec[] = {1, 2, 4, 8, 8};
    CameraSettings saved_settings{};
    {
        std::lock_guard<std::mutex> clk(cmd_mutex_);
        saved_settings = active_settings_;
    }
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (!is_streaming_.load()) return false;
        SABIT_LOG_INFO("Reconnecting UVC Camera in ", delays_sec[attempt], " s (attempt ", attempt + 1, "/5)...");
        const int slices = delays_sec[attempt] * 20;
        for (int s = 0; s < slices; ++s) {
            if (!is_streaming_.load()) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        if (!is_streaming_.load()) return false;

        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            release_mf_resources();
            is_open_.store(false);
        }

        CameraId id{.driver = "uvc", .id = std::to_string(device_index_), .name = device_name_};
        // Note: cannot call open() directly here because open() calls stop() which would join our own worker thread!
        // Re-activate MF resources inline safely.
        IMFAttributes* pAttributes = nullptr;
        if (FAILED(MFCreateAttributes(&pAttributes, 1)) || !pAttributes) continue;
        pAttributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
        IMFActivate** ppDevices = nullptr;
        UINT32 count = 0;
        HRESULT hr = MFEnumDeviceSources(pAttributes, &ppDevices, &count);
        pAttributes->Release();
        if (FAILED(hr) || count == 0) continue;

        int matched = -1;
        std::string key = lower_ascii(device_name_);
        for (UINT32 i = 0; i < count; ++i) {
            WCHAR* wname = nullptr;
            UINT32 len = 0;
            if (SUCCEEDED(ppDevices[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &wname, &len)) && wname) {
                std::string clean = wide_to_utf8_clean(wname);
                CoTaskMemFree(wname);
                if (!key.empty() && lower_ascii(clean) == key) {
                    matched = static_cast<int>(i);
                    break;
                }
            }
        }
        if (matched < 0 && device_index_ >= 0 && static_cast<UINT32>(device_index_) < count) {
            matched = device_index_;
        }

        IMFMediaSource* pSource = nullptr;
        if (matched >= 0) {
            hr = ppDevices[matched]->ActivateObject(IID_PPV_ARGS(&pSource));
        }
        for (UINT32 i = 0; i < count; ++i) ppDevices[i]->Release();
        CoTaskMemFree(ppDevices);
        if (matched < 0 || FAILED(hr) || !pSource) continue;

        IMFAttributes* pReaderAttrs = nullptr;
        if (SUCCEEDED(MFCreateAttributes(&pReaderAttrs, 4)) && pReaderAttrs) {
            pReaderAttrs->SetUINT32(MF_LOW_LATENCY, TRUE);
            pReaderAttrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
            pReaderAttrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
        }
        IMFSourceReader* pReader = nullptr;
        hr = MFCreateSourceReaderFromMediaSource(pSource, pReaderAttrs, &pReader);
        if (pReaderAttrs) pReaderAttrs->Release();
        if (FAILED(hr) || !pReader) {
            pSource->Shutdown();
            pSource->Release();
            continue;
        }

        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            device_index_ = matched;
            mf_source_ = pSource;
            mf_reader_ = pReader;
            is_open_.store(true);
            enumerate_native_modes(pReader, raw_native_modes_);
            int pref_w = saved_settings.target_width.value_or(0);
            int pref_h = saved_settings.target_height.value_or(0);
            double pref_fps = saved_settings.target_fps.value_or(0.0);
            auto order = build_resolution_fallback_order(raw_native_modes_, pref_w, pref_h, pref_fps);
            bool fb = false;
            negotiate_media_type(pReader, order, pref_w, pref_h, fb);
            resolution_fallback_used_ = fb;
            read_current_media_type(pReader);
            update_caps_from_active_mode();
            execute_apply_hardware(saved_settings, false);
        }

        SABIT_LOG_INFO("UVC Camera reconnected successfully! Src=", source_width_, "x", source_height_, " @ ", source_fps_, " fps");
        is_disconnected_.store(false);
        return true;
    }
    return false;
}

void UvcCamera::worker_loop() {
    MFScope worker_mf_guard;
    IMFSourceReader* pReader = nullptr;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        pReader = reinterpret_cast<IMFSourceReader*>(mf_reader_);
    }
    if (!pReader) return;

    auto last_fps_time = std::chrono::steady_clock::now();
    uint64_t frames_in_second = 0;
    uint64_t seq = 0;

    while (is_streaming_.load()) {
        // 1. Process queued commands (exposure, gain, WB, crop, and live resolution switches)
        {
            std::unique_lock<std::mutex> lock(cmd_mutex_);
            while (!cmd_queue_.empty()) {
                Command cmd = std::move(cmd_queue_.front());
                cmd_queue_.pop();
                lock.unlock();

                CameraSettings fallback_settings{};
                {
                    std::lock_guard<std::mutex> clk(cmd_mutex_);
                    fallback_settings = active_settings_;
                }
                core::Result<CameraSettings> res = core::Result<CameraSettings>::ok(fallback_settings);
                {
                    std::lock_guard<std::mutex> state_lock(state_mutex_);
                    res = execute_apply_hardware(cmd.settings, cmd.has_mode_request);
                }
                if (cmd.promise) {
                    cmd.promise->set_value(res);
                }

                lock.lock();
            }
        }

        // 2. Read frame sample
        DWORD streamIndex = 0;
        DWORD flags = 0;
        LONGLONG llTimestamp = 0;
        IMFSample* pSample = nullptr;

        HRESULT hr = pReader->ReadSample(
            static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
            0,
            &streamIndex,
            &flags,
            &llTimestamp,
            &pSample
        );

        // Handle dynamic HDMI source resolution/format changes cleanly without stalling or corrupting memory
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
            std::lock_guard<std::mutex> state_lock(state_mutex_);
            if (read_current_media_type(pReader)) {
                update_caps_from_active_mode();
                char chg_buf[256];
                std::snprintf(chg_buf, sizeof(chg_buf),
                    "HDMI/UVC stream changed dynamically: Src=%dx%d @ %.1f fps (%s) | Cap=%dx%d",
                    source_width_, source_height_, source_fps_, source_pixel_format_.c_str(),
                    capture_width_, capture_height_);
                SABIT_LOG_INFO(chg_buf);
            }
            if (pSample) {
                pSample->Release();
                pSample = nullptr;
            }
            continue;
        }

        if (flags & MF_SOURCE_READERF_STREAMTICK) {
            if (pSample) pSample->Release();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }

        if (FAILED(hr)) {
            SABIT_LOG_ERROR("UVC ReadSample failed with hr=", std::hex, hr, std::dec);
            is_disconnected_.store(true);
            if (on_disconnected_) {
                on_disconnected_();
            }
            if (auto_reconnect_) {
                if (!try_reconnect()) {
                    is_streaming_.store(false);
                    break;
                }
                pReader = reinterpret_cast<IMFSourceReader*>(mf_reader_);
                continue;
            } else {
                is_streaming_.store(false);
                break;
            }
        }

        if (pSample) {
            // Snapshot current negotiated stream parameters (always reflects live switches & HDMI signal changes)
            int width = 0;
            int height = 0;
            double cur_source_fps = 0.0;
            int cur_video_format = 0;
            int cur_default_stride = 0;
            bool cur_crop_32 = false;
            CameraSettings cur_settings{};
            {
                std::lock_guard<std::mutex> state_lock(state_mutex_);
                width = source_width_;
                height = source_height_;
                cur_source_fps = source_fps_;
                cur_video_format = video_format_;
                cur_default_stride = default_stride_;
                cur_crop_32 = crop_dslr_pillarbox_;
                cur_settings = active_settings_;
            }

            if (width <= 0 || height <= 0) {
                pSample->Release();
                continue;
            }
            const size_t pixel_count = static_cast<size_t>(width) * static_cast<size_t>(height);

            IMFMediaBuffer* pBuffer = nullptr;
            if (SUCCEEDED(pSample->ConvertToContiguousBuffer(&pBuffer)) && pBuffer) {
                BYTE* pData = nullptr;
                DWORD maxLen = 0, currentLen = 0;
                if (SUCCEEDED(pBuffer->Lock(&pData, &maxLen, &currentLen)) && pData && currentLen > 0) {
                    core::Frame frame = core::Frame::create_allocated(width, height, 3, 16);
                    frame.seq = ++seq;
                    frame.bayer = core::BayerPattern::None;
                    frame.source_width = width;
                    frame.source_height = height;
                    frame.source_fps = cur_source_fps;
                    uint16_t* dst = frame.pixels.get();

                    // Compute software WB + fallback exposure/gain multipliers
                    float wb_r_mult = 1.0f + (cur_settings.wb_red.value_or(50) - 50) * 0.016f;
                    float wb_b_mult = 1.0f + (cur_settings.wb_blue.value_or(50) - 50) * 0.016f;
                    float exp_gain_mult = 1.0f;

                    if (!cur_settings.auto_gain.value_or(false)) {
                        double g_db = cur_settings.gain.value_or(0.0);
                        if (g_db > 0.1) {
                            float div = hw_gain_supported_ ? 300.0f : 200.0f;
                            exp_gain_mult *= std::pow(10.0f, static_cast<float>(g_db) / div);
                        }
                    }
                    if (!cur_settings.auto_exposure.value_or(false)) {
                        int64_t exp_us = cur_settings.exposure_us.value_or(33333);
                        float ratio = static_cast<float>(exp_us) / 33333.0f;
                        if (!hw_exp_supported_) {
                            exp_gain_mult *= std::clamp(std::sqrt(ratio), 0.12f, 6.0f);
                        } else {
                            exp_gain_mult *= std::clamp(std::pow(ratio, 0.35f), 0.25f, 4.0f);
                        }
                    }

                    const float scale_r = exp_gain_mult * wb_r_mult;
                    const float scale_g = exp_gain_mult;
                    const float scale_b = exp_gain_mult * wb_b_mult;
                    const bool has_color_scale = (std::abs(scale_r - 1.0f) > 0.01f ||
                                                  std::abs(scale_g - 1.0f) > 0.01f ||
                                                  std::abs(scale_b - 1.0f) > 0.01f);

                    auto write_rgb_pixel = [&](size_t px_idx, int r8, int g8, int b8) {
                        if (has_color_scale) {
                            r8 = std::clamp(static_cast<int>(r8 * scale_r + 0.5f), 0, 255);
                            g8 = std::clamp(static_cast<int>(g8 * scale_g + 0.5f), 0, 255);
                            b8 = std::clamp(static_cast<int>(b8 * scale_b + 0.5f), 0, 255);
                        }
                        dst[px_idx * 3 + 0] = static_cast<uint16_t>((r8 << 8) | r8);
                        dst[px_idx * 3 + 1] = static_cast<uint16_t>((g8 << 8) | g8);
                        dst[px_idx * 3 + 2] = static_cast<uint16_t>((b8 << 8) | b8);
                    };

                    const bool flip_v = (cur_default_stride < 0);
                    const int abs_stride = (cur_default_stride != 0) ? std::abs(cur_default_stride) : 0;

                    if ((cur_video_format == 1 || (cur_video_format == 0 && currentLen >= pixel_count * 4)) &&
                        currentLen >= pixel_count * 4) {
                        // RGB32 (BGRA in memory)
                        int row_stride = (abs_stride >= width * 4) ? abs_stride : (width * 4);
                        if (static_cast<size_t>(row_stride) * height > currentLen) row_stride = width * 4;
                        for (int y = 0; y < height; ++y) {
                            int src_y = flip_v ? (height - 1 - y) : y;
                            const BYTE* row = pData + static_cast<size_t>(src_y) * row_stride;
                            size_t dst_row = static_cast<size_t>(y) * width;
                            for (int x = 0; x < width; ++x) {
                                int b = row[x * 4 + 0];
                                int g = row[x * 4 + 1];
                                int r = row[x * 4 + 2];
                                write_rgb_pixel(dst_row + x, r, g, b);
                            }
                        }
                    } else if ((cur_video_format == 2 || (cur_video_format == 0 && currentLen >= pixel_count * 3)) &&
                               currentLen >= pixel_count * 3) {
                        // RGB24 (BGR in memory)
                        int row_stride = (abs_stride >= width * 3) ? abs_stride : (width * 3);
                        if (static_cast<size_t>(row_stride) * height > currentLen) row_stride = width * 3;
                        for (int y = 0; y < height; ++y) {
                            int src_y = flip_v ? (height - 1 - y) : y;
                            const BYTE* row = pData + static_cast<size_t>(src_y) * row_stride;
                            size_t dst_row = static_cast<size_t>(y) * width;
                            for (int x = 0; x < width; ++x) {
                                int b = row[x * 3 + 0];
                                int g = row[x * 3 + 1];
                                int r = row[x * 3 + 2];
                                write_rgb_pixel(dst_row + x, r, g, b);
                            }
                        }
                    } else if ((cur_video_format == 3 || (cur_video_format == 0 && currentLen >= pixel_count * 2)) &&
                               currentLen >= pixel_count * 2) {
                        // YUY2 (Y0 U0 Y1 V0), stride-aware
                        int row_stride = (abs_stride >= width * 2) ? abs_stride : (width * 2);
                        if (static_cast<size_t>(row_stride) * height > currentLen) row_stride = width * 2;
                        for (int y = 0; y < height; ++y) {
                            const BYTE* row = pData + static_cast<size_t>(y) * row_stride;
                            size_t dst_row = static_cast<size_t>(y) * width;
                            for (int x = 0; x + 1 < width; x += 2) {
                                int y0 = row[x * 2 + 0];
                                int u  = row[x * 2 + 1] - 128;
                                int y1 = row[x * 2 + 2];
                                int v  = row[x * 2 + 3] - 128;
                                auto yuv_to_rgb = [&](int y_val, size_t px_idx) {
                                    int r = std::clamp(y_val + ((359 * v) >> 8), 0, 255);
                                    int g = std::clamp(y_val - ((88 * u + 183 * v) >> 8), 0, 255);
                                    int b = std::clamp(y_val + ((454 * u) >> 8), 0, 255);
                                    write_rgb_pixel(px_idx, r, g, b);
                                };
                                yuv_to_rgb(y0, dst_row + x);
                                yuv_to_rgb(y1, dst_row + x + 1);
                            }
                        }
                    } else if ((cur_video_format == 4 || cur_video_format == 0) &&
                               currentLen >= (pixel_count * 3) / 2) {
                        // NV12 (Y plane followed by interleaved UV plane)
                        int row_stride = (abs_stride >= width) ? abs_stride : width;
                        if (static_cast<size_t>(row_stride) * (height + height / 2) > currentLen) row_stride = width;
                        const BYTE* y_plane = pData;
                        const BYTE* uv_plane = pData + static_cast<size_t>(row_stride) * height;
                        for (int y = 0; y < height; ++y) {
                            const BYTE* y_row = y_plane + static_cast<size_t>(y) * row_stride;
                            const BYTE* uv_row = uv_plane + static_cast<size_t>(y / 2) * row_stride;
                            size_t dst_row = static_cast<size_t>(y) * width;
                            for (int x = 0; x < width; ++x) {
                                int y_val = y_row[x];
                                int u = uv_row[(x & ~1) + 0] - 128;
                                int v = uv_row[(x & ~1) + 1] - 128;
                                int r = std::clamp(y_val + ((359 * v) >> 8), 0, 255);
                                int g = std::clamp(y_val - ((88 * u + 183 * v) >> 8), 0, 255);
                                int b = std::clamp(y_val + ((454 * u) >> 8), 0, 255);
                                write_rgb_pixel(dst_row + x, r, g, b);
                            }
                        }
                    }

                    pBuffer->Unlock();

                    frame.exposure_us = cur_settings.exposure_us.value_or(33333);
                    frame.gain = cur_settings.gain.value_or(0.0);
                    frame.binning = 1;
                    frame.timestamp_utc = core::Clock::now_utc();
                    frame.clock_sync = core::Clock::get_sync();

                    // Auto-Crop ROI / Aspect Ratio: Crop black pillarbox bars from 16:9 HDMI output for 3:2 DSLR sensors
                    // Preserves actual HDMI source_width/source_height/source_fps separately from cropped capture width/height.
                    if (cur_crop_32 && width > 100 && height > 100) {
                        auto [crop_w, crop_h] = compute_uvc_capture_dims(width, height, true);
                        if (crop_w < width) {
                            int crop_x = (width - crop_w) / 2;
                            crop_x -= (crop_x % 2);

                            core::Frame cropped = core::Frame::create_allocated(crop_w, crop_h, 3, 16);
                            cropped.seq = frame.seq;
                            cropped.bayer = frame.bayer;
                            cropped.exposure_us = frame.exposure_us;
                            cropped.gain = frame.gain;
                            cropped.binning = frame.binning;
                            cropped.timestamp_utc = frame.timestamp_utc;
                            cropped.clock_sync = frame.clock_sync;
                            cropped.source_width = frame.source_width;
                            cropped.source_height = frame.source_height;
                            cropped.source_fps = frame.source_fps;

                            const uint16_t* src_ptr = frame.pixels.get();
                            uint16_t* dst_ptr = cropped.pixels.get();

                            for (int y = 0; y < crop_h; ++y) {
                                const uint16_t* s_row = src_ptr + (static_cast<size_t>(y) * width + crop_x) * 3;
                                uint16_t* d_row = dst_ptr + static_cast<size_t>(y) * crop_w * 3;
                                std::memcpy(d_row, s_row, static_cast<size_t>(crop_w) * 3 * sizeof(uint16_t));
                            }
                            frame = std::move(cropped);
                        }
                    }

                    {
                        std::lock_guard<std::mutex> state_lock(state_mutex_);
                        ++frames_captured_;
                        capture_width_ = frame.width;
                        capture_height_ = frame.height;
                    }
                    ++frames_in_second;

                    auto now = std::chrono::steady_clock::now();
                    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_fps_time).count();
                    if (elapsed >= 1000) {
                        double measured = (static_cast<double>(frames_in_second) * 1000.0) / elapsed;
                        {
                            std::lock_guard<std::mutex> state_lock(state_mutex_);
                            actual_fps_ = measured;
                        }
                        frames_in_second = 0;
                        last_fps_time = now;
                    }

                    if (frame_callback_) {
                        frame_callback_(frame);
                    }
                }
                pBuffer->Release();
            }
            pSample->Release();
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
}

} // namespace sabit::camera
