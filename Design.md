# Design.md: Sabit UI/UX

Panduan perbaikan tampilan Sabit (C++20, Qt 6 Widgets, Qlementine). Acuan: dua gambar referensi, `01-PRD.md` (FR-28, FR-29, NFR-11, NFR-12), dan kode di `src/ui/`. Nomor baris mengacu ke kode saat dokumen ini ditulis (9 Des 2026).

## 1. Arah desain

- **Warna dan tipografi** dari referensi 1: krem hangat, cokelat, near-black, Plus Jakarta Sans.
- **Struktur komponen** dari referensi 2: satu komponen dasar, beberapa varian, dipakai ulang di semua layar.
- **Viewport kamera tetap gelap** di semua tema. Citra adalah konten utama, UI di sekitarnya tenang.
- Ungu dari referensi 2 tidak dipakai. Kalau mau gaya ungu, cukup ganti token `accent`, `accent_secondary`, `focus`, lalu cek ulang kontras.
- Yang tidak dibawa dari referensi: ilustrasi, huruf serif besar, tulisan tangan, bayangan lembut (QSS tidak punya `box-shadow`).

Aturan utama: **tidak ada warna hex di luar `theme_manager.cpp` dan `tokens.json`.** Pengecualian hanya warna kanal histogram (R, G, B) dan dasar hitam histogram.

## 2. Token warna

| Token | Light | Dark | Night Red | Dipakai untuk |
|---|---|---|---|---|
| `bg` | `#F7F5F2` | `#121110` | `#050000` | latar jendela |
| `surface` | `#FFFFFF` | `#1B1917` | `#100101` | kartu, toolbar, menu |
| `surface2` | `#F1ECE5` | `#252220` | `#170202` | input, tombol sekunder, log |
| `hover` | `#E9E1D7` | `#302C29` | `#220303` | hover |
| `border` | `#E3DBD0` | `#38332F` | `#3A0606` | pemisah dan tepi kartu (dekoratif) |
| `border_subtle` | `#EEE9E2` | `#2A2724` | `#240404` | pemisah halus |
| `border_control` **(baru)** | `#8F8275` | `#80766C` | `#BF1515` | tepi input, checkbox, toggle |
| `text` | `#111827` | `#F7F5F2` | `#FF2A2A` | teks utama |
| `muted` | `#5F574F` | `#B3AAA0` | `#EA1F1F` | label, teks sekunder |
| `accent` | `#7C5E4A` | `#D4C4B0` | `#FF2A2A` | terpilih, aktif, slider |
| `accent_secondary` | `#6B5040` | `#B89A82` | `#EA1F1F` | aksen kedua |
| `on_accent` | `#FFFFFF` | `#1B1410` | `#050000` | teks di atas accent |
| `focus` | `#7C5E4A` | `#D4C4B0` | `#FF2A2A` | ring fokus 2px |
| `danger` | `#B42318` | `#F87168` | `#FF2A2A` | rekam, error, abort |
| `danger_bg` | `#FDECEA` | `#3A1714` | `#220303` | latar peringatan bahaya |
| `on_danger` **(baru)** | `#FFFFFF` | `#1B0A08` | `#050000` | teks di atas danger |
| `success` | `#276B32` | `#6FCF7C` | `#FF2A2A` | terhubung, lolos kriteria |
| `warn` | `#8A5300` | `#F5B545` | `#FF2A2A` | peringatan |
| `info` **(baru)** | `#1D5FBF` | `#78AEFA` | `#FF2A2A` | informasi |
| `video_bg` | `#0F1115` | `#0A0908` | `#020000` | viewport |
| `overlay` **(baru)** | `#D4C4B0` | `#D4C4B0` | `#FF2A2A` | grid, retikel, HUD di atas video |
| `console_fg` | `#3D3630` | `#E4DCD2` | `#FF2A2A` | teks log |

Kontras sudah dihitung: teks dan status di atas `bg`, `surface`, `surface2` minimal 4,5:1 di ketiga tema. `border_control` ditargetkan minimal 3:1 terhadap `surface`.

Di Night Red semua status berwarna sama, jadi **status wajib punya teks atau ikon**, tidak boleh hanya warna (misal "Lolos" / "Tidak lolos").

### Cara menerapkan token

1. `theme_manager.h`: tambah `border_control`, `on_danger`, `info`, `overlay` ke `ThemeColors`.
2. `theme_manager.cpp`: ubah `set_fallback_tokens()`, `parse_theme`, dan tambah `qss.replace` untuk token baru.
3. `tokens.json`: ubah nilai yang sama. Hapus kunci kembar (`backgroundColorMain1`, `primaryColor`, dst.) karena tidak dibaca `parse_theme`.
4. `to_qlementine_theme()`: `borderRadius = 8.0`, nama tema disamakan.

Ubah **fallback C++ dan JSON sekaligus**. Saya tidak menemukan langkah build atau installer yang menyalin `tokens.json`, jadi aplikasi terpasang kemungkinan memakai fallback.

## 3. Tipografi

Font UI: **Plus Jakarta Sans** (lisensi OFL). Angka, koordinat, log: **Cascadia Mono**, cadangan Consolas.

Bundel file TTF (Regular, Medium, SemiBold) di `assets/fonts/`, muat di `main.cpp` sebelum `apply_theme` dengan `QFontDatabase::addApplicationFont`, dan pastikan installer ikut menyalinnya. Jangan ambil dari internet (NFR-08).

```css
* { font-family: 'Plus Jakarta Sans', 'Segoe UI Variable', 'Segoe UI', sans-serif; font-size: 12px; }
```

| Peran | Ukuran | Bobot |
|---|---|---|
| Judul dialog | 18px | 600 |
| Judul grup, judul kartu | 13px | 600 |
| Isi, tombol, input | 12px | 400 / 500 |
| Label field, status bar | 11px | 500 |

Tidak ada teks di bawah 11px. Judul memakai sentence case, bukan huruf kapital semua ("Rincian kendala", bukan "RINCIAN KENDALA").

## 4. Spasi, radius, ukuran

- Skala spasi: **4, 8, 12, 16, 24, 32**. Nilai 3, 5, 6, 14 di layout dibulatkan ke skala ini.
- Radius: kontrol 8px, kartu dan dialog 10px, badge pill.
- Tinggi kontrol: **40px** untuk Record, Stop, Snapshot, AI, dan tombol utama dialog. **32px** untuk input dan tombol sekunder.
- Hapus `setFixedHeight` / `setFixedSize` pada kontrol. Pakai `min-height` dan `setMinimumWidth` supaya teks Indonesia dan DPI 200% tidak terpotong.

Catatan: NFR-12 meminta target klik minimal 40x40px untuk aksesibilitas. Kontrol 32px belum memenuhinya. Pilih salah satu: naikkan semua ke 40px (sidebar jadi lebih panjang), atau revisi NFR-12 untuk kontrol padat desktop.

## 5. Layout

```
+------------------------------------------------------------------+
| Menu                                                             |
+------------------------------------------------------------------+
| [Rekam][Stop][Foto] | Target Format Batas | Zoom Retikel Grid | [AI] |
+---------------------------------------------+--------------------+
|                                             | Kontrol observasi  |
|              Viewport (selalu gelap)        | [Efemeris       v] |
|                                             | [Kamera         v] |
|                                             | [Pemrosesan     v] |
|                                             | [Histogram      v] |
+---------------------------------------------+--------------------+
| Kamera · FPS · AI · Mount        Frame ▓▓░ 40/100   RAM · Disk   |
+------------------------------------------------------------------+
```

- Toolbar tinggi 48px. Grup dipisah satu garis `ToolbarDivider`.
- Di lebar sempit, sembunyikan label toolbar ("Target", "Format", "Batas") dan pindahkan ke tooltip serta `accessibleName`.
- Sidebar 360 sampai 480px, padding 8px, jarak antar kartu 8px.
- Jendela minimum **1120x720** (NFR-11). Kode sekarang `1150x720` (`main_window.cpp:67`).
- Status bar: kiri status perangkat, tengah progres frame, kanan sumber daya. Koordinat dan jam pindah ke panel Efemeris kalau tidak muat di 1120px.

## 6. Komponen

Pakai ulang komponen yang sudah ada. Tidak perlu kelas widget baru atau dependensi baru.

### Tombol

| Varian | Selector | Tampilan |
|---|---|---|
| Primary | `QPushButton[class="primary"]` | latar `text`, teks `bg` (hitam di Light, krem di Dark) |
| Secondary | `QPushButton` | latar `surface2`, tepi `border` |
| Text | `QPushButton#ResetButton` | transparan, teks `muted` |
| Danger | `QPushButton[class="danger"]` | latar `danger_bg`, teks dan tepi `danger` |

Satu dialog hanya punya satu tombol primary. Semua varian punya state hover, pressed, focus, disabled.

```css
QPushButton[class="primary"] { background: @TEXT@; color: @BG@; border-color: @TEXT@; font-weight: 600; }
QPushButton[class="primary"]:hover { background: @ACCENT@; color: @ON_ACCENT@; border-color: @ACCENT@; }
QPushButton[class="danger"] { background: @DANGER_BG@; color: @DANGER@; border-color: @DANGER@; }
QPushButton[class="danger"]:hover { background: @DANGER@; color: @ON_DANGER@; }
QPushButton:focus, QToolButton:focus { border: 2px solid @FOCUS@; }
QPushButton:disabled { background: @SURFACE@; color: @MUTED@; border: 1px dashed @BORDER@; }
```

Taruh aturan `:disabled` setelah aturan varian, supaya tombol primary yang nonaktif tidak terlihat aktif.

### Komponen lain

| Komponen | File | Perubahan |
|---|---|---|
| Input, combo, spinbox | QSS | tepi `border_control`, tinggi 32px, fokus 2px `focus`, error tepi `danger` + teks penjelas |
| Checkbox | QSS | tepi `border_control`; saat dicentang tampilkan ikon centang, bukan hanya blok warna |
| Toggle | `FluentToggleSwitch` | tepi off `border_control`, tambah gambar ring fokus di `paintEvent` |
| Kartu seksi | `CollapsibleSection` | header warna `surface` (bukan `surface2`), radius 10px, judul 13px, chevron `muted` |
| Kartu dialog | `FluentCard` | radius 10px, hapus garis highlight atas, atur judul lewat QSS `#CardHeaderTitle` |
| Badge | `FluentBadge` | ikut token, ukuran font 11px; marquee hanya untuk nama kamera |
| Tab | `QTabBar` | gaya garis bawah: tab aktif `text` + garis 2px `accent`, tanpa kotak |
| Alert | `QLabel[alert="..."]` **(baru, QSS saja)** | success, warn, danger, info: latar `surface2`, tepi kiri 3px warna status, ikon + teks |
| Progress | `#FrameProgress` | tinggi 8px, chunk `accent` |
| Log | `LiveLogPanel` | latar `surface2`, warna highlight dari token status |
| Menu, scrollbar, splitter | QSS | ikut token; tambah scrollbar horizontal |

```css
QLabel[alert="warn"] { background: @SURFACE2@; color: @TEXT@; border-left: 3px solid @WARN@; border-radius: 4px; padding: 8px 12px; }
/* sama untuk success, danger, info */
```

### Tombol AI (3 state)

| State | Tampilan | Ikon |
|---|---|---|
| Off | outline `border_control`, teks `muted` | warna `muted` |
| Memuat | tepi `warn`, teks `warn`, tombol nonaktif | warna `warn` |
| On | latar accent 16%, tepi dan teks `accent` | warna **`accent`** |

### Teks dan bahasa

Semua string lewat `tr_str` (FR-29). Pola `is_id ? "..." : "..."` yang tersebar dipindahkan ke `translator.cpp` saat file terkait disentuh.

## 7. Temuan di kode (perbaiki dulu)

| # | Masalah | Lokasi | Perbaikan |
|---|---|---|---|
| 1 | Tema tidak tersimpan: Light ditulis sebagai `dark`, dan nilai `theme` tidak pernah dibaca saat start | `main_window.cpp:2259`, `2236-2250` | kode di bawah |
| 2 | Tombol Abort mount memakai `class="danger"` tapi tidak ada QSS-nya, jadi tampil seperti tombol biasa | `mount_panel.cpp:153` | QSS danger di bagian 6 |
| 3 | Ikon tombol AI saat On memakai `on_accent` (putih) di latar transparan tipis, nyaris hilang di Light | `main_window.cpp:558` | pakai `colors.accent` |
| 4 | Timestamp video kuning `#FACC15` juga di Night Red, melanggar FR-28 | `video_widget.cpp:415-418` | pakai `overlay` |
| 5 | Ikon rekam punya warna tetap `#E53935`; `grid.svg` punya `#e3e3e3` (hampir putih) | `assets/icons/` | ganti ke `currentColor` |
| 6 | Log selalu gelap, warna biru/hijau tetap muncul di Night Red | `live_log_panel.cpp:21-68`, `138-147`; `theme_manager.cpp:655-664` | hapus `setStyleSheet`, pakai token, panggil `rehighlight()` saat ganti tema |
| 7 | Dialog update dan lapor kendala memakai ungu/hijau tetap | `update_dialog.cpp:630-662`, `report_issue_dialog.cpp:117,192,207+` | pakai properti `alert` / `state` |
| 8 | Peringatan ST4 warna tetap | `mount_panel.cpp:166` | `alert="warn"` |
| 9 | Dialog efemeris dan kalibrasi memilih hex sendiri, di Light memakai cyan `#67E8F9` di atas putih | `ephemeris_detail_dialog.cpp:121,355`, `calibration_dialog.cpp:134` | pakai `state="ok/bad/warn"` |
| 10 | Divider toolbar di-hardcode, menimpa QSS tema | `main_window.cpp:582` | hapus `setStyleSheet` |
| 11 | Seksi Mount tidak ikut refresh saat ganti tema | `main_window.cpp` `refresh_theme_icons()` | tambah `mount_sec_` ke daftar |
| 12 | Overlay video memakai `accent`; dengan palet baru cokelat di atas hitam kurang terlihat | `video_widget.cpp:166,201,395,433` | pakai `overlay` |
| 13 | Shortcut `Ctrl+O` dipasang ke dua action, Qt menganggapnya ambigu | `main_window.cpp:796,805` | hapus salah satu |
| 14 | `AiPanel` ikut dikompilasi tapi tidak pernah dibuat | `panels/ai_panel.*`, `ui/CMakeLists.txt:34-35`, `main_window.h:23` | hapus ketiganya (termasuk `#include`), jangan di-restyle |
| 15 | Kontras lama gagal: success 2,5:1 dan warn 2,2:1 di Light; muted 2,4:1 di Night Red | `theme_manager.cpp` | selesai oleh token baru |

Perbaikan nomor 1:

```cpp
// save_persisted_settings()
const auto t = ThemeManager::instance().current_theme();
gen["theme"] = t == ThemeType::NightRed ? "night_red" : t == ThemeType::Light ? "light" : "dark";

// load_persisted_settings(), di dalam blok "general"
const QString theme = gen_obj["theme"].toString("dark");
ThemeManager::instance().apply_theme(qApp,
    theme == "night_red" ? ThemeType::NightRed : theme == "light" ? ThemeType::Light : ThemeType::Dark);
refresh_theme_icons();
```

## 8. Urutan penerapan

1. Bug 1, 2, 3, 11, 13 (kecil, tidak tergantung desain baru).
2. Token baru di `theme_manager` dan `tokens.json`.
3. Hapus warna hardcode (bug 4 sampai 10, 12), hapus `AiPanel`.
4. Font, tipografi, QSS komponen.
5. Ukuran dan layout toolbar, sidebar, status bar.

Satu langkah satu commit, cek tiga tema setelah tiap langkah.

## 9. Checklist selesai

- [ ] Light, Dark, Night Red tetap tersimpan setelah aplikasi ditutup dan dibuka lagi.
- [ ] Ganti tema saat aplikasi berjalan mengubah semua panel dan dialog tanpa restart.
- [ ] Night Red: tidak ada putih, kuning, biru, hijau. Cek juga tooltip, menu, `QMessageBox`, dialog file, title bar Windows, dan default Qlementine.
- [ ] `grep -rnE "#[0-9A-Fa-f]{6}" src/ui` hanya menyisakan `theme/` dan histogram.
- [ ] 1120x720 pada skala 100%, 150%, 200%: tidak ada teks atau tombol terpotong, bahasa Indonesia dan Inggris.
- [ ] Rekam, stop, foto, AI, ganti tema bisa dijalankan dari keyboard dan fokusnya terlihat.