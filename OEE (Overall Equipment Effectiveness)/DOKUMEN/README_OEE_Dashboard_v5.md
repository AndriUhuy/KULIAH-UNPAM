# 📊 OEE Dashboard System Pro — v5.0
### _Overall Equipment Effectiveness Monitor berbasis ESP32-S3_

> **Dibuat oleh:** Andri_Uhuy | **Platform:** ESP32-S3 | **Tahun:** 2026

---

## 📋 Daftar Isi
1. [Tentang Sistem](#1-tentang-sistem)
2. [Daftar Komponen Hardware](#2-daftar-komponen-hardware)
3. [Skema Wiring / Pemetaan Pin](#3-skema-wiring--pemetaan-pin)
4. [Instalasi Software & Upload Firmware](#4-instalasi-software--upload-firmware)
5. [Cara Penggunaan Pertama Kali](#5-cara-penggunaan-pertama-kali)
6. [Alur Kerja Harian (Step-by-Step)](#6-alur-kerja-harian-step-by-step)
7. [Panduan Web Dashboard](#7-panduan-web-dashboard)
8. [Penjelasan Formula OEE](#8-penjelasan-formula-oee)
9. [Firmware Update Over-The-Air (OTA)](#9-firmware-update-over-the-air-ota)
10. [Troubleshooting](#10-troubleshooting)
11. [Referensi Cepat — Ringkasan Pin & State](#11-referensi-cepat--ringkasan-pin--state)

---

## 1. Tentang Sistem

Sistem ini adalah alat pemantauan **OEE (Overall Equipment Effectiveness)** real-time untuk lini produksi industri. Sistem menggunakan ESP32-S3 sebagai otak utama, sensor proximity untuk menghitung produk secara otomatis, dan tiga tombol fisik untuk mencatat status mesin oleh operator.

**Hasil akhir:** Skor OEE dalam persen yang dihitung otomatis setiap detik, ditampilkan di LCD 16x2 dan Web Dashboard yang bisa diakses dari laptop/HP.

### Kemampuan Sistem
- ✅ Menghitung **Actual Output** otomatis via sensor proximity
- ✅ Mencatat **3 jenis timer**: Operating Time, Standby Time, Unplanned Downtime
- ✅ Menghitung **Availability, Performance, Quality, dan OEE** secara live
- ✅ **Web Dashboard** real-time dengan jam digital dari laptop
- ✅ **Ideal Cycle Time** bisa diatur langsung dari dashboard
- ✅ Input **Reject/Defect** oleh QC via dashboard
- ✅ **Reset shift** via tombol fisik (tahan 3 detik) atau tombol di dashboard
- ✅ **EEPROM backup**: data tidak hilang saat listrik mati

---

## 2. Daftar Komponen Hardware

| No | Komponen | Spesifikasi | Jumlah |
|----|----------|-------------|--------|
| 1 | Mikrokontroler | ESP32-S3 (Dev Board) | 1 |
| 2 | LCD Display | 16x2 karakter, modul I2C (alamat 0x27) | 1 |
| 3 | Sensor Proximity | NPN NO, tegangan 5V/12V/24V (pilih sesuai mesin) | 1 |
| 4 | Tombol Hijau | Push button momentary, NO (Normally Open) | 1 |
| 5 | Tombol Kuning | Push button momentary, NO (Normally Open) | 1 |
| 6 | Tombol Merah | Push button momentary, NO (Normally Open) | 1 |
| 7 | Tombol Reset | Push button momentary, NO (Normally Open) | 1 |
| 8 | LED Hijau | LED 5mm + resistor 220Ω | 1 |
| 9 | LED Kuning | LED 5mm + resistor 220Ω | 1 |
| 10 | LED Merah | LED 5mm + resistor 220Ω | 1 |
| 11 | Resistor | 220Ω (untuk LED) | 3 |
| 12 | Kabel Jumper | Male-to-Male / Female-to-Male | secukupnya |
| 13 | Breadboard / PCB | Mini breadboard atau PCB custom | 1 |
| 14 | Power Supply | 5V USB atau adaptor DC | 1 |

> **Catatan Sensor Proximity:** Jika sensor bekerja pada tegangan 12V/24V, gunakan **modul level shifter** atau **optocoupler** agar sinyal aman masuk ke pin 3.3V ESP32-S3.

---

## 3. Skema Wiring / Pemetaan Pin

### Ringkasan Pemetaan Pin ESP32-S3

```
ESP32-S3
┌─────────────────────────────────────┐
│  Pin 7  ──── SENSOR PROXIMITY (OUT) │  → Hitung produk otomatis
│  Pin 8  ──── SDA (LCD I2C)          │  → Data LCD
│  Pin 9  ──── SCL (LCD I2C)          │  → Clock LCD
│  Pin 14 ──── TOMBOL RESET           │  → Tahan 3 dtk = Reset shift
│  Pin 15 ──── TOMBOL MERAH           │  → State DOWNTIME
│  Pin 16 ──── TOMBOL KUNING          │  → State STANDBY
│  Pin 17 ──── TOMBOL HIJAU           │  → State RUNNING
│  Pin 4  ──── LED MERAH (+)          │  → Indikator Downtime
│  Pin 5  ──── LED KUNING (+)         │  → Indikator Standby
│  Pin 6  ──── LED HIJAU (+)          │  → Indikator Running
│  3.3V   ──── VCC LCD                │
│  GND    ──── GND semua komponen     │
└─────────────────────────────────────┘
```

### Diagram Wiring Tombol
Semua tombol menggunakan konfigurasi **INPUT_PULLUP** (aktif LOW):

```
ESP32-S3 Pin (14/15/16/17)
        │
        ├──── [TOMBOL] ──── GND
        │
    (Pull-up internal aktif otomatis di firmware)
```

### Diagram Wiring LED
```
ESP32-S3 Pin (4/5/6)
        │
        ├──── [Resistor 220Ω] ──── [LED Anoda (+)] ──── [LED Katoda (-)] ──── GND
```

### Diagram Wiring Sensor Proximity (NPN NO)
```
Sensor Proximity (NPN, Normally Open)
        │
  COKLAT/MERAH ──── VCC (5V atau 12V/24V sesuai spec sensor)
  BIRU          ──── GND
  HITAM (OUT)   ──── Pin 7 ESP32-S3
                     (+ Pull-up internal aktif di firmware)
```

> ⚠️ **Penting:** Jika sensor 12V/24V, jangan langsung hubungkan ke pin ESP32. Gunakan optocoupler PC817 sebagai pengaman.

### Wiring LCD I2C
```
LCD I2C Modul
  VCC  ──── 3.3V atau 5V ESP32-S3
  GND  ──── GND
  SDA  ──── Pin 8 ESP32-S3
  SCL  ──── Pin 9 ESP32-S3
```

---

## 4. Instalasi Software & Upload Firmware

### Langkah 1 — Install Arduino IDE
1. Download **Arduino IDE 2.x** dari [arduino.cc/en/software](https://arduino.cc/en/software)
2. Install dan buka Arduino IDE

### Langkah 2 — Tambahkan Board ESP32
1. Buka **File → Preferences**
2. Pada kolom _Additional boards manager URLs_, tambahkan:
   ```
   https://raw.githubusercontent.com/espressif/arduino-esp32/gh-pages/package_esp32_index.json
   ```
3. Buka **Tools → Board → Boards Manager**
4. Cari `esp32` lalu install **esp32 by Espressif Systems** (versi 3.x ke atas)

### Langkah 3 — Install Library yang Dibutuhkan
Buka **Tools → Manage Libraries**, cari dan install:

| Library | Author |
|---------|--------|
| `LiquidCrystal_I2C` | Frank de Brabander |

> Library lainnya (`WiFi`, `WebServer`, `Update`, `DNSServer`, `EEPROM`) sudah **bawaan ESP32**, tidak perlu install manual.

### Langkah 4 — Pilih Board yang Benar
1. **Tools → Board → ESP32 Arduino → ESP32S3 Dev Module**
2. Setting yang direkomendasikan:
   - **Upload Speed:** 921600
   - **USB CDC On Boot:** Enabled
   - **Flash Size:** 4MB (32Mb)
   - **Partition Scheme:** Default 4MB with spiffs

### Langkah 5 — Upload Firmware
1. Buka file `OEE_Dashboard_v5.ino` di Arduino IDE
2. Hubungkan ESP32-S3 ke komputer via kabel USB
3. Pilih port yang benar di **Tools → Port**
4. Klik tombol **Upload** (→)
5. Tunggu hingga muncul pesan `Hard resetting via RTS pin...`

> ✅ **Upload berhasil** jika LCD menampilkan `OEE PRO v5.0` lalu `Initializing`

### Langkah 6 — Cek Serial Monitor (Opsional)
Buka **Tools → Serial Monitor**, set baud rate **115200**. Akan muncul:
```
AP IP: 192.168.4.1
EEPROM loaded: out=0, op=0, sb=0, dt=0, def=0, ict=60000 ms
OEE System v5.0 Ready!
```

---

## 5. Cara Penggunaan Pertama Kali

### Koneksi ke WiFi ESP32
1. Setelah ESP32 menyala, buka pengaturan WiFi di **laptop atau HP**
2. Cari dan connect ke jaringan:
   - **SSID:** `OEE-Dashboard-S3`
   - **Password:** `12345678`
3. Buka browser (Chrome/Firefox/Edge), ketik di address bar:
   ```
   192.168.4.1
   ```
4. Web Dashboard akan muncul otomatis

> 💡 **Tips:** Jika tidak muncul, coba ketik `http://192.168.4.1` (dengan http://)

### Setting Ideal Cycle Time (Wajib dilakukan pertama kali)
Ideal Cycle Time adalah **waktu tercepat mesin bisa menyelesaikan 1 produk** — ambil dari spesifikasi mesin atau hasil pengukuran.

1. Scroll ke bawah di dashboard, cari kartu **"OEE Calculator"**
2. Pada bagian **"Ideal Cycle Time"**, masukkan nilai dalam menit dan detik
   - Contoh: mesin mampu buat 1 produk per 45 detik → isi `0 mnt` + `45 dtk`
   - Contoh: mesin mampu buat 1 produk per 2 menit → isi `2 mnt` + `0 dtk`
3. Klik **💾 Set**
4. Nilai aktif akan muncul di bawah: `⏱ Aktif: 45.0 dtk/produk`

> ⚠️ **Penting:** Nilai ini tersimpan permanen di EEPROM. Tidak akan hilang meski ESP32 dimatikan.

---

## 6. Alur Kerja Harian (Step-by-Step)

### Langkah 1 — Reset Data Awal Shift
Sebelum shift produksi dimulai, hapus semua data sisa shift sebelumnya.

**Cara 1 — Tombol Fisik (Pin 14):**
1. Tekan dan **tahan** Tombol Reset (Pin 14)
2. LCD akan berubah menjadi `TAHAN 3 DETIK` dan `UNTUK RESET!`
3. Tahan terus selama **3 detik penuh**
4. LCD menampilkan `DATA DIRESET!` dan `SHIFT BARU OK`
5. Semua counter dan timer kembali ke `0`, status kembali ke `IDLE`

**Cara 2 — Web Dashboard:**
1. Buka dashboard di browser
2. Klik tombol **"🔄 Reset Semua Counter & Timer"**
3. Konfirmasi pada popup yang muncul
4. Dashboard langsung kembali ke `0`

> 💡 **Catatan:** Setting Ideal Cycle Time **tidak ikut direset** — nilai ini tetap tersimpan.

---

### Langkah 2 — Mesin Mulai Produksi
Ketika mesin sudah siap dan mulai berjalan:

1. Operator tekan **Tombol Hijau (Pin 17)**
2. **LED Hijau** menyala
3. LCD berubah: `STATUS: RUNNING`
4. Dashboard banner berubah: ✅ **RUNNING (IDEAL)**
5. **Timer Operating Time** mulai berjalan (HH:MM:SS)
6. Setiap produk yang lewat sensor, **Actual Output** bertambah otomatis

---

### Langkah 3 — Waktu Istirahat / Ganti Material / Pemanasan Mesin
Saat mesin berhenti untuk aktivitas yang sudah **direncanakan** (istirahat, ganti material, setup mesin):

1. Operator tekan **Tombol Kuning (Pin 16)**
2. **LED Kuning** menyala, LED Hijau mati
3. LCD berubah: `STATUS: STANDBY`
4. Dashboard banner berubah: 🟡 **STANDBY**
5. **Timer Standby Time** mulai berjalan
6. ✅ Waktu Standby **TIDAK memotong** nilai Availability / OEE
7. Sensor QTY tetap aktif jika ada produk yang lewat

Ketika selesai istirahat/setup, tekan kembali **Tombol Hijau** untuk lanjut produksi.

---

### Langkah 4 — Mesin Tiba-tiba Rusak / Error
Jika mesin berhenti karena kejadian **tidak terduga** (kerusakan, material habis mendadak, error mesin):

1. Operator tekan **Tombol Merah (Pin 15)**
2. **LED Merah** menyala, LED lain mati
3. LCD berubah: `STATUS:DOWNTIME`
4. Dashboard banner berubah: 🔴 **DOWNTIME (ERROR)**
5. **Timer Unplanned Downtime** mulai berjalan
6. ⚠️ Waktu ini **LANGSUNG memotong** nilai Availability dan OEE

Setelah mesin diperbaiki dan siap kembali, tekan **Tombol Hijau** untuk lanjut produksi.

---

### Langkah 5 — Input Reject / Defect (oleh QC)
Dilakukan oleh tim Quality Control secara berkala atau di akhir shift:

1. Buka Web Dashboard
2. Hitung total produk cacat/reject secara fisik
3. Pada bagian **"Input Reject / Defect"**, ketik jumlahnya (misal: `5`)
4. Klik **💾 Simpan**
5. Dashboard otomatis menghitung ulang **Quality** dan **OEE**

---

### Langkah 6 — Membaca Skor OEE
Skor OEE ditampilkan secara **live otomatis** di dashboard. Tidak perlu klik tombol apapun.

| Komponen | Lokasi di Dashboard | Warna Indikator |
|----------|---------------------|-----------------|
| Availability | Kartu "OEE Visual Monitor" | 🔴 Merah |
| Performance | Kartu "OEE Visual Monitor" | 🟡 Kuning |
| Quality | Kartu "OEE Visual Monitor" | 🟢 Hijau |
| **OEE (Total)** | Kotak "⭐ Overall OEE" | Biru |

---

## 7. Panduan Web Dashboard

### Cara Mengakses
- Hubungkan ke WiFi `OEE-Dashboard-S3` (password: `12345678`)
- Buka browser → ketik `192.168.4.1`

### Layout Dashboard

```
┌─────────────────────────────────────────────────────────────────┐
│  ⚙️ OEE DASHBOARD SYSTEM          [v5.0] [Jam] [Status] [FW]  │  ← Header
├─────────────────────────────────────────────────────────────────┤
│  ✅ RUNNING (IDEAL) — Mesin beroperasi normal                   │  ← Status Banner
├──────────────────────────────────┬──────────────────────────────┤
│  ⏱️ Timer Operasional            │  📦 QTY Counter              │
│  🟢 Operating  🟡 Standby 🔴 DT │  Angka besar Actual Output   │
│                                  │  Target & ICT info           │
├──────────────────────────────────┴──────────────────────────────┤
│  📊 OEE Visual Monitor                                          │
│  [🔴 Availability %] [🟡 Performance %] [🟢 Quality %]         │
├─────────────────────────────────────────────────────────────────┤
│  🧮 OEE Calculator (Live Auto)                                  │
│  [Input fields readonly] → [Avail%] [Perf%] [Qual%] [OEE%]    │
│  ✏️ Input Defect + 💾 Simpan | ⏱️ Set Ideal Cycle Time         │
│  🔄 Reset Semua Counter & Timer                                 │
└─────────────────────────────────────────────────────────────────┘
```

### Elemen Dashboard

| Elemen | Fungsi |
|--------|--------|
| **Status Banner** | Menampilkan kondisi mesin saat ini secara real-time |
| **Timer Operating** | Stopwatch waktu mesin berjalan normal (hijau) |
| **Timer Standby** | Stopwatch waktu istirahat/planned downtime (kuning) |
| **Timer Downtime** | Stopwatch waktu mesin rusak/error (merah) |
| **QTY Counter** | Jumlah produk yang telah dicetak (dari sensor) |
| **Target Output** | Jumlah produk seharusnya selesai berdasarkan ICT |
| **OEE Visual Monitor** | 3 gauge persen: Availability, Performance, Quality |
| **OEE Calculator** | Data mentah + hasil perhitungan OEE secara otomatis |
| **Input Defect** | Kolom isi jumlah produk cacat oleh QC |
| **Set Ideal Cycle Time** | Atur kecepatan ideal mesin (menit + detik) |
| **Reset Button** | Hapus semua data untuk shift baru |
| **Jam Digital** | Waktu real-time dari browser laptop (pojok kanan atas) |
| **CONNECTED / DISCONNECTED** | Status koneksi ke ESP32 |

---

## 8. Penjelasan Formula OEE

### Availability (Ketersediaan Mesin)
Mengukur seberapa lama mesin benar-benar beroperasi dibanding waktu yang tersedia untuk produksi.

```
Availability = Operating Time / (Operating Time + Unplanned Downtime) × 100%
```

> ✅ **Standby Time TIDAK ikut dihitung** karena merupakan Planned Downtime (sudah direncanakan).

**Contoh:**
- Operating Time = 420 menit
- Unplanned Downtime = 30 menit
- Availability = 420 / (420 + 30) × 100% = **93.3%**

---

### Performance (Efisiensi Kecepatan)
Mengukur apakah mesin berjalan sesuai kecepatan idealnya.

```
Target Output  = Operating Time / Ideal Cycle Time
Performance    = Actual Output / Target Output × 100%
```

**Contoh:**
- Operating Time = 420 menit = 25.200 detik
- Ideal Cycle Time = 45 detik/produk
- Target Output = 25.200 / 45 = 560 produk
- Actual Output = 530 produk
- Performance = 530 / 560 × 100% = **94.6%**

---

### Quality (Kualitas Produk)
Mengukur persentase produk yang lolos tanpa cacat.

```
Good Output = Actual Output - Defect/Reject
Quality     = Good Output / Actual Output × 100%
```

**Contoh:**
- Actual Output = 530 produk
- Defect = 8 produk
- Good Output = 530 - 8 = 522 produk
- Quality = 522 / 530 × 100% = **98.5%**

---

### OEE (Overall Equipment Effectiveness)
Nilai akhir yang menggabungkan ketiga faktor di atas.

```
OEE = Availability × Performance × Quality
```

**Contoh (dari angka di atas):**
```
OEE = 93.3% × 94.6% × 98.5% = 86.9%
```

### Standar OEE Industri

| Skor OEE | Kategori | Keterangan |
|----------|----------|------------|
| ≥ 85% | 🌟 World Class | Standar industri terbaik |
| 65% – 84% | ✅ Bagus | Masih ada ruang perbaikan |
| 45% – 64% | ⚠️ Cukup | Perlu perhatian khusus |
| < 45% | ❌ Rendah | Perlu investigasi segera |

---

## 9. Firmware Update Over-The-Air (OTA)

Sistem mendukung update firmware tanpa kabel USB (OTA via WiFi).

### Langkah Update Firmware
1. Compile firmware baru di Arduino IDE: **Sketch → Export Compiled Binary**
2. File `.bin` akan tersimpan di folder project Arduino kamu
3. Hubungkan laptop ke WiFi `OEE-Dashboard-S3`
4. Buka browser → `192.168.4.1` → klik **🛠️ Firmware Update**
5. Halaman login muncul → masukkan password: `admin123`
6. Klik **📎 Pilih File Firmware (.bin)** → pilih file `.bin` hasil compile
7. Klik **🚀 Update Firmware**
8. Tunggu progress bar hingga 100%
9. ESP32 akan **restart otomatis** dan firmware baru aktif

> ⚠️ **Jangan matikan ESP32 saat proses update berlangsung!**

### Ganti Password OTA
Edit baris ini di awal kode `.ino`:
```cpp
const String loginPassword = "admin123";  // Ganti dengan password baru
```

---

## 10. Troubleshooting

### LCD tidak menyala / blank
| Kemungkinan Penyebab | Solusi |
|----------------------|--------|
| Alamat I2C salah | Cek alamat modul LCD (default 0x27). Jalankan I2C Scanner |
| SDA/SCL terbalik | Pastikan SDA → Pin 8, SCL → Pin 9 |
| VCC kurang | Coba power LCD dari 5V, bukan 3.3V |
| Kontras terlalu rendah | Putar potensiometer di modul I2C LCD |

### WiFi tidak muncul di daftar jaringan
| Kemungkinan Penyebab | Solusi |
|----------------------|--------|
| ESP32 belum ready | Tunggu 5-10 detik setelah power on |
| Upload gagal | Re-upload firmware, cek port yang dipilih |
| Hardware error | Tekan tombol BOOT di board lalu upload ulang |

### Sensor QTY tidak menghitung
| Kemungkinan Penyebab | Solusi |
|----------------------|--------|
| Kabel sensor lepas | Cek koneksi pin 7 |
| Tegangan sensor tidak sesuai | Pastikan output sensor turun ke ~0V saat aktif |
| Sensor PNP (bukan NPN) | Sistem ini dirancang untuk sensor **NPN NO** |
| Debounce terlalu singkat | Naikkan nilai `DEBOUNCE_DELAY` di kode jika sensor noise |

### Timer masih jalan saat IDLE setelah reset
- Pastikan menggunakan firmware **v5.0** (bukan versi lama)
- Cek di Serial Monitor, state harus menampilkan `State -> IDLE` setelah reset

### OEE selalu 0% / Performance 0%
| Kemungkinan Penyebab | Solusi |
|----------------------|--------|
| Ideal Cycle Time belum di-set | Isi nilai ICT di dashboard lalu klik Set |
| Operating Time masih 0 | Tekan Tombol Hijau dulu agar timer berjalan |
| Actual Output masih 0 | Pastikan sensor proximity berfungsi |

### Dashboard tidak update (DISCONNECTED)
- Pastikan laptop masih terhubung ke WiFi `OEE-Dashboard-S3`
- Refresh halaman browser (F5)
- Cek apakah ESP32 masih menyala (LED power board aktif)

---

## 11. Referensi Cepat — Ringkasan Pin & State

### Peta Pin

| Pin | Komponen | Arah | Keterangan |
|-----|----------|------|------------|
| 7 | Sensor Proximity | INPUT | Aktif LOW, hitung produk |
| 8 | SDA LCD I2C | I2C | Data LCD |
| 9 | SCL LCD I2C | I2C | Clock LCD |
| 14 | Tombol Reset | INPUT | Tahan 3 detik → reset shift |
| 15 | Tombol Merah | INPUT | Tekan → DOWNTIME |
| 16 | Tombol Kuning | INPUT | Tekan → STANDBY |
| 17 | Tombol Hijau | INPUT | Tekan → RUNNING |
| 4 | LED Merah | OUTPUT | Nyala saat DOWNTIME |
| 5 | LED Kuning | OUTPUT | Nyala saat STANDBY |
| 6 | LED Hijau | OUTPUT | Nyala saat RUNNING |

### State Mesin

| State | Tombol | LED | Timer Aktif | Potong OEE? |
|-------|--------|-----|-------------|-------------|
| IDLE | — | Semua mati | Tidak ada | Tidak |
| RUNNING | Hijau (Pin 17) | 🟢 Hijau | Operating Time | Tidak |
| STANDBY | Kuning (Pin 16) | 🟡 Kuning | Standby Time | **Tidak** |
| DOWNTIME | Merah (Pin 15) | 🔴 Merah | Unplanned DT | **Ya** |

### Kredensial WiFi & OTA

| Item | Nilai |
|------|-------|
| WiFi SSID | `OEE-Dashboard-S3` |
| WiFi Password | `12345678` |
| IP Address Dashboard | `192.168.4.1` |
| Password OTA Update | `admin123` |

---

_© 2026 OEE Dashboard System Pro v5.0 — Andri_Uhuy_
