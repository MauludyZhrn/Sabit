# Laporan Audit & Analisis Menyeluruh — Sabit v1.2.9

- **Tanggal Audit:** 27 Desember 2026
- **Versi Target:** Sabit `v1.2.9` (C++20 / Qt 6.8.0 / CMake 3.22+ / MinGW-w64 x64 / Windows 10–11 / Inno Setup 7)
- **Repositori:** `d:\Projects\sabit` (`MauludyZhrn/Sabit`)
- **Cakupan Skill:** `desktop-app-audit`, `universal-app-audit`, `performance-audit`, `visual-hierarchy-and-type`, `visual-qa-delivery-gate`
- **Status Audit:** **Read-Only** (tidak ada perubahan kode sumber selama audit; dampak runtime yang belum diukur dengan profiler ditandai eksplisit sebagai *Unmeasured Runtime Hypothesis*).

---

## Ringkasan Eksekutif

| Domain Audit | Critical | High | Medium | Low | Fokus Utama |
|---|---:|---:|---:|---:|---|
| Desktop Lifecycle, Concurrency & Security | 2 | 7 | 6 | 4 | Detached threads UAF saat exit/timeout ASCOM, UTF-8 vs `CP_ACP` MinGW, DLL preloading, updater tanpa SHA-256, UVC COM thread mismatch, data race driver |
| Performance & Resource Efficiency | 0 | 4 (P0) | 5 (P1) | 3 (P2) | Idle 30 Hz repaint & polling, `stretcher_mutex_` lock contention, kaskade alokasi buffer, `record_ring_buffer_` tanpa batas MB, PNG tanpa kompresi (`BTYPE=00`) |
| Visual Hierarchy, Typography & Visual QA | 0 | 7 | 7 | 2 | `tokens.json` tidak terbaca (`"tokens"` vs `"colors"`), `* { font-size: 12px }` meratakan hierarki, overflow toolbar/status bar di `1120px`, tulis SVG ke folder read-only, fokus keyboard tak terlihat, i18n belum lengkap, ~20 kontrol Settings belum terhubung |

---

## Bagian 1: Desktop Lifecycle, Concurrency, Security & Packaging
*(Referensi: `desktop-app-audit` & `universal-app-audit`)*

### 1.1 Critical Findings

#### `CRIT-001` — Use-After-Free pada `AppController` via Detached Async Threads di `MainWindow` saat Exit
- **Status:** Confirmed | **Confidence:** High
- **Lokasi:** `src/ui/main_window.cpp:277-285` (`~MainWindow`), `1894-1914` (`disconnect_camera_async`), `1916-1935` (`connect_camera_async`), `1971-2020` (`connect_mount_async`), `2022-2047` (`disconnect_mount_async`), `2309-2340` (`on_check_updates_clicked`); `src/main.cpp:113-124`.
- **Bukti:** `MainWindow` tidak meng-override `closeEvent()`. Helper async meluncurkan `std::thread(...).detach()` yang memanggil `controller_`. Saat jendela ditutup, `app.exec()` keluar di `main.cpp:124` dan `sabit::app::AppController controller;` di stack langsung dihancurkan, padahal thread detached (mis. timeout ASCOM 15s atau WinHTTP update 16s) masih mengakses `controller_`.
- **Dampak:** Crash / heap corruption saat menutup aplikasi ketika koneksi kamera/mount atau cek update sedang berjalan.
- **Verifikasi:** Hubungkan kamera/mount ASCOM yang lambat, tutup `MainWindow` dalam 2 detik; amati teardown `~AppController()`.
- **Solusi Minimal:** Ganti `.detach()` dengan tracked thread (`std::jthread` / pool worker) yang di-join/cancel saat `closeEvent`/`~MainWindow`, atau simpan `AppController` dalam `std::shared_ptr`.

#### `CRIT-002` — Use-After-Free pada `AscomCamera` & `AscomMount` saat Timeout 15 Detik
- **Status:** Confirmed | **Confidence:** High
- **Lokasi:** `src/camera/ascom/ascom_camera.cpp:544-591`; `src/mount/ascom_mount.cpp:354-389`.
- **Bukti:** Jika `CoCreateInstance` atau `Connected = True` memblokir >= 15 detik, keduanya memanggil `worker_thread_.detach()` dan mengembalikan `Timeout`. `AppController` kemudian melepas `std::shared_ptr` sehingga objek langsung dihancurkan. Ketika panggilan COM yang macet itu akhirnya selesai, `worker_thread_` mengakses member `this` (`worker_running_`, `state_mutex_`, `caps_`, `prog_id_`, `connected_`) yang sudah dibebaskan.
- **Dampak:** Crash tertunda / korupsi memori setelah driver ASCOM mengalami hang > 15 detik.
- **Solusi Minimal:** Pindahkan state worker ke `std::shared_ptr<SharedState>` yang di-capture by-value oleh `worker_thread_`.

---

### 1.2 High Findings

#### `HIGH-001` — Ketidakcocokan UTF-8 vs Windows `CP_ACP` Merusak Path Non-ASCII
- **Status:** Confirmed | **Confidence:** High
- **Lokasi:** `src/imaging/io/fits_writer.cpp:95,105-106,221`; `src/imaging/io/image_writer.cpp:47,57-58,174,232,290,315,369,811,954`; `src/imaging/io/avi_writer.cpp:40,48`; `src/imaging/io/mp4_writer.cpp:58,84,152`; `src/app/session.cpp:106,159,328,378,551,589`; `src/detect/detection_log.cpp:106,114`; `src/detect/sha256.h:74`; `src/detect/onnx_detector.cpp:187,322`; `src/core/logger.cpp:36,53`; `src/camera/zwo/zwo_camera.cpp:22,38`; `src/camera/qhy/qhy_camera.cpp:27,46`.
- **Bukti:** MinGW-w64 (`libstdc++`) menafsirkan `std::filesystem::path(std::string)` dan `std::ofstream(const std::string&)` memakai `CP_ACP`, sementara `QString::toStdString()` menghasilkan UTF-8. `LoadLibraryA`/`GetModuleFileNameA` juga memakai ANSI.
- **Dampak:** Direktori profil Windows atau nama sesi berkarakter non-ASCII (aksen/Arab/em-dash) menyebabkan kegagalan simpan berkas atau mojibake.
- **Solusi Minimal:** Buat helper `core::utf8_to_path(std::string_view)` memakai `MultiByteToWideChar(CP_UTF8, ...)` -> `std::filesystem::path(std::wstring)`, gunakan `GetModuleFileNameW`/`LoadLibraryExW`, dan tambahkan manifest Windows `activeCodePage=UTF-8`.

#### `HIGH-002` — Risiko DLL Search-Path Preloading pada `ZwoCamera`, `QhyCamera`, & `OnnxDetector`
- **Status:** Confirmed | **Confidence:** High
- **Lokasi:** `src/main.cpp:19-21`, `src/camera/zwo/zwo_camera.cpp:25-44`, `src/camera/qhy/qhy_camera.cpp:30-55`, `src/detect/onnx_detector.cpp:184-199,321-326`.
- **Bukti:** Meski `main.cpp` memanggil `SetDllDirectoryW(L"")`, driver ZWO/QHY dan `OnnxDetector::resolve_path()` mengecek path relatif CWD (`"ASICamera2.dll"`, `"qhyccd.dll"`, `".onyx_ref/..."`) **sebelum** `exe_dir`. `QhyCamera` juga memakai `LOAD_WITH_ALTERED_SEARCH_PATH`.
- **Solusi Minimal:** Resolusi DLL selalu dari `GetModuleFileNameW(nullptr)` (`exe_dir`) terlebih dahulu, hapus probe CWD/`.onyx_ref` di rilis, dan gunakan `LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)`.

#### `HIGH-003` — Auto-Updater Menjalankan `.exe` Tanpa Verifikasi SHA-256 / Authenticode
- **Status:** Confirmed | **Confidence:** High
- **Lokasi:** `src/ui/dialogs/update_dialog.cpp:143,855-895`; `src/ui/main_window.cpp:2513`.
- **Bukti:** Hanya memvalidasi `size > 100 KB` dan magic `"MZ"` sebelum `QProcess::startDetached()`. `WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS` juga mengizinkan downgrade HTTPS -> HTTP.
- **Solusi Minimal:** Wajibkan skema `https://`, sertakan `sha256` pada `version.json`/manifest, dan verifikasi hash via `detect::Sha256::file_sha256()` sebelum eksekusi.

#### `HIGH-004` — `UvcCamera` Memanggil `CoUninitialize()` di Thread Berbeda dari `CoInitializeEx()`
- **Status:** Confirmed | **Confidence:** High
- **Lokasi:** `src/camera/uvc/uvc_camera.cpp:192-208`; `src/ui/main_window.cpp:1906,1927`.
- **Bukti:** Konstruktor dipanggil di thread `connect_camera_async`, sedangkan destruktor berjalan di thread `disconnect_camera_async` atau GUI STA (`~AppController()`).
- **Solusi Minimal:** Pindahkan seluruh siklus hidup COM/Media Foundation ke `worker_loop()` atau RAII scope per panggilan.

#### `HIGH-005` — Kebocoran Counter `g_connected_ascom_mounts` saat Mount Putus Mendadak
- **Status:** Confirmed | **Confidence:** High
- **Lokasi:** `src/mount/ascom_mount.cpp:246,381-383,581-587`.
- **Bukti:** `poll_once()` mengosongkan `connected_` saat `Connected` bernilai `false`, sehingga `disconnect()` gagal mengurangi `g_connected_ascom_mounts` dan mengunci tombol `Setup` permanen sampai restart.
- **Solusi Minimal:** Gunakan `std::atomic<bool> counted_in_global_` terpisah dari `connected_`.

#### `HIGH-006` — Data Race `is_open_` dan `active_settings_` pada 4 Driver Kamera Hardware
- **Status:** Confirmed | **Confidence:** High
- **Lokasi:** `src/camera/zwo/zwo_camera.cpp:259,544-545`; `src/camera/qhy/qhy_camera.cpp:327,657-660`; `src/camera/ascom/ascom_camera.cpp:620,1051,1383-1385`; `src/camera/uvc/uvc_camera.cpp:1197,1284,1353`.
- **Bukti:** `is_open_` non-atomic dibaca di `apply()` tanpa `state_mutex_`, dan `active_settings_` diubah di bawah `cmd_mutex_` sementara loop worker membacanya tanpa kunci.
- **Solusi Minimal:** Jadikan `is_open_` `std::atomic<bool>` dan snapshot `active_settings_` di bawah `cmd_mutex_`.

#### `HIGH-007` (`PKG-001`) — `tools/deploy_portable.ps1` Tidak Sinkron dengan Paket Rilis v1.2.9
- **Status:** Confirmed | **Confidence:** High
- **Lokasi:** `tools/deploy_portable.ps1:9-105` vs `installer/Sabit.iss:62-64`.
- **Bukti:** Output ke `dist\Sabit` (bukan `dist\package\Sabit`), melewatkan `qhyccd.dll`, `ftd2xx.dll`, model `yolov8s`/`yolov8n`, `model_profiles.json`, `User_Manual.pdf`, serta mengambil `onnxruntime.dll` dari `C:\Windows\System32`.
- **Solusi Minimal:** Perbarui `deploy_portable.ps1` agar membangun `dist\package\Sabit` secara reprodusibel dari repo/vendor/Qt tanpa menyalin `Captures/` maupun `settings.json` milik mesin developer.

---

### 1.3 Medium & Low Findings

- **`MED-001` (`main_window.cpp:104-106`, `zwo/qhy/uvc_camera.cpp`):** `MainWindow` langsung memanggil `disconnect_camera_async()` saat toast diskoneksi muncul, membatalkan mekanisme `try_reconnect()` hardware; sebaliknya `AscomCamera` tidak pernah memanggil `on_disconnected_()`.
- **`MED-002` (`report_issue_dialog.cpp:250-254,535-555`):** `ReportIssueDialog` menyertakan koordinat GPS & potongan log tanpa opsi redaksi/persetujuan dan langsung menimpa clipboard sistem saat klik Send.
- **`MED-003` (`session.cpp:551,589-591`, `export_dialog.cpp:171-190`):** `export_diagnostic_zip()` membuat direktori tidak terkompresi (bukan `.zip`), gagal jika belum pernah memulai sesi, dan membaca `settings.json` dari CWD bukan `AppConfigLocation`.
- **`MED-004` (`settings_dialog.cpp:47-597`, `main_window.cpp:2710-2770`):** ~20 kontrol di `SettingsDialog` tidak dibaca atau diterapkan saat `Apply` (lihat juga Bagian 3).
- **`MED-005` (`main_window.h/cpp`):** Tidak ada dialog konfirmasi pada `closeEvent()` jika user menutup aplikasi saat perekaman aktif (`F6`).
- **`MED-006` (`qhy_camera.cpp:477-495`, `zwo_camera.cpp:176-230`):** `QhyCamera::try_reconnect()` memanggil `p_ScanQHYCCD()` tanpa `g_qhy_sdk_mutex` dan tidak menutup `cam_handle_` jika `InitQHYCCD` gagal; `ZwoCamera::open()` belum membaca batas min/max `ASI_EXPOSURE` dan `ASI_GAIN` via `ASIGetControlCaps`.
- **`PKG-002` (`dist/package/Sabit/settings.json:5`, `installer/Sabit.iss:12-14,62-64`):** `dist/package/Sabit/settings.json` berisi path lokal mesin developer (`D:/Projects/sabit/...`) dan `ASCOM.ASIMount.Telescope`; `Sabit.iss` mendefinisikan makro `.sabit` tanpa `[Registry]`, tanpa `CloseApplications=yes`/`AppMutex`, dan tanpa Authenticode signing. *(Audit PE import memastikan seluruh DLL non-sistem Qt6/MinGW/SDK/ONNX lengkap tersedia di `dist/package/Sabit`).*
- **`LOW-001` (`src/main.cpp:41`, `version.json:2-4`):** Masih bertulis `"1.2.6"` alih-alih `"1.2.9"` (`SABIT_CURRENT_VERSION`).
- **`LOW-002` (`uvc_camera.cpp:436-439`):** `enum_registry_pnp_video_classes()` menampilkan kamera USB historis yang sudah dicabut.
- **`LOW-003` (`main_window.cpp:2806`):** `static int eph_counter` di fungsi `on_timer_tick()` sebaiknya menjadi member class.
- **`LOW-004` (`CMakeLists.txt:73-90`):** `Sabit.exe` belum menyertakan resource `.rc` (`VS_VERSION_INFO`) dan manifest aplikasi Windows.

---

## Bagian 2: Performance & Resource Audit
*(Referensi: `performance-audit` — Baseline: 720p Mono `1.84 MB`, 1080p RGB `12.44 MB`, 12 MP RGB `72.00 MB` @ 16-bit)*

### 2.1 Prioritas P0 (Dampak Tinggi pada CPU, RAM, Disk & Baterai)

1. **`PERF-001` — Repaint Idle 30 Hz & Polling Berat di GUI Thread (Confirmed)**
   - **Lokasi:** `src/ui/main_window.cpp:2816-2842`, `src/ui/widgets/video_widget.cpp:54-57`, `src/ui/status_bar.cpp:117-242`.
   - **Bukti:** `VideoWidget::update_detections()` memanggil `viewport()->update()` 30×/detik meski deteksi kosong dan tidak ada kamera. Setiap 33 ms, `on_timer_tick()` memanggil `get_system_status()` (mengunci `camera_mutex_`, menyalin `CameraCaps` + 11 string `SessionInfo`) dan `GlobalMemoryStatusEx()`.
   - **Optimasi:** Dirty-check sebelum `viewport()->update()`; turunkan polling resource/status bar ke 1–2 Hz; cache `camera_name` saat connect.
2. **`PERF-002` — `stretcher_mutex_` Ditahan Sepanjang `convert_to_preview_8bit` (Confirmed + Hipotesis Stutter UI)**
   - **Lokasi:** `src/app/app_controller.cpp:1677-1696, 395-531`.
   - **Bukti:** Slider UI (histogram, gamma, EV shift) mengantre di `stretcher_mutex_` selama pemrosesan full-frame (`CLAHE`/`2D Sky-Flat`/`Sharpen`).
   - **Optimasi:** Snapshot `StretchConfig` dalam O(1) di bawah kunci, proses lock-free, tulis balik EMA state di bawah micro-lock.
3. **`PERF-003` — Kaskade Alokasi & Salinan Buffer Per-Frame + `record_ring_buffer_{64}` Tanpa Batas MB (Confirmed)**
   - **Lokasi:** `src/app/app_controller.cpp:1631-1796`, `src/app/app_controller.h:318`, `src/core/latest_slot.h:42-48`, `src/ui/widgets/video_widget.cpp:39-50`.
   - **Kuantifikasi:** ~44–56 MB alokasi/frame pada 1080p RGB (~1.3–1.7 GB/s @ 30 FPS) dan ~260–330 MB/frame pada 12 MP RGB; `FramePool` sudah ada namun belum dipakai; `LatestSlot::get_latest()` men-deep-copy `PreviewData`; `VideoWidget` memanggil `apply_fit()` tiap frame ketika `zoom_factor_ == 0.0` (Fit); `record_ring_buffer_{64}` berpotensi memakai **4.61 GB** (12 MP) hingga **10.02 GB** (26 MP).
   - **Optimasi:** Aktifkan `FramePool`, simpan `std::shared_ptr<const PreviewData>` di `LatestSlot`, batasi `RingBuffer` berdasarkan MB (mis. 512 MB), hapus salinan `last_vis_pixels_` per frame, panggil `apply_fit()` hanya saat resize/ganti ukuran frame.
4. **`PERF-004` — `ImageWriter::write_png_8bit` Tidak Menggunakan Kompresi Deflate (Confirmed)**
   - **Lokasi:** `src/imaging/io/image_writer.cpp:334-499`.
   - **Bukti:** Menggunakan blok uncompressed (`BTYPE=00`) sehingga 1080p RGB PNG berukuran `6.2 MB` (12 MP = `36 MB`), memakai CRC32 bit-by-bit (8 iterasi/byte), dan mengalokasikan 3× buffer gambar penuh sekaligus.
   - **Optimasi:** LUT CRC32 256-entry + kompresi Deflate nyata (level 1–3) + streaming IDAT.

### 2.2 Prioritas P1 & P2

- **`PERF-005` (P1 — `writer_worker` & `Session::write_manifest`):** Membuka/flush/tutup `capture_metadata.csv` setiap frame (`app_controller.cpp:2053-2142`), menghitung ulang `compute_phenomena` + `find_preceding_ijtima` setiap frame (`ephemeris.cpp:210-298`), dan menjalankan `recursive_directory_iterator` seluruh folder sesi setiap 5 detik (`session.cpp:299-330`). *Solusi:* Pertahankan stream CSV terbuka per sesi, cache `ijtima`, hitung `disk_usage_bytes` secara inkremental.
- **`PERF-006` (P1 — `ImageStretcher`, `stretch.cpp:81-1053`):** 4–5× alokasi histogram 65k (`256 KB` × 4–5), rebuild LUT 65k setiap frame bahkan di mode manual, `float tmp` (`4*W*H*C`) di `apply_sharpen`, 5× buffer di CLAHE, dan salinan penuh di `apply_flip_16bit`. *Solusi:* Scratch buffer persisten per resolusi, cache LUT, skip histogram jika tak diperlukan, in-place swap untuk flip.
- **`PERF-007` (P1 — `LiveStacker`, `stacker.cpp:299-568` & `main_window.cpp:1427-1538`):** Live `Mean`/`Sum` menghitung ulang `O(W*H*N)` tiap frame; Offline stacking memuat seluruh file FITS ke RAM sekaligus dan memblokir GUI thread. *Solusi:* Akumulator berjalan O(1) untuk live `Mean`/`Sum`; streaming file satu-per-satu di background thread untuk offline stacking.
- **`PERF-008` (P1 — `debayer_bilinear`, `debayer.cpp:78-108`):** Loop 3×3 generik + 3 pembagian integer per piksel (`36M` divisi pada 12 MP). *Solusi:* Spesialisasi 4 kasus paritas interior dengan bit-shift `>> 1` / `>> 2`.
- **`PERF-009` (P1 — Startup AI & Plate Solve, `onnx_detector.cpp:485-538,853,977`, `plate_solver.cpp:282`):** `init_ai` menjalankan SHA-256 `42.67 MB` + ORT `CreateSession` sinkron di konstruktor `MainWindow`; `runInference` menyalin ulang output tensor; `on_plate_solve_clicked` berjalan sinkron di GUI thread dan menjalankan `detect_stars()` dua kali.
- **`PERF-010` (P2 — Video/Log/Writers/Packaging):** `VideoWidget` memakai software rasterizer `QGraphicsView` (`QPixmap::fromImage` + `SmoothPixmapTransform` tiap frame); `LiveLogPanel` menjalankan 7 regex per baris meski panel dilipat; `FitsWriter` mengalokasikan `72–156 MB` buffer utuh; `AviWriter` memanggil `std::fill` `6.2 MB` setiap frame padahal langsung ditimpa; staging `dist/package/Sabit` (`144.1 MB`) masih menyimpan `hilal_v1.onnx` (`11.67 MB`), `logo_onyx.png` (`0.79 MB`), dan sisa `Captures/` (`25.4 MB`).

---

## Bagian 3: Visual Hierarchy, Typography & Visual QA Delivery Gate
*(Referensi: `visual-hierarchy-and-type` & `visual-qa-delivery-gate`)*

### 3.1 Evaluasi Ranked Focal Order
- **Target Scan Order:** `1st` Viewport video + BBox AI & CTA `Record` -> `2nd` `#PanelTitle`, `#SectionHeader`, Judul Dialog -> `3rd` Nilai telemetri `#FieldValue` & kontrol input -> `4th` `#FieldLabel` & status bar.
- **Kegagalan Saat Ini:** Aturan global `* { font-size: 12px; }` menimpa ukuran font judul dialog (`setPointSize(11)` ter-override jadi `12px`), sementara `#PanelTitle` (`11px`) lebih kecil dari `#SectionHeader` (`12px`).

### 3.2 Temuan High & Medium

1. **`UX-001` [HIGH] `ThemeManager::load_tokens()` Mengabaikan `tokens.json` (`"colors"` vs `"tokens"`)**
   - **Lokasi:** `src/ui/theme/tokens.json:4,30,56` vs `src/ui/theme/theme_manager.cpp:131`.
   - **Solusi Minimal:** Baca `"tokens"` dengan fallback `"colors"`.
2. **`UX-002` [HIGH] Global `* { font-size: 12px; }` Meratakan Hierarki Judul Dialog & Sidebar**
   - **Lokasi:** `src/ui/theme/theme_manager.cpp:210-213,341-381`; 7 dialog di `src/ui/dialogs/*.cpp`.
   - **Solusi Minimal:** Beri `objectName("DialogTitle")` dan terapkan skala tipografi eksplisit (`DialogTitle 16px/600`, `PanelTitle 13px/700`, `SectionHeader 13px/600`, `FieldValue 12px`, `FieldLabel 11px`).
3. **`UX-003` [HIGH] Toolbar & `SabitStatusBar` Overflow pada Lebar Minimum `1120px`**
   - **Lokasi:** `src/ui/main_window.cpp:73,696-929`, `src/ui/status_bar.cpp:32-72`.
   - **Solusi Minimal:** Ganti `setFixedSize`/`setFixedHeight` dengan `setMinimumWidth`/`setMinimumHeight`, sembunyikan label teks toolbar atau badge efemeris status bar di bawah lebar `1280px`.
4. **`UX-004` [HIGH] Penulisan SVG Tema ke Folder Aplikasi Read-Only**
   - **Lokasi:** `src/ui/theme/theme_manager.cpp:855-887`.
   - **Solusi Minimal:** Tulis SVG hasil generate tema ke `QStandardPaths::CacheLocation`.
5. **`UX-005` [HIGH] Indikator Fokus Keyboard Tak Terlihat & Histogram Tidak Dapat Dioperasikan Keyboard**
   - **Lokasi:** `src/ui/theme/theme_manager.cpp:232,297-384,508-510,632-682`; `src/ui/widgets/histogram_widget.cpp:15-24`.
   - **Solusi Minimal:** Tambahkan aturan `:focus` 2px `@FOCUS@` ber-spesifisitas cukup untuk seluruh tombol, checkbox, radio, slider, dan header seksi.
6. **`UX-006` [HIGH] Terjemahan i18n Tidak Lengkap (~40% Kontrol Panel & Dialog)**
   - **Lokasi:** `src/ui/i18n/translator.cpp:64,192,250`, `camera_panel.cpp:410-446`, `processing_panel.cpp:634-676`, `histogram_widget.cpp:330-369`, `main_window.cpp:581,836,1277,1353`, `ephemeris_detail_dialog.cpp:250`, `settings_dialog.cpp:119-541`.
   - **Solusi Minimal:** Pindahkan seluruh string UI ke `translator.cpp` dan lengkapi `retranslate_ui()`.
7. **`UX-007` [MEDIUM] Kontras Light Theme `success` (`4.31:1` < 4.5:1 AA) & Border Kontrol Memakai `@BORDER@` (`1.3:1`)**
   - **Lokasi:** `tokens.json:66,77`, `theme_manager.cpp:83,95,462-657`.
   - **Solusi Minimal:** Gelapkan Light `success` menjadi `#186A2B`; gunakan `@BORDER_CONTROL@` pada input/checkbox/slider.
8. **`UX-008` [MEDIUM] Kliping Kontrol Fixed-Width di Sidebar & Dialog**
   - **Lokasi:** `configure_capture_dialog.cpp:173`, `camera_panel.cpp:220-334`, `processing_panel.cpp:58-70,238-254`, `mount_panel.cpp:80-154`.
9. **`UX-009` [MEDIUM] ~20 Kontrol `SettingsDialog` Tidak Terhubung & Reset Capture Dir ke `"sessions"`**
   - **Lokasi:** `settings_dialog.cpp:61-555,612`; `main_window.cpp:2674-2725`.
10. **`UX-010` [MEDIUM] Diferensiasi Status Aktif NightRed di Histogram & `FluentBadge`, Aksesibilitas (`setAccessibleName`), & Empty/Cancel States**
    - **Lokasi:** `histogram_widget.cpp:395-698`, `fluent_badge.cpp:218-242`, `live_log_panel.cpp:133-145`, `camera_dialog.cpp:50-105`, `calibration_dialog.cpp:190-295`.
11. **`UX-011` [LOW] Ukuran Font Sub-11px (`7pt`/`8pt`), Font Tidak Dibundel, & Inkonsistensi Minor**
    - **Lokasi:** `histogram_widget.cpp:595`, `fluent_badge.cpp:100-255`, `calibration_dialog.cpp:64-103`, `camera_panel.h:99-103` (dead members), `fluent_card.cpp:47` (`radius 10` vs `6px`).

---

## Bagian 4: Celah Pengujian (Test Coverage Gaps)

1. Belum ada mock/integration test untuk jalur COM/USB `ZwoCamera`, `QhyCamera`, `AscomCamera` (timeout detach), `UvcCamera` (`worker_loop`), dan `AscomMount` disconnect counter.
2. Belum ada uji path non-ASCII / Unicode (mis. `Hilāl_1448H`) di seluruh file writer, `Session`, dan `OnnxDetector`.
3. Belum ada uji teardown saat menutup `MainWindow` ketika `connect_camera_async`, `connect_mount_async`, atau `on_check_updates_clicked` sedang aktif.
4. Belum ada uji round-trip `save_persisted_settings()` -> `load_persisted_settings()` maupun integrasi jaringan lokal untuk `UpdateDialog` & `ReportIssueDialog`.

---

## Rekomendasi Urutan Remediasi (Saat Disetujui)

1. **Gelombang 1 (Stabilitas & Keamanan Lapangan):** `CRIT-001`, `CRIT-002`, `HIGH-001` (UTF-8 paths), `HIGH-004` (UVC COM), `HIGH-005` (AscomMount counter), `HIGH-006` (driver data races), `MED-005` (konfirmasi tutup saat merekam).
2. **Gelombang 2 (Performa Live View & I/O):** `PERF-001` (idle 30 Hz repaint/polling), `PERF-002` (`stretcher_mutex_`), `PERF-003` (`LatestSlot` shared_ptr + `RingBuffer` MB cap + `apply_fit`), `PERF-004` (kompresi PNG + CRC LUT), `PERF-005` (CSV stream + cache `ijtima` + inkremental manifest).
3. **Gelombang 3 (UI/UX, Token, A11y & Packaging):** `UX-001` (`tokens.json`), `UX-002` (hierarki tipografi), `UX-003` (overflow toolbar/status bar), `UX-004` (SVG ke `CacheLocation`), `UX-005` (keyboard focus), `UX-006` (i18n), `UX-009` (Settings placebo/reset), `HIGH-002/003/007` (DLL/updater/deploy script).
