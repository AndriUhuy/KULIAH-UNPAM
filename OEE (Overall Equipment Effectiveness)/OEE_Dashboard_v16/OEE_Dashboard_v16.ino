/*******************************************************
 * PROJECT : OEE Dashboard S3 Pro
 * BOARD   : ESP32-S3
 * LCD     : 16x2 I2C (alamat default 0x27)
 * AUTHOR  : Andri_Uhuy
 * DATE    : 2026
 * VERSION : 16.0 (NVS migration | softAPgetStationNum rate limit | LCD periodic refresh)
 *
 * PIN MAP:
 *   Pin 7  -> SENSOR_QTY    (Proximity/IR - hitung produk otomatis)
 *   Pin 14 -> BUTTON_RESET  (Tahan 3 detik = Reset semua data)
 *   Pin 15 -> BUTTON_RED    (Tekan = STATE_DOWNTIME)
 *   Pin 16 -> BUTTON_YELLOW (Tekan = STATE_STANDBY)
 *   Pin 17 -> BUTTON_GREEN  (Tekan = STATE_RUNNING)
 *   Pin 4  -> LED_RED       (Indikator Downtime)
 *   Pin 5  -> LED_YELLOW    (Indikator Standby)
 *   Pin 6  -> LED_GREEN     (Indikator Running)
 *   Pin 19 -> BUZZER        (Aktif HIGH — notifikasi event)
 *   Pin 20 -> LED_WIFI      (Kedip = AP aktif, Solid = ada client connect)
 *   Pin 8  -> SDA (I2C — LCD 0x27 + DS3231 0x68, share bus)
 *   Pin 9  -> SCL (I2C — LCD 0x27 + DS3231 0x68, share bus)
 *
 * BUZZER PATTERN:
 *   Boot ready        : 2x beep pendek (100ms)
 *   State berubah     : 1x beep pendek (80ms)
 *   Reset hold 3 dtk  : 1x beep panjang (400ms) sebagai konfirmasi
 *   Reset berhasil    : 3x beep pendek (80ms)
 *
 * LED WIFI PATTERN:
 *   AP aktif, belum ada client : Kedip lambat (500ms on/500ms off)
 *   Ada client terhubung       : Nyala solid
 *
 * HISTORY:
 *   Max MAX_HISTORY_RECORDS record shift di RAM
 *   Tersimpan saat: (1) Reset ditekan, (2) Tombol "Simpan Shift" di dashboard
 *   Download: /history/csv  atau  /history/json
 *
 * ALUR KERJA:
 *   STATE_IDLE     : Sistem baru nyala, belum ada input
 *   STATE_RUNNING  : Mesin produksi normal -> Operating Time naik
 *   STATE_STANDBY  : Istirahat/pemanasan  -> Standby Time naik (TIDAK potong OEE)
 *   STATE_DOWNTIME : Mesin rusak/error    -> Unplanned Downtime naik (POTONG OEE)
 *
 * FORMULA OEE:
 *   Availability = Operating / (Operating + Unplanned Downtime)
 *   Performance  = Actual Output / Target Output (via Ideal Cycle Time)
 *   Quality      = (Actual - Defect) / Actual
 *   OEE          = A x P x Q
 *******************************************************/

#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <RTClib.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Update.h>
#include <DNSServer.h>
#include <Preferences.h>

/* =========================================================
 * 1️⃣  KONFIGURASI WIFI & WEBSERVER
 * ========================================================= */
const char* ap_ssid     = "OEE-Dashboard-S3";
const char* ap_password = "12345678";
const byte  DNS_PORT    = 53;

WebServer server(80);
DNSServer dnsServer;
Preferences prefs;

/* =========================================================
 * 2️⃣  SECURITY (LOGIN UNTUK FIRMWARE UPDATE)
 * ========================================================= */
bool isAuthenticated = false;
const String loginPassword = "admin123";

/* =========================================================
 * 3️⃣  KONFIGURASI LCD & RTC
 * ========================================================= */
// LCD I2C address: 0x27 (paling umum) atau 0x3F (beberapa modul)
// Lihat Serial output "I2C SCAN" untuk konfirmasi alamat yang benar
#define LCD_ADDR 0x27
#define LCD_COLS 16
#define LCD_ROWS 2
LiquidCrystal_I2C lcd(LCD_ADDR, LCD_COLS, LCD_ROWS);
RTC_DS3231 rtc;
bool rtcAvailable = false;   // false jika modul tidak terpasang / gagal init

/* =========================================================
 * 🗂️  SHIFT HISTORY
 * ========================================================= */
#define MAX_HISTORY_RECORDS 50

struct ShiftRecord {
  char   dateStr[12];    // "YYYY-MM-DD\0"
  char   timeStr[9];     // "HH:MM:SS\0"
  float  opTimeMin;
  float  standbyMin;
  float  downTimeMin;
  unsigned long target;
  unsigned long actual;
  unsigned long defect;
  float  availability;
  float  performance;
  float  quality;
  float  oee;
};

ShiftRecord historyLog[MAX_HISTORY_RECORDS];
uint8_t     historyCount = 0;   // jumlah record yang sudah tersimpan

/* =========================================================
 * 4️⃣  PIN DEFINITIONS (ESP32-S3)
 * ========================================================= */
#define SDA_PIN        8
#define SCL_PIN        9

#define SENSOR_QTY     7    // Sensor proximity/IR - hitung produk otomatis
#define BUTTON_RESET   14   // Tahan 3 detik untuk reset semua data
#define BUTTON_RED     15   // Tombol Merah  -> DOWNTIME
#define BUTTON_YELLOW  16   // Tombol Kuning -> STANDBY
#define BUTTON_GREEN   17   // Tombol Hijau  -> RUNNING

#define LED_RED        4    // Indikator Downtime
#define LED_YELLOW     5    // Indikator Standby
#define LED_GREEN      6    // Indikator Running
#define BUZZER         19   // Buzzer aktif (HIGH = bunyi)
#define LED_WIFI       20   // Indikator WiFi client

/* =========================================================
 * 5️⃣  KONFIGURASI SISTEM
 * ========================================================= */
const unsigned long DEBOUNCE_DELAY    = 50;
const unsigned long RESET_HOLD_MS     = 3000UL;   // Tahan 3 detik untuk reset
const unsigned long MAX_COUNTER       = 9999999UL;
const unsigned long EEPROM_SAVE_DELAY = 10000UL;  // 10 detik — kurangi frekuensi flash write

// Ideal Cycle Time: waktu ideal mesin selesaikan 1 produk (bisa diubah dari dashboard)
// Default = 60 detik/produk. Disimpan di EEPROM agar tidak hilang saat mati listrik.
unsigned long idealCycleTimeMs = 60000UL;

/* =========================================================
 * 6️⃣  ENUM STATE MESIN
 * ========================================================= */
enum MachineState {
  STATE_IDLE,      // Sistem baru nyala / belum ada input
  STATE_RUNNING,   // Mesin produksi normal  -> Operating Time
  STATE_STANDBY,   // Istirahat/ganti material -> Standby Time (TIDAK potong OEE)
  STATE_DOWNTIME   // Mesin rusak/error       -> Unplanned Downtime (POTONG OEE)
};

MachineState currentState = STATE_IDLE;

/* =========================================================
 * 7️⃣  VARIABEL GLOBAL
 * ========================================================= */

// --- Data Produksi ---
unsigned long actualOutput = 0;   // Jumlah produk dari sensor
unsigned long defectCount  = 0;   // Reject/cacat dari operator (input manual)

// --- Akumulator Durasi Waktu (milidetik) ---
unsigned long operatingTime  = 0;   // Total Operating Time (mesin jalan)
unsigned long standbyTime    = 0;   // Total Standby / Planned Downtime
unsigned long downtimeTotal  = 0;   // Total Unplanned Downtime
unsigned long lastStateChangeMillis = 0;

// --- Debounce Tombol Warna ---
struct ColorButton {
  const uint8_t   pin;
  MachineState    stateToSet;
  bool            lastState;   // deteksi falling edge saja
};

ColorButton colorButtons[] = {
  { BUTTON_RED,    STATE_DOWNTIME, HIGH },
  { BUTTON_YELLOW, STATE_STANDBY,  HIGH },
  { BUTTON_GREEN,  STATE_RUNNING,  HIGH }
};

// --- Debounce Tombol Reset ---
unsigned long resetPressStartMs = 0;
bool          resetButtonHeld   = false;
bool          resetExecuted     = false;
bool          lastResetState    = HIGH;
unsigned long lastDebounceReset = 0;

// --- Debounce Sensor QTY ---
unsigned long lastDebounceQty = 0;
bool          lastQtyState    = HIGH;

// --- EEPROM save control (asinkron) ---
bool          needEEPROMSave   = false;
unsigned long lastEEPROMSaveMs = 0;

// --- Buzzer (non-blocking) ---
bool          buzzerActive     = false;
unsigned long buzzerOffMs      = 0;    // millis() saat buzzer harus mati

// --- Antrian beep (untuk pola multi-beep) ---
uint8_t       beepQueue        = 0;    // sisa jumlah beep yang harus dimainkan
unsigned long beepNextMs       = 0;    // millis() saat beep berikutnya boleh dimulai
unsigned long beepDuration     = 80;   // durasi setiap beep (ms)
unsigned long beepGap          = 100;  // jeda antar beep (ms)

// --- LED WiFi (non-blocking blink) ---
unsigned long lastWifiBlinkMs   = 0;
bool          wifiLedState      = false;
unsigned long lastClientCheckMs = 0;    // rate limit softAPgetStationNum
uint8_t       cachedClientCount = 0;    // hasil cek terakhir

// --- LCD refresh timer ---
unsigned long lastLcdRefreshMs = 0;

// --- Fallback timestamp (diisi dari browser via set_rtc jika RTC tidak terpasang) ---
char fallbackDate[12] = "N/A";   // "YYYY-MM-DD"
char fallbackTime[9]  = "N/A";   // "HH:MM:SS"

/* =========================================================
 * 8️⃣  NVS KEYS (menggantikan EEPROM address map)
 *   Menggunakan Preferences.h — wear leveling otomatis
 * ========================================================= */
#define NVS_NAMESPACE  "oee"

/* =========================================================
 * 9️⃣  FORWARD DECLARATIONS
 * ========================================================= */
void handleRoot();
void handleStatus();
void handleControl();
void handleLoginPage();
void handleAuth();
void handleUpdatePage();
void handleHistoryCSV();
void handleHistoryJSON();
String getWebPage();
String getLoginPage();
String getUpdatePage();
String formatDuration(unsigned long ms);
String getRTCDateStr();
String getRTCTimeStr();
void saveShiftToHistory();
void setState(MachineState newState);
void updateLEDs();
void updateLCDDisplay();
void saveToEEPROM();
void loadFromEEPROM();
void doReset();
void beep(uint8_t count, unsigned long duration = 80, unsigned long gap = 100);
void handleBuzzer();
void handleWifiLed();
void handleEEPROMSave();
void handleLCDRefresh();

/* =========================================================
 * 🔟  HTML UI - DASHBOARD
 * ========================================================= */
String getWebPage() {
  return R"rawliteral(
<!DOCTYPE html>
<html lang="id">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>OEE Dashboard Pro - Industrial Monitor</title>
    <style>
        * { margin: 0; padding: 0; box-sizing: border-box; }

        body {
            font-family: 'Inter', 'Segoe UI', system-ui, sans-serif;
            background: linear-gradient(135deg, #0a1929 0%, #0d1b2a 50%, #1b263b 100%);
            min-height: 100vh;
            padding: 20px;
            color: #e0e7ff;
            position: relative;
            overflow-x: hidden;
        }

        body::before {
            content: '';
            position: fixed;
            top: 0; left: 0; width: 100%; height: 100%;
            background:
                linear-gradient(90deg, rgba(30,58,138,0.03) 1px, transparent 1px),
                linear-gradient(rgba(30,58,138,0.03) 1px, transparent 1px);
            background-size: 50px 50px;
            pointer-events: none;
            z-index: 0;
        }

        .container { max-width: 1600px; margin: 0 auto; position: relative; z-index: 1; }

        /* ===== HEADER ===== */
        .header {
            background: linear-gradient(135deg, #1e3a8a 0%, #1e40af 100%);
            border: 1px solid rgba(59,130,246,0.2);
            padding: 24px 32px;
            border-radius: 12px;
            margin-bottom: 24px;
            box-shadow: 0 4px 24px rgba(0,0,0,0.4);
            position: relative;
            overflow: hidden;
        }

        .header::before {
            content: '';
            position: absolute;
            top: 0; left: 0; right: 0;
            height: 2px;
            background: linear-gradient(90deg, transparent, #60a5fa, transparent);
        }

        .header-content { display: flex; justify-content: space-between; align-items: center; }
        .header-title   { display: flex; align-items: center; gap: 16px; }

        .header-icon {
            width: 48px; height: 48px;
            background: rgba(255,255,255,0.1);
            border-radius: 10px;
            display: flex; align-items: center; justify-content: center;
            font-size: 24px;
        }

        .header h1 { font-size: 28px; font-weight: 700; letter-spacing: -0.5px; color: #fff; margin: 0; }

        .header-subtitle {
            font-size: 13px;
            color: rgba(255,255,255,0.7);
            margin-top: 4px;
            text-transform: uppercase;
            letter-spacing: 1px;
        }

        .header-info { display: flex; gap: 16px; align-items: center; }

        .info-badge {
            background: rgba(255,255,255,0.1);
            padding: 8px 16px;
            border-radius: 8px;
            font-size: 13px;
            font-weight: 600;
            border: 1px solid rgba(255,255,255,0.1);
            transition: all 0.3s ease;
            text-decoration: none;
            color: inherit;
        }

        .info-badge.online  { background: rgba(34,197,94,0.2);  border-color: rgba(34,197,94,0.3);  color: #22c55e; }
        .info-badge.offline { background: rgba(239,68,68,0.2);  border-color: rgba(239,68,68,0.3);  color: #ef4444; }

        /* ===== MACHINE STATUS BANNER ===== */
        .machine-status {
            border-radius: 12px;
            padding: 20px 28px;
            margin-bottom: 24px;
            display: flex;
            align-items: center;
            gap: 16px;
            border: 2px solid transparent;
            transition: all 0.4s ease;
        }

        .machine-status.st-idle     { background: linear-gradient(135deg,rgba(100,116,139,0.15),rgba(71,85,105,0.05));  border-color: rgba(100,116,139,0.4); }
        .machine-status.st-running  { background: linear-gradient(135deg,rgba(5,150,105,0.15),rgba(16,185,129,0.05));   border-color: rgba(16,185,129,0.4); }
        .machine-status.st-standby  { background: linear-gradient(135deg,rgba(202,138,4,0.15),rgba(234,179,8,0.05));    border-color: rgba(234,179,8,0.4); }
        .machine-status.st-downtime { background: linear-gradient(135deg,rgba(220,38,38,0.15),rgba(239,68,68,0.05));    border-color: rgba(239,68,68,0.4); }

        .machine-dot {
            width: 16px; height: 16px;
            border-radius: 50%;
            flex-shrink: 0;
        }

        .machine-status.st-idle     .machine-dot { background: #64748b; }
        .machine-status.st-running  .machine-dot { background: #10b981; box-shadow: 0 0 14px #10b981; animation: pulse 1.5s infinite; }
        .machine-status.st-standby  .machine-dot { background: #eab308; box-shadow: 0 0 14px #eab308; animation: pulse 1.5s infinite; }
        .machine-status.st-downtime .machine-dot { background: #ef4444; box-shadow: 0 0 14px #ef4444; animation: pulse 1.5s infinite; }

        @keyframes pulse { 0%,100%{opacity:1;transform:scale(1)} 50%{opacity:0.5;transform:scale(1.2)} }

        .machine-status-text { font-size: 22px; font-weight: 700; }
        .machine-status.st-idle     .machine-status-text { color: #94a3b8; }
        .machine-status.st-running  .machine-status-text { color: #10b981; }
        .machine-status.st-standby  .machine-status-text { color: #eab308; }
        .machine-status.st-downtime .machine-status-text { color: #ef4444; }
        .machine-status-sub { font-size: 12px; color: rgba(255,255,255,0.5); margin-top: 3px; }

        /* ===== DASHBOARD GRID ===== */
        .dashboard-grid {
            display: grid;
            grid-template-columns: 2fr 1fr;
            gap: 20px;
            margin-bottom: 20px;
        }

        .card {
            background: rgba(15,23,42,0.8);
            backdrop-filter: blur(20px);
            border: 1px solid rgba(30,58,138,0.3);
            border-radius: 12px;
            padding: 24px;
            box-shadow: 0 4px 16px rgba(0,0,0,0.3);
            transition: all 0.3s ease;
        }

        .card:hover { border-color: rgba(59,130,246,0.5); box-shadow: 0 8px 24px rgba(30,58,138,0.2); }

        .card-header {
            display: flex;
            align-items: center;
            gap: 12px;
            margin-bottom: 20px;
            padding-bottom: 16px;
            border-bottom: 1px solid rgba(30,58,138,0.3);
        }

        .card-icon {
            width: 36px; height: 36px;
            background: linear-gradient(135deg,#1e40af,#3b82f6);
            border-radius: 8px;
            display: flex; align-items: center; justify-content: center;
            font-size: 18px;
        }

        .card-title { font-size: 16px; font-weight: 600; color: #e0e7ff; text-transform: uppercase; letter-spacing: 0.5px; }

        /* ===== TIMER SECTION ===== */
        .timer-grid {
            display: grid;
            grid-template-columns: repeat(3, 1fr);
            gap: 14px;
        }

        .timer-box {
            border-radius: 10px;
            padding: 18px 14px;
            text-align: center;
        }

        .timer-box.running-box  { background: linear-gradient(135deg,rgba(5,150,105,0.2),rgba(16,185,129,0.08));  border: 2px solid rgba(16,185,129,0.3); }
        .timer-box.standby-box  { background: linear-gradient(135deg,rgba(202,138,4,0.2),rgba(234,179,8,0.08));   border: 2px solid rgba(234,179,8,0.3); }
        .timer-box.downtime-box { background: linear-gradient(135deg,rgba(220,38,38,0.2),rgba(239,68,68,0.08));   border: 2px solid rgba(239,68,68,0.3); }

        .timer-label { font-size: 11px; color: #94a3b8; text-transform: uppercase; letter-spacing: 1px; margin-bottom: 10px; }

        .timer-value {
            font-size: 34px;
            font-weight: 800;
            font-family: 'Courier New', monospace;
            line-height: 1;
        }

        .timer-box.running-box  .timer-value { color: #10b981; text-shadow: 0 0 16px rgba(16,185,129,0.3); }
        .timer-box.standby-box  .timer-value { color: #eab308; text-shadow: 0 0 16px rgba(234,179,8,0.3); }
        .timer-box.downtime-box .timer-value { color: #ef4444; text-shadow: 0 0 16px rgba(239,68,68,0.3); }

        .timer-sub { font-size: 10px; color: #64748b; margin-top: 6px; line-height: 1.3; }

        .takt-info {
            margin-top: 16px;
            padding: 12px;
            background: rgba(30,58,138,0.2);
            border-left: 3px solid #3b82f6;
            border-radius: 4px;
            font-size: 12px;
            color: #94a3b8;
            line-height: 1.5;
        }

        /* ===== QTY COUNTER ===== */
        .qty-display {
            background: linear-gradient(135deg,rgba(30,58,138,0.3),rgba(30,64,175,0.2));
            border: 2px solid rgba(59,130,246,0.3);
            border-radius: 10px;
            padding: 28px;
            text-align: center;
            margin-bottom: 14px;
        }

        .qty-label { font-size: 12px; color: #94a3b8; text-transform: uppercase; letter-spacing: 1px; margin-bottom: 14px; }

        .qty-value {
            font-size: 68px;
            font-weight: 800;
            color: #60a5fa;
            font-family: 'Courier New', monospace;
            text-shadow: 0 0 30px rgba(96,165,250,0.4);
            line-height: 1;
        }

        /* ===== OEE INDICATORS ===== */
        .oee-section { grid-column: 1 / -1; }

        .oee-indicators {
            display: grid;
            grid-template-columns: repeat(3,1fr);
            gap: 16px;
            margin-bottom: 20px;
        }

        .oee-indicator {
            background: rgba(15,23,42,0.6);
            border: 1px solid rgba(30,58,138,0.3);
            border-radius: 10px;
            padding: 20px;
            text-align: center;
            position: relative;
            transition: all 0.3s ease;
        }

        .oee-indicator::before {
            content: '';
            position: absolute;
            top: 0; left: 0; right: 0;
            height: 3px;
            border-radius: 10px 10px 0 0;
        }

        .oee-indicator.availability::before { background: linear-gradient(90deg,#dc2626,#ef4444); }
        .oee-indicator.performance::before  { background: linear-gradient(90deg,#d97706,#f59e0b); }
        .oee-indicator.quality::before      { background: linear-gradient(90deg,#059669,#10b981); }

        .oee-indicator-icon {
            width: 48px; height: 48px;
            margin: 0 auto 12px;
            border-radius: 50%;
            display: flex; align-items: center; justify-content: center;
            font-size: 24px;
        }

        .oee-indicator.availability .oee-indicator-icon { background: rgba(220,38,38,0.2); }
        .oee-indicator.performance  .oee-indicator-icon { background: rgba(217,119,6,0.2); }
        .oee-indicator.quality      .oee-indicator-icon { background: rgba(5,150,105,0.2); }

        .oee-indicator-label { font-size: 13px; color: #94a3b8; text-transform: uppercase; letter-spacing: 0.5px; margin-bottom: 8px; }

        .oee-pct {
            font-size: 34px;
            font-weight: 800;
            font-family: 'Courier New', monospace;
            margin-bottom: 4px;
        }

        .oee-indicator.availability .oee-pct { color: #ef4444; }
        .oee-indicator.performance  .oee-pct { color: #f59e0b; }
        .oee-indicator.quality      .oee-pct { color: #10b981; }

        .oee-indicator-desc { font-size: 11px; color: #64748b; line-height: 1.4; }

        /* ===== OEE CALCULATOR ===== */
        .calc-grid {
            display: grid;
            grid-template-columns: repeat(auto-fit, minmax(160px,1fr));
            gap: 14px;
            margin-bottom: 20px;
        }

        .input-group { display: flex; flex-direction: column; gap: 6px; }

        .input-group label { font-size: 11px; color: #94a3b8; font-weight: 500; text-transform: uppercase; letter-spacing: 0.5px; }

        .input-group input {
            padding: 11px 12px;
            background: rgba(30,58,138,0.15);
            border: 1px solid rgba(30,58,138,0.3);
            border-radius: 8px;
            color: #60a5fa;
            font-size: 15px;
            font-weight: 600;
            font-family: 'Courier New', monospace;
            outline: none;
            cursor: default;
        }

        .results-grid {
            display: grid;
            grid-template-columns: repeat(4,1fr);
            gap: 14px;
        }

        .result-box {
            background: rgba(30,58,138,0.2);
            border: 1px solid rgba(30,58,138,0.3);
            border-radius: 10px;
            padding: 18px;
            text-align: center;
            position: relative;
            overflow: hidden;
        }

        .result-box::before {
            content: '';
            position: absolute;
            top: 0; left: 0; right: 0;
            height: 3px;
        }

        .result-box.avail::before { background: linear-gradient(90deg,#dc2626,#ef4444); }
        .result-box.perf::before  { background: linear-gradient(90deg,#d97706,#f59e0b); }
        .result-box.qual::before  { background: linear-gradient(90deg,#059669,#10b981); }
        .result-box.oee::before   { background: linear-gradient(90deg,#1e40af,#3b82f6); }

        .result-label { font-size: 11px; color: #94a3b8; text-transform: uppercase; letter-spacing: 0.5px; margin-bottom: 8px; }
        .result-value { font-size: 30px; font-weight: 800; color: #e0e7ff; font-family: 'Courier New', monospace; }

        /* ===== OPERATOR CONTROL ===== */
        .operator-grid { display: grid; grid-template-columns: 1fr 1fr; gap: 16px; margin-top: 20px; }

        .operator-box {
            background: rgba(30,58,138,0.15);
            border: 1px solid rgba(30,58,138,0.3);
            border-radius: 10px;
            padding: 18px;
        }

        .operator-box label { display: block; font-size: 11px; color: #94a3b8; text-transform: uppercase; letter-spacing: 0.5px; margin-bottom: 10px; }

        .operator-row { display: flex; gap: 10px; align-items: center; }

        .operator-input {
            flex: 1;
            padding: 10px 12px;
            background: rgba(30,58,138,0.2);
            border: 1px solid rgba(30,58,138,0.4);
            border-radius: 8px;
            color: #e0e7ff;
            font-size: 16px;
            font-weight: 600;
            font-family: 'Courier New', monospace;
            outline: none;
        }

        .operator-input:focus { border-color: #3b82f6; }

        .control-btn {
            padding: 10px 18px;
            border: none;
            border-radius: 8px;
            font-weight: 600;
            font-size: 13px;
            cursor: pointer;
            transition: all 0.2s ease;
            display: flex; align-items: center; justify-content: center; gap: 8px;
        }

        .btn-save  { background: linear-gradient(135deg,#059669,#10b981); color: white; box-shadow: 0 4px 12px rgba(16,185,129,0.3); }
        .btn-save:hover  { transform: translateY(-2px); box-shadow: 0 6px 16px rgba(16,185,129,0.4); }

        .btn-reset { background: linear-gradient(135deg,#dc2626,#ef4444); color: white; box-shadow: 0 4px 12px rgba(239,68,68,0.3); width: 100%; margin-top: 8px; }
        .btn-reset:hover { transform: translateY(-2px); box-shadow: 0 6px 16px rgba(239,68,68,0.4); }

        .operator-note { font-size: 11px; color: #475569; margin-top: 8px; line-height: 1.5; }

        /* ===== MODAL ===== */
        .modal-overlay {
            display: none;
            position: fixed;
            top: 0; left: 0; right: 0; bottom: 0;
            background: rgba(0,0,0,0.8);
            z-index: 9999;
            animation: fadeIn 0.2s ease;
        }

        .modal-overlay.show { display: flex; align-items: center; justify-content: center; }

        @keyframes fadeIn { from{opacity:0} to{opacity:1} }

        .modal-box {
            background: #2d2d2d;
            border-radius: 12px;
            padding: 32px 28px;
            max-width: 480px;
            width: 90%;
            box-shadow: 0 24px 48px rgba(0,0,0,0.6);
            animation: slideUp 0.3s ease;
            text-align: center;
        }

        @keyframes slideUp { from{opacity:0;transform:translateY(30px) scale(0.95)} to{opacity:1;transform:translateY(0) scale(1)} }

        .modal-icon  { font-size: 48px; margin-bottom: 16px; display: block; }
        .modal-title { font-size: 22px; font-weight: 700; color: #fbbf24; margin: 0 0 14px 0; }
        .modal-message { font-size: 15px; color: #e5e5e5; line-height: 1.5; margin: 0 0 24px 0; }

        .modal-buttons { display: grid; grid-template-columns: 1fr 1fr; gap: 12px; }

        .modal-btn { padding: 13px 20px; border: none; border-radius: 8px; font-weight: 700; font-size: 15px; cursor: pointer; transition: all 0.2s ease; }
        .modal-btn-cancel  { background: #ef4444; color: white; }
        .modal-btn-cancel:hover  { background: #dc2626; transform: translateY(-2px); }
        .modal-btn-confirm { background: #22c55e; color: white; }
        .modal-btn-confirm:hover { background: #16a34a; transform: translateY(-2px); }

        /* ===== CLOCK BADGE ===== */
        .clock-badge {
            background: rgba(255,255,255,0.08);
            border: 1px solid rgba(255,255,255,0.15);
            border-radius: 8px;
            padding: 6px 14px;
            font-size: 15px;
            font-weight: 700;
            font-family: 'Courier New', monospace;
            color: #e2e8f0;
            letter-spacing: 1px;
            min-width: 100px;
            text-align: center;
        }

        /* ===== CYCLE TIME SETTING ===== */
        .cycle-setting-row {
            display: flex;
            gap: 10px;
            align-items: center;
            flex-wrap: wrap;
        }

        .cycle-input-wrap {
            display: flex;
            align-items: center;
            gap: 6px;
            background: rgba(30,58,138,0.2);
            border: 1px solid rgba(30,58,138,0.4);
            border-radius: 8px;
            padding: 6px 12px;
        }

        .cycle-input {
            background: transparent;
            border: none;
            color: #e0e7ff;
            font-size: 16px;
            font-weight: 700;
            font-family: 'Courier New', monospace;
            width: 60px;
            outline: none;
            text-align: center;
        }

        .cycle-unit {
            font-size: 11px;
            color: #64748b;
            white-space: nowrap;
        }

        .cycle-active {
            font-size: 11px;
            color: #10b981;
            margin-top: 6px;
        }

        /* ===== FOOTER ===== */
        .footer {
            text-align: center;
            padding: 24px;
            margin-top: 32px;
            border-top: 1px solid rgba(30,58,138,0.3);
            color: #64748b;
            font-size: 13px;
        }

        .footer a { color: #3b82f6; text-decoration: none; font-weight: 500; transition: color 0.3s; }
        .footer a:hover { color: #60a5fa; }

        /* ===== RESPONSIVE ===== */
        @media (max-width: 1200px) { .dashboard-grid { grid-template-columns: 1fr; } }

        @media (max-width: 768px) {
            .header-content { flex-direction: column; gap: 16px; }
            .header-info    { flex-direction: column; width: 100%; gap: 8px; }
            .info-badge     { width: 100%; text-align: center; }
            .timer-grid     { grid-template-columns: 1fr; }
            .results-grid   { grid-template-columns: 1fr 1fr; }
            .oee-indicators { grid-template-columns: 1fr; }
            .qty-value      { font-size: 48px; }
            .operator-grid  { grid-template-columns: 1fr; }
        }
    </style>
</head>
<body>

    <!-- MODAL KONFIRMASI -->
    <div class="modal-overlay" id="modalOverlay">
        <div class="modal-box">
            <div class="modal-icon" id="modalIcon">⚠️</div>
            <h2 class="modal-title" id="modalTitle">Konfirmasi Reset</h2>
            <p class="modal-message" id="modalMessage">Apakah Anda yakin?</p>
            <div class="modal-buttons">
                <button class="modal-btn modal-btn-cancel"  onclick="closeModal()">Batal</button>
                <button class="modal-btn modal-btn-confirm" id="modalConfirmBtn" onclick="confirmAction()">Ya, Reset</button>
            </div>
        </div>
    </div>

    <div class="container">

        <!-- HEADER -->
        <div class="header">
            <div class="header-content">
                <div class="header-title">
                    <div class="header-icon">⚙️</div>
                    <div>
                        <h1>OEE DASHBOARD SYSTEM</h1>
                        <div class="header-subtitle">Overall Equipment Effectiveness Monitor · v13.0</div>
                    </div>
                </div>
                <div class="header-info">
                    <div class="info-badge">🔧 v13.0 Pro</div>
                    <div class="clock-badge" id="liveClock">--:--:--</div>
                    <div class="info-badge" id="connectionStatus">📡 CHECKING...</div>
                    <a href="/login" class="info-badge">🛠️ Firmware Update</a>
                </div>
            </div>
        </div>

        <!-- MACHINE STATUS BANNER -->
        <div class="machine-status st-idle" id="machineBanner">
            <div class="machine-dot"></div>
            <div>
                <div class="machine-status-text" id="machineStatusText">⏸ IDLE</div>
                <div class="machine-status-sub" id="machineStatusSub">Tekan tombol hijau untuk mulai produksi</div>
            </div>
        </div>

        <div class="dashboard-grid">

            <!-- KARTU TIMER OPERASIONAL -->
            <div class="card">
                <div class="card-header">
                    <div class="card-icon">⏱️</div>
                    <div class="card-title">Timer Operasional</div>
                </div>
                <div class="timer-grid">
                    <div class="timer-box running-box">
                        <div class="timer-label">🟢 Operating Time</div>
                        <div class="timer-value" id="operatingTime">00:00:00</div>
                        <div class="timer-sub">Tombol Hijau (Pin 17)<br>Tidak potong OEE ✅</div>
                    </div>
                    <div class="timer-box standby-box">
                        <div class="timer-label">🟡 Standby Time</div>
                        <div class="timer-value" id="standbyTime">00:00:00</div>
                        <div class="timer-sub">Tombol Kuning (Pin 16)<br>Tidak potong OEE ✅</div>
                    </div>
                    <div class="timer-box downtime-box">
                        <div class="timer-label">🔴 Unplanned Downtime</div>
                        <div class="timer-value" id="downtimeTotal">00:00:00</div>
                        <div class="timer-sub">Tombol Merah (Pin 15)<br>Memotong Availability ⚠️</div>
                    </div>
                </div>
                <div class="takt-info">
                    🔄 <strong>Reset Shift:</strong> Tahan tombol Pin 14 selama <strong>3 detik</strong> untuk reset semua data ke 0
                </div>
            </div>

            <!-- KARTU QTY COUNTER -->
            <div class="card">
                <div class="card-header">
                    <div class="card-icon">📦</div>
                    <div class="card-title">QTY Counter</div>
                </div>
                <div class="qty-display" style="margin-bottom:0;">
                    <div class="qty-label">Actual Output (produk)</div>
                    <div class="qty-value" id="qtyDisplay">0</div>
                </div>
                <div class="takt-info">
                    ⚙️ <strong>Auto Count:</strong> Sensor proximity Pin 7 · Target: <strong id="targetDisplay">0</strong> unit · ICT: <strong id="ictDisplay">--</strong> dtk/produk
                </div>
            </div>

            <!-- OEE VISUAL INDICATORS -->
            <div class="card oee-section">
                <div class="card-header">
                    <div class="card-icon">📊</div>
                    <div class="card-title">OEE Visual Monitor</div>
                </div>
                <div class="oee-indicators">
                    <div class="oee-indicator availability">
                        <div class="oee-indicator-icon">🔴</div>
                        <div class="oee-indicator-label">Availability</div>
                        <div class="oee-pct" id="availPct">0.0%</div>
                        <div class="oee-indicator-desc">Operating / (Operating + Unplanned DT) — Standby tidak ikut</div>
                    </div>
                    <div class="oee-indicator performance">
                        <div class="oee-indicator-icon">🟡</div>
                        <div class="oee-indicator-label">Performance</div>
                        <div class="oee-pct" id="perfPct">0.0%</div>
                        <div class="oee-indicator-desc">Actual Output / Target Output (via Ideal Cycle Time)</div>
                    </div>
                    <div class="oee-indicator quality">
                        <div class="oee-indicator-icon">🟢</div>
                        <div class="oee-indicator-label">Quality</div>
                        <div class="oee-pct" id="qualPct">100.0%</div>
                        <div class="oee-indicator-desc">(Actual - Defect) / Actual Output</div>
                    </div>
                </div>
            </div>

            <!-- OEE CALCULATOR (LIVE AUTO) -->
            <div class="card oee-section">
                <div class="card-header">
                    <div class="card-icon">🧮</div>
                    <div class="card-title">OEE Calculator (Live Auto)</div>
                </div>
                <div class="calc-grid">
                    <div class="input-group">
                        <label>Operating Time (mnt)</label>
                        <input type="number" id="calcOpTime" value="0" readonly>
                    </div>
                    <div class="input-group">
                        <label>Standby Time (mnt)</label>
                        <input type="number" id="calcStandby" value="0" readonly>
                    </div>
                    <div class="input-group">
                        <label>Unplanned DT (mnt)</label>
                        <input type="number" id="calcDowntime" value="0" readonly>
                    </div>
                    <div class="input-group">
                        <label>Target Output (unit)</label>
                        <input type="number" id="calcTarget" value="0" readonly>
                    </div>
                    <div class="input-group">
                        <label>Actual Output (unit)</label>
                        <input type="number" id="calcActual" value="0" readonly>
                    </div>
                    <div class="input-group">
                        <label>Defect / Reject (unit)</label>
                        <input type="number" id="calcDefect" value="0" readonly>
                    </div>
                </div>
                <div class="results-grid">
                    <div class="result-box avail">
                        <div class="result-label">🔴 Availability</div>
                        <div class="result-value" id="availResult">0.0%</div>
                    </div>
                    <div class="result-box perf">
                        <div class="result-label">🟡 Performance</div>
                        <div class="result-value" id="perfResult">0.0%</div>
                    </div>
                    <div class="result-box qual">
                        <div class="result-label">🟢 Quality</div>
                        <div class="result-value" id="qualResult">100.0%</div>
                    </div>
                    <div class="result-box oee">
                        <div class="result-label">⭐ Overall OEE</div>
                        <div class="result-value" id="oeeResult">0.0%</div>
                    </div>
                </div>

                <!-- KONTROL OPERATOR -->
                <div class="operator-grid">
                    <div class="operator-box">
                        <label>✏️ Input Reject / Defect (oleh QC)</label>
                        <div class="operator-row">
                            <input type="number" id="defectInput" class="operator-input" min="0" value="0" placeholder="0">
                            <button class="control-btn btn-save" onclick="submitDefect()">💾 Simpan</button>
                        </div>
                        <div class="operator-note">Masukkan jumlah produk cacat/reject, lalu tekan Simpan.</div>
                    </div>
                    <div class="operator-box">
                        <label>⏱️ Ideal Cycle Time (waktu ideal / produk)</label>
                        <div class="cycle-setting-row">
                            <div class="cycle-input-wrap">
                                <input type="number" id="cycleMin" class="cycle-input" min="0" value="1" placeholder="0">
                                <span class="cycle-unit">mnt</span>
                            </div>
                            <div class="cycle-input-wrap">
                                <input type="number" id="cycleSec" class="cycle-input" min="0" max="59" value="0" placeholder="0">
                                <span class="cycle-unit">dtk</span>
                            </div>
                            <button class="control-btn btn-save" onclick="saveCycleTime()">💾 Set</button>
                        </div>
                        <div class="cycle-active" id="cycleActive">⏱ Aktif: -- dtk/produk</div>
                        <div class="operator-note">Waktu tercepat mesin buat 1 produk (dari spec mesin).</div>
                    </div>
                </div>
                <div class="operator-grid" style="margin-top:12px">
                    <div class="operator-box" style="grid-column:1/-1">
                        <label>🔄 Reset Data (Awal Shift)</label>
                        <button class="control-btn btn-reset" onclick="confirmReset()">🔄 Reset Semua Counter & Timer</button>
                        <div class="operator-note">⚠️ Atau tahan tombol fisik Pin 14 selama 3 detik. Setting Ideal Cycle Time tidak ikut direset.</div>
                    </div>
                </div>
            </div>

        </div>
        <!-- /dashboard-grid -->

        <!-- ══════════════ SHIFT HISTORY CARD (full width) ══════════════ -->
        <div class="card" style="margin-bottom:20px">
                <div class="card-header">
                    <div class="card-title">📋 Shift History</div>
                    <div class="card-subtitle">Riwayat data OEE per shift — max 50 record tersimpan di RAM</div>
                </div>
                <div style="display:flex;gap:10px;flex-wrap:wrap;margin-bottom:14px">
                    <button class="control-btn" style="background:linear-gradient(135deg,#0ea5e9,#0284c7);flex:1;min-width:140px" onclick="saveShiftManual()">💾 Simpan Shift Sekarang</button>
                    <button class="control-btn" style="background:linear-gradient(135deg,#059669,#047857);flex:1;min-width:140px" onclick="downloadHistory('csv')">📥 Download CSV</button>
                    <button class="control-btn" style="background:linear-gradient(135deg,#7c3aed,#6d28d9);flex:1;min-width:140px" onclick="downloadHistory('json')">📥 Download JSON</button>
                    <button class="control-btn" style="background:linear-gradient(135deg,#64748b,#475569);flex:1;min-width:140px" onclick="toggleHistory()">👁 Lihat History (<span id="historyCountBadge">0</span>)</button>
                </div>
                <div id="historyPanel" style="display:none">
                    <div style="overflow-x:auto;width:100%">
                        <table id="historyTable" style="width:100%;border-collapse:collapse;font-size:13px">
                            <thead>
                                <tr style="background:#1e3a5f;color:#93c5fd">
                                    <th style="padding:10px 8px;text-align:center;border:1px solid #334155;white-space:nowrap">#</th>
                                    <th style="padding:10px 8px;text-align:center;border:1px solid #334155;white-space:nowrap">Tanggal</th>
                                    <th style="padding:10px 8px;text-align:center;border:1px solid #334155;white-space:nowrap">Waktu</th>
                                    <th style="padding:10px 8px;text-align:center;border:1px solid #334155;white-space:nowrap">Op (mnt)</th>
                                    <th style="padding:10px 8px;text-align:center;border:1px solid #334155;white-space:nowrap">DT (mnt)</th>
                                    <th style="padding:10px 8px;text-align:center;border:1px solid #334155;white-space:nowrap">Target</th>
                                    <th style="padding:10px 8px;text-align:center;border:1px solid #334155;white-space:nowrap">Actual</th>
                                    <th style="padding:10px 8px;text-align:center;border:1px solid #334155;white-space:nowrap">Defect</th>
                                    <th style="padding:10px 8px;text-align:center;border:1px solid #334155;white-space:nowrap">Avail %</th>
                                    <th style="padding:10px 8px;text-align:center;border:1px solid #334155;white-space:nowrap">Perf %</th>
                                    <th style="padding:10px 8px;text-align:center;border:1px solid #334155;white-space:nowrap">Qual %</th>
                                    <th style="padding:10px 8px;text-align:center;border:1px solid #334155;white-space:nowrap">OEE %</th>
                                </tr>
                            </thead>
                            <tbody id="historyBody">
                                <tr><td colspan="12" style="text-align:center;padding:24px;color:#64748b;font-size:14px">Belum ada data history</td></tr>
                            </tbody>
                        </table>
                    </div>
                    <div style="margin-top:10px;display:flex;gap:10px;justify-content:flex-end">
                        <button class="control-btn btn-reset" style="max-width:180px;font-size:12px" onclick="confirmClearHistory()">🗑 Hapus Semua History</button>
                    </div>
                </div>

                <!-- Set RTC -->
                <div style="margin-top:14px;padding-top:14px;border-top:1px solid #1e3a5f">
                    <label style="color:#94a3b8;font-size:12px;display:block;margin-bottom:8px">🕐 Set Waktu RTC DS3231 (opsional — sync dari browser)</label>
                    <div style="display:flex;gap:8px;flex-wrap:wrap">
                        <button class="control-btn" style="background:linear-gradient(135deg,#f59e0b,#d97706);flex:1;min-width:160px" onclick="syncRTCFromBrowser()">🔄 Sync Waktu dari Browser</button>
                        <div id="rtcStatus" style="display:flex;align-items:center;font-size:12px;color:#94a3b8;padding:0 8px">RTC: menunggu data...</div>
                    </div>
                </div>
            </div>
        <!-- /history card -->

        <div class="footer">
            <p><strong>© 2026 OEE Dashboard System Pro · v13.0</strong></p>
            <p>Industrial Manufacturing Monitor | <a href="/login">🔧 Firmware Update</a></p>
        </div>

    </div>

    <script>
    let modalCallback = null;
    let isOnline = false;
    let reconnectAttempts = 0;
    const maxReconnectAttempts = 3;

    /* ===== LIVE CLOCK (dari browser/laptop) ===== */
    function updateClock() {
        const now  = new Date();
        const days = ['Minggu','Senin','Selasa','Rabu','Kamis','Jumat','Sabtu'];
        const hh   = String(now.getHours()).padStart(2,'0');
        const mm   = String(now.getMinutes()).padStart(2,'0');
        const ss   = String(now.getSeconds()).padStart(2,'0');
        document.getElementById('liveClock').textContent = days[now.getDay()] + '  ' + hh + ':' + mm + ':' + ss;
    }
    updateClock();
    setInterval(updateClock, 1000);

    /* ===== MODAL ===== */
    function showModal(title, message, icon, confirmText) {
        return new Promise((resolve) => {
            document.getElementById('modalTitle').textContent      = title;
            document.getElementById('modalMessage').textContent    = message;
            document.getElementById('modalIcon').textContent       = icon;
            document.getElementById('modalConfirmBtn').textContent = confirmText;
            document.getElementById('modalOverlay').classList.add('show');
            modalCallback = resolve;
        });
    }

    function closeModal() {
        document.getElementById('modalOverlay').classList.remove('show');
        if (modalCallback) { modalCallback(false); modalCallback = null; }
    }

    function confirmAction() {
        document.getElementById('modalOverlay').classList.remove('show');
        if (modalCallback) { modalCallback(true); modalCallback = null; }
    }

    document.getElementById('modalOverlay').addEventListener('click', function(e) {
        if (e.target === this) closeModal();
    });

    document.addEventListener('keydown', function(e) {
        if (e.key === 'Escape' && document.getElementById('modalOverlay').classList.contains('show')) closeModal();
    });

    /* ===== CONNECTION STATUS ===== */
    function updateConnectionStatus(online) {
        const el = document.getElementById('connectionStatus');
        if (online) {
            el.textContent = '🌐 CONNECTED';
            el.classList.remove('offline');
            el.classList.add('online');
            reconnectAttempts = 0;
            isOnline = true;
        } else {
            el.textContent = '🌐 DISCONNECTED';
            el.classList.remove('online');
            el.classList.add('offline');
            isOnline = false;
        }
    }

    /* ===== MAIN STATUS UPDATE ===== */
    function updateStatus() {
        fetch('/status', { method: 'GET', cache: 'no-cache' })
        .then(response => {
            if (!response.ok) throw new Error('HTTP ' + response.status);
            return response.json();
        })
        .then(data => {
            if (!isOnline) updateConnectionStatus(true);

            // --- Machine Status Banner ---
            const banner = document.getElementById('machineBanner');
            const txt    = document.getElementById('machineStatusText');
            const sub    = document.getElementById('machineStatusSub');

            const stateMap = {
                'IDLE':     { cls:'st-idle',     icon:'⏸',  label:'IDLE',             sub:'Sistem standby · Tekan tombol hijau untuk mulai produksi' },
                'RUNNING':  { cls:'st-running',  icon:'✅',  label:'RUNNING (IDEAL)',   sub:'Mesin beroperasi normal · Operating Time sedang berjalan' },
                'STANDBY':  { cls:'st-standby',  icon:'🟡', label:'STANDBY',            sub:'Istirahat / ganti material · Standby Time berjalan (tidak potong OEE)' },
                'DOWNTIME': { cls:'st-downtime', icon:'🔴', label:'DOWNTIME (ERROR)',    sub:'Mesin berhenti abnormal · Unplanned Downtime memotong Availability!' }
            };

            const s = stateMap[data.state] || stateMap['IDLE'];
            banner.className = 'machine-status ' + s.cls;
            txt.textContent  = s.icon + ' ' + s.label;
            sub.textContent  = s.sub;

            // --- Timers (hanya update jika IDLE tidak berjalan) ---
            document.getElementById('operatingTime').textContent = data.operatingTime;
            document.getElementById('standbyTime').textContent   = data.standbyTime;
            document.getElementById('downtimeTotal').textContent = data.downtimeTotal;

            // --- QTY & ICT ---
            document.getElementById('qtyDisplay').textContent     = data.actualOutput;
            document.getElementById('targetDisplay').textContent  = data.targetOutput;
            document.getElementById('ictDisplay').textContent     = data.ictSec;

            // --- OEE Visual ---
            document.getElementById('availPct').textContent = data.availability.toFixed(1) + '%';
            document.getElementById('perfPct').textContent  = data.performance.toFixed(1) + '%';
            document.getElementById('qualPct').textContent  = data.quality.toFixed(1) + '%';

            // --- Calculator (readonly, auto-filled) ---
            document.getElementById('calcOpTime').value   = data.opTimeMin;
            document.getElementById('calcStandby').value  = data.standbyMin;
            document.getElementById('calcDowntime').value = data.downTimeMin;
            document.getElementById('calcTarget').value   = data.targetOutput;
            document.getElementById('calcActual').value   = data.actualOutput;
            document.getElementById('calcDefect').value   = data.defect;

            // --- Results ---
            document.getElementById('availResult').textContent = data.availability.toFixed(1) + '%';
            document.getElementById('perfResult').textContent  = data.performance.toFixed(1) + '%';
            document.getElementById('qualResult').textContent  = data.quality.toFixed(1) + '%';
            document.getElementById('oeeResult').textContent   = data.oee.toFixed(1) + '%';

            // --- Defect input sync ---
            if (document.activeElement !== document.getElementById('defectInput')) {
                document.getElementById('defectInput').value = data.defect;
            }

            // --- Cycle time input sync (hanya jika user tidak sedang edit) ---
            const ictMs  = data.ictMs;
            const ictMin = Math.floor(ictMs / 60000);
            const ictSec = Math.round((ictMs % 60000) / 1000);
            if (document.activeElement !== document.getElementById('cycleMin') &&
                document.activeElement !== document.getElementById('cycleSec')) {
                document.getElementById('cycleMin').value = ictMin;
                document.getElementById('cycleSec').value = ictSec;
            }
            document.getElementById('cycleActive').textContent =
                '⏱ Aktif: ' + data.ictSec + ' dtk/produk  (' + ictMin + ' mnt ' + (ictSec % 60) + ' dtk)';

            // --- History count badge ---
            if (data.historyCount !== undefined) {
                document.getElementById('historyCountBadge').textContent = data.historyCount;
            }

            // --- RTC status ---
            if (data.rtcDate && data.rtcDate !== 'N/A') {
                document.getElementById('rtcStatus').textContent = '🟢 RTC: ' + data.rtcDate + ' ' + data.rtcTime;
            } else {
                document.getElementById('rtcStatus').textContent = '🔴 RTC tidak terpasang';
            }
        })
        .catch(error => {
            console.error('Connection error:', error);
            if (isOnline) {
                reconnectAttempts++;
                if (reconnectAttempts >= maxReconnectAttempts) updateConnectionStatus(false);
            }
        });
    }

    /* ===== OPERATOR ACTIONS ===== */
    async function submitDefect() {
        const val = parseInt(document.getElementById('defectInput').value) || 0;
        await fetch('/control', {
            method: 'POST',
            headers: {'Content-Type': 'application/x-www-form-urlencoded'},
            body: 'action=set_defect&value=' + val
        });
    }

    async function saveCycleTime() {
        const min    = parseInt(document.getElementById('cycleMin').value) || 0;
        const sec    = parseInt(document.getElementById('cycleSec').value) || 0;
        const totalMs = (min * 60 + sec) * 1000;
        if (totalMs < 1000) { alert('Minimal 1 detik per produk!'); return; }
        await fetch('/control', {
            method: 'POST',
            headers: {'Content-Type': 'application/x-www-form-urlencoded'},
            body: 'action=set_cycle&value=' + totalMs
        });
    }

    async function confirmReset() {
        const confirmed = await showModal(
            'Konfirmasi Reset',
            'Reset SEMUA data:\nCounter QTY, Operating Time, Standby Time, dan Unplanned Downtime akan kembali ke 0.\nLakukan HANYA saat shift baru dimulai!\n(Ideal Cycle Time tidak ikut direset)',
            '⚠️',
            'Ya, Reset'
        );
        if (confirmed) {
            await fetch('/control', {
                method: 'POST',
                headers: {'Content-Type': 'application/x-www-form-urlencoded'},
                body: 'action=reset_all'
            });
            document.getElementById('defectInput').value = 0;
        }
    }

    /* ===== HISTORY ===== */
    let historyVisible = false;
    let cachedHistory  = [];

    function toggleHistory() {
        historyVisible = !historyVisible;
        document.getElementById('historyPanel').style.display = historyVisible ? 'block' : 'none';
        fetchHistory();  // selalu refresh — supaya tanggal/waktu selalu up-to-date
    }

    async function fetchHistory() {
        try {
            const res  = await fetch('/history/json');
            const data = await res.json();
            cachedHistory = data.records || [];
            renderHistoryTable(cachedHistory);
        } catch(e) {
            console.error('Gagal fetch history:', e);
        }
    }

    function renderHistoryTable(records) {
        const tbody = document.getElementById('historyBody');
        if (!records || records.length === 0) {
            tbody.innerHTML = '<tr><td colspan="12" style="text-align:center;padding:20px;color:#64748b">Belum ada data history</td></tr>';
            return;
        }
        tbody.innerHTML = records.map((r, i) => {
            const oeeColor = r.oee >= 85 ? '#10b981' : r.oee >= 65 ? '#f59e0b' : '#ef4444';
            return `<tr style="background:${i%2===0?'#0f172a':'#1e293b'}">
                <td style="padding:10px 8px;text-align:center;border:1px solid #334155;color:#94a3b8">${r.no}</td>
                <td style="padding:10px 8px;text-align:center;border:1px solid #334155;color:#cbd5e1;white-space:nowrap">${r.date}</td>
                <td style="padding:10px 8px;text-align:center;border:1px solid #334155;color:#cbd5e1;white-space:nowrap">${r.time}</td>
                <td style="padding:10px 8px;text-align:center;border:1px solid #334155;color:#93c5fd">${r.opTimeMin}</td>
                <td style="padding:10px 8px;text-align:center;border:1px solid #334155;color:#fca5a5">${r.downTimeMin}</td>
                <td style="padding:10px 8px;text-align:center;border:1px solid #334155;color:#94a3b8">${r.target}</td>
                <td style="padding:10px 8px;text-align:center;border:1px solid #334155;color:#e2e8f0">${r.actual}</td>
                <td style="padding:10px 8px;text-align:center;border:1px solid #334155;color:#fca5a5">${r.defect}</td>
                <td style="padding:10px 8px;text-align:center;border:1px solid #334155;color:#f87171;font-weight:500">${r.availability}%</td>
                <td style="padding:10px 8px;text-align:center;border:1px solid #334155;color:#fbbf24;font-weight:500">${r.performance}%</td>
                <td style="padding:10px 8px;text-align:center;border:1px solid #334155;color:#34d399;font-weight:500">${r.quality}%</td>
                <td style="padding:10px 8px;text-align:center;border:1px solid #334155;font-weight:bold;font-size:14px;color:${oeeColor}">${r.oee}%</td>
            </tr>`;
        }).join('');
    }

    async function saveShiftManual() {
        await fetch('/control', {
            method: 'POST',
            headers: {'Content-Type': 'application/x-www-form-urlencoded'},
            body: 'action=save_shift'
        });
        fetchHistory();  // selalu refresh setelah simpan
        alert('✅ Data shift berhasil disimpan ke history!');
    }

    function downloadHistory(fmt) {
        window.location.href = '/history/' + fmt;
    }

    async function confirmClearHistory() {
        const confirmed = await showModal(
            'Hapus History',
            'Semua data history di RAM akan dihapus permanen.\nTidak bisa dikembalikan!\nPastikan sudah download CSV/JSON terlebih dahulu.',
            '🗑',
            'Ya, Hapus'
        );
        if (confirmed) {
            await fetch('/control', {
                method: 'POST',
                headers: {'Content-Type': 'application/x-www-form-urlencoded'},
                body: 'action=clear_history'
            });
            cachedHistory = [];
            renderHistoryTable([]);
            document.getElementById('historyCountBadge').textContent = '0';
        }
    }

    async function syncRTCFromBrowser() {
        const now = new Date();
        const pad = n => String(n).padStart(2,'0');
        const dt  = `${now.getFullYear()}-${pad(now.getMonth()+1)}-${pad(now.getDate())}T${pad(now.getHours())}:${pad(now.getMinutes())}:${pad(now.getSeconds())}`;
        await fetch('/control', {
            method: 'POST',
            headers: {'Content-Type': 'application/x-www-form-urlencoded'},
            body: 'action=set_rtc&value=' + encodeURIComponent(dt)
        });
        document.getElementById('rtcStatus').textContent = 'RTC diset: ' + dt.replace('T',' ');
    }

    /* ===== INIT ===== */
    updateStatus();
    setInterval(updateStatus, 1000);
    </script>

</body>
</html>
)rawliteral";
}

/* =========================================================
 * 1️⃣1️⃣  LOGIN PAGE
 * ========================================================= */
String getLoginPage() {
  return R"rawliteral(
<!DOCTYPE html>
<html lang="id">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>OEE - Login Firmware</title>
    <style>
        * { margin:0; padding:0; box-sizing:border-box; }
        body { font-family:'Segoe UI',sans-serif; background:#0a1929; color:#e0e7ff;
               display:flex; justify-content:center; align-items:center; min-height:100vh; }
        .card { background:#1e3a8a; padding:40px; border-radius:14px; width:340px;
                box-shadow:0 8px 32px rgba(0,0,0,0.5); }
        h2 { text-align:center; margin-bottom:24px; font-size:22px; color:#fff; }
        label { font-size:12px; color:rgba(255,255,255,0.6); }
        input { width:100%; padding:11px 14px; margin:6px 0 18px; border-radius:8px;
                border:1px solid rgba(255,255,255,0.15); background:#0d1b2a; color:#fff;
                font-size:15px; outline:none; }
        input:focus { border-color:#3b82f6; }
        button { width:100%; padding:12px; background:#1d4ed8; color:#fff; border:none;
                 border-radius:8px; cursor:pointer; font-size:15px; font-weight:600; }
        button:hover { background:#2563eb; }
        .back { display:block; text-align:center; margin-top:14px;
                color:rgba(255,255,255,0.4); font-size:13px; text-decoration:none; }
        .back:hover { color:#60a5fa; }
    </style>
</head>
<body>
    <div class="card">
        <h2>🔐 Firmware Update</h2>
        <form method="POST" action="/auth">
            <label>Password Admin:</label>
            <input type="password" name="password" placeholder="Masukkan password" autofocus>
            <button type="submit">Login</button>
        </form>
        <a class="back" href="/">← Kembali ke Dashboard</a>
    </div>
</body>
</html>
)rawliteral";
}

/* =========================================================
 * 1️⃣2️⃣  UPDATE FIRMWARE PAGE
 * ========================================================= */
String getUpdatePage() {
  return R"rawliteral(
<!DOCTYPE html>
<html lang="id">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>Firmware Update</title>
    <style>
        * { margin: 0; padding: 0; box-sizing: border-box; }
        body { font-family: 'Segoe UI', Tahoma, Geneva, Verdana, sans-serif; background: #0f0f0f; min-height: 100vh; padding: 20px; color: #e0e0e0; display: flex; align-items: center; justify-content: center; }
        .container { max-width: 500px; width: 100%; background: #1a1a1a; padding: 30px; border-radius: 10px; border: 1px solid #333; box-shadow: 0 8px 30px rgba(0,0,0,0.7); }
        .header { background: linear-gradient(135deg, #1e3a8a, #3b82f6); color: white; text-align: center; padding: 20px; margin-bottom: 20px; border-radius: 8px; }
        .header h1 { font-size: 1.5em; }
        .alert { padding: 12px; border-radius: 5px; margin-bottom: 15px; font-size: 0.9em; font-weight: bold; }
        .alert-warning { background: #3a3a1f; border: 1px solid #fbc02d; color: #ffeb3b; }
        .alert-success, .alert-error { display: none; }
        .alert-success { background: #1f3a1f; border: 1px solid #66bb6a; color: #4caf50; }
        .alert-error { background: #3a1f1f; border: 1px solid #ef5350; color: #ff5252; }
        .upload-section { background: #252525; padding: 20px; border-radius: 8px; margin-bottom: 15px; border: 1px solid #333; }
        .file-input-wrapper { position: relative; overflow: hidden; margin-bottom: 15px; }
        .file-input-wrapper input[type=file] { position: absolute; left: -9999px; }
        .file-input-label { display: block; padding: 12px; background: #3b82f6; color: white; text-align: center; border-radius: 5px; cursor: pointer; transition: background 0.3s; font-weight: bold; }
        .file-input-label:hover { background: #2563eb; }
        .file-name { text-align: center; padding: 10px; background: #1a1a1a; border-radius: 5px; margin-bottom: 15px; color: #999; font-size: 0.9em; border: 1px solid #333; }
        .update-btn { width: 100%; padding: 12px; background: #4caf50; color: white; border: none; border-radius: 5px; font-size: 1em; font-weight: bold; cursor: pointer; transition: background 0.3s; }
        .update-btn:hover:not(:disabled) { background: #45a049; transform: translateY(-1px); box-shadow: 0 2px 8px rgba(76,175,80,0.4); }
        .update-btn:disabled { background: #555; cursor: not-allowed; opacity: 0.6; }
        .progress-container { display: none; margin-top: 15px; }
        .progress-bar-wrapper { width: 100%; height: 25px; background: #1a1a1a; border-radius: 12px; overflow: hidden; border: 1px solid #333; margin-bottom: 8px; }
        .progress-bar { height: 100%; background: linear-gradient(90deg, #3b82f6, #60a5fa); width: 0%; transition: width 0.3s; display: flex; align-items: center; justify-content: center; color: white; font-weight: bold; font-size: 0.85em; }
        .progress-text { text-align: center; color: #60a5fa; font-size: 0.85em; }
        .back-btn { display: block; width: 100%; padding: 10px; background: #333; color: white; text-align: center; text-decoration: none; border-radius: 5px; transition: background 0.3s; margin-top: 15px; }
        .back-btn:hover { background: #444; }
        @keyframes spin { to { transform: rotate(360deg); } }
        .spinner { display: none; border: 3px solid #333; border-top: 3px solid #3b82f6; border-radius: 50%; width: 25px; height: 25px; animation: spin 1s linear infinite; margin: 10px auto; }
    </style>
</head>
<body>
    <div class="container">
        <div class="header"><h1>⚙️ Firmware Update</h1></div>
        <div class="alert alert-warning">⚠️ Jangan matikan perangkat saat proses update!</div>
        <div class="alert alert-success" id="successAlert">✅ Update berhasil! Perangkat akan restart.</div>
        <div class="alert alert-error"   id="errorAlert">❌ <span id="errorMessage">Terjadi kesalahan.</span></div>
        <div class="upload-section">
            <div class="file-input-wrapper">
                <input type="file" id="firmwareFile" accept=".bin">
                <label for="firmwareFile" class="file-input-label">📎 Pilih File Firmware (.bin)</label>
            </div>
            <div class="file-name" id="fileName">Belum ada file dipilih</div>
            <button class="update-btn" id="updateBtn" disabled>🚀 Update Firmware</button>
            <div class="progress-container" id="progressContainer">
                <div class="progress-bar-wrapper"><div class="progress-bar" id="progressBar">0%</div></div>
                <div class="progress-text" id="progressText">Memulai update...</div>
            </div>
            <div class="spinner" id="spinner"></div>
        </div>
        <a href="/" class="back-btn">Kembali ke Dashboard</a>
    </div>
    <script>
        let selectedFile = null;
        const fileInput  = document.getElementById('firmwareFile');
        const updateBtn  = document.getElementById('updateBtn');
        const fileNameEl = document.getElementById('fileName');

        fileInput.addEventListener('change', function() {
            if (fileInput.files && fileInput.files[0]) {
                selectedFile = fileInput.files[0];
                fileNameEl.textContent = selectedFile.name;
                updateBtn.disabled = false;
            } else {
                selectedFile = null;
                fileNameEl.textContent = 'Belum ada file dipilih';
                updateBtn.disabled = true;
            }
        });

        updateBtn.addEventListener('click', function() {
            if (!selectedFile) return;
            const progressContainer = document.getElementById('progressContainer');
            const progressBar  = document.getElementById('progressBar');
            const progressText = document.getElementById('progressText');
            const spinner      = document.getElementById('spinner');
            const errorAlert   = document.getElementById('errorAlert');
            const successAlert = document.getElementById('successAlert');
            updateBtn.disabled = true;
            progressContainer.style.display = 'block';
            spinner.style.display = 'block';
            errorAlert.style.display   = 'none';
            successAlert.style.display = 'none';
            const formData = new FormData();
            formData.append('firmware', selectedFile);
            const xhr = new XMLHttpRequest();
            xhr.upload.addEventListener('progress', function(e) {
                if (e.lengthComputable) {
                    const pct = Math.round((e.loaded / e.total) * 100);
                    progressBar.style.width = pct + '%';
                    progressBar.textContent = pct + '%';
                    progressText.textContent = 'Mengunggah: ' + pct + '%';
                }
            });
            xhr.addEventListener('load', function() {
                spinner.style.display = 'none';
                if (xhr.status === 200) {
                    progressBar.style.width = '100%';
                    progressBar.textContent = '100%';
                    progressText.textContent = 'Update berhasil!';
                    successAlert.style.display = 'block';
                    setTimeout(() => { window.location.href = '/'; }, 5000);
                } else {
                    errorAlert.style.display = 'block';
                    document.getElementById('errorMessage').textContent = 'Error: ' + xhr.status + ' ' + xhr.statusText;
                    updateBtn.disabled = false;
                    progressContainer.style.display = 'none';
                }
            });
            xhr.addEventListener('error', function() {
                spinner.style.display = 'none';
                errorAlert.style.display = 'block';
                document.getElementById('errorMessage').textContent = 'Koneksi gagal! Periksa jaringan.';
                updateBtn.disabled = false;
                progressContainer.style.display = 'none';
            });
            xhr.open('POST', '/update');
            xhr.send(formData);
        });
    </script>
</body>
</html>
)rawliteral";
}

/* =========================================================
 * 1️⃣3️⃣  SETUP PROGRAM
 * ========================================================= */
void setup() {
  Serial.begin(115200);
  { unsigned long t = millis(); while (millis() - t < 300) {} }

  // ── Init I2C & LCD — persis urutan v9 yang proven jalan ──
  Wire.begin(SDA_PIN, SCL_PIN);
  // TIDAK pakai Wire.setClock() — ini yang bikin LCD blank di ESP32-S3
  lcd.init();
  lcd.backlight();
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print("  OEE PRO v16.0 ");
  lcd.setCursor(0, 1); lcd.print("  Starting...   ");

  // ── Init RTC DS3231 ──────────────────────────────────────
  if (rtc.begin()) {
    rtcAvailable = true;
    DateTime now = rtc.now();
    if (rtc.lostPower() || now.year() <= 2000) {
      rtcAvailable = false;
      Serial.println("RTC: waktu invalid, pakai fallback");
    } else {
      Serial.printf("RTC OK: %04d-%02d-%02d %02d:%02d:%02d\n",
        now.year(), now.month(), now.day(), now.hour(), now.minute(), now.second());
    }
  } else {
    rtcAvailable = false;
    Serial.println("RTC tidak ditemukan");
  }

  // ── NVS load ─────────────────────────────────────────────
  loadFromEEPROM();

  // ── Pin init ─────────────────────────────────────────────
  pinMode(SENSOR_QTY,    INPUT_PULLUP);
  pinMode(BUTTON_RESET,  INPUT_PULLUP);
  pinMode(BUTTON_RED,    INPUT_PULLUP);
  pinMode(BUTTON_YELLOW, INPUT_PULLUP);
  pinMode(BUTTON_GREEN,  INPUT_PULLUP);
  pinMode(LED_RED,    OUTPUT);
  pinMode(LED_YELLOW, OUTPUT);
  pinMode(LED_GREEN,  OUTPUT);
  pinMode(BUZZER,     OUTPUT);
  pinMode(LED_WIFI,   OUTPUT);
  digitalWrite(LED_RED,    LOW);
  digitalWrite(LED_YELLOW, LOW);
  digitalWrite(LED_GREEN,  LOW);
  digitalWrite(BUZZER,     LOW);
  digitalWrite(LED_WIFI,   LOW);

  // ── LCD sudah siap — tampilkan status awal SEBELUM WiFi ──
  // WiFi.softAP() blocking beberapa detik, LCD harus update dulu
  lastStateChangeMillis = millis();
  updateLCDDisplay();
  beep(1, 80);

  // ── WiFi AP ──────────────────────────────────────────────
  WiFi.mode(WIFI_AP);
  WiFi.softAP(ap_ssid, ap_password);
  IPAddress local_ip(192, 168, 4, 1);
  IPAddress subnet(255, 255, 255, 0);
  WiFi.softAPConfig(local_ip, local_ip, subnet);
  Serial.print("AP IP: "); Serial.println(WiFi.softAPIP());

  // ── Web Server ───────────────────────────────────────────
  dnsServer.start(DNS_PORT, "*", WiFi.softAPIP());

  server.on("/",              HTTP_GET,  handleRoot);
  server.on("/login",         HTTP_GET,  handleLoginPage);
  server.on("/auth",          HTTP_POST, handleAuth);
  server.on("/update",        HTTP_GET,  handleUpdatePage);
  server.on("/status",        HTTP_GET,  handleStatus);
  server.on("/control",       HTTP_POST, handleControl);
  server.on("/history/csv",   HTTP_GET,  handleHistoryCSV);
  server.on("/history/json",  HTTP_GET,  handleHistoryJSON);
  server.onNotFound([]() {
    server.sendHeader("Location", "/", true);
    server.send(302, "text/plain", "");
  });

  // OTA Firmware Update
  server.on("/update", HTTP_POST, []() {
    server.sendHeader("Connection", "close");
    server.send(200, "text/plain", Update.hasError() ? "Update Gagal!" : "Update Sukses! Rebooting...");
    delay(1000);
    ESP.restart();
  }, []() {
    HTTPUpload& upload = server.upload();
    if (upload.status == UPLOAD_FILE_START) {
      if (!Update.begin(UPDATE_SIZE_UNKNOWN)) Update.printError(Serial);
    } else if (upload.status == UPLOAD_FILE_WRITE) {
      if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) Update.printError(Serial);
    } else if (upload.status == UPLOAD_FILE_END) {
      if (Update.end(true)) Serial.printf("Update Sukses: %u bytes\n", upload.totalSize);
    }
  });

  server.begin();
  beep(1, 100);
  Serial.println("OEE System v16.0 Ready!");
}

/* =========================================================
 * 1️⃣4️⃣  LOOP PROGRAM
 * ========================================================= */
void loop() {
  dnsServer.processNextRequest();
  server.handleClient();
  handleColorButtons();
  handleResetButton();
  handleSensorQty();
  handleEEPROMSave();
  handleBuzzer();
  handleWifiLed();
  handleLCDRefresh();
}

/* =========================================================
 * 1️⃣5️⃣  HANDLER TOMBOL WARNA (Merah / Kuning / Hijau)
 * ========================================================= */
void handleColorButtons() {
  for (int i = 0; i < 3; i++) {
    bool reading = digitalRead(colorButtons[i].pin);
    // Trigger langsung saat falling edge (HIGH → LOW) tanpa debounce delay
    // Tombol fisik dengan pullup sudah cukup stabil
    if (reading == LOW && colorButtons[i].lastState == HIGH) {
      setState(colorButtons[i].stateToSet);
    }
    colorButtons[i].lastState = reading;
  }
}

/* =========================================================
 * 1️⃣6️⃣  HANDLER TOMBOL RESET (Tahan 3 Detik)
 * ========================================================= */
void handleResetButton() {
  unsigned long now      = millis();
  bool          reading  = digitalRead(BUTTON_RESET);

  // Debounce
  if (reading != lastResetState) {
    lastDebounceReset = now;
  }

  if ((now - lastDebounceReset) > DEBOUNCE_DELAY) {
    if (reading == LOW) {
      // Tombol sedang ditekan
      if (!resetButtonHeld) {
        // Baru ditekan - mulai hitung durasi
        resetButtonHeld   = true;
        resetExecuted     = false;
        resetPressStartMs = now;

        // Tampilkan notifikasi di LCD
        lcd.clear();
        lcd.setCursor(0, 0); lcd.print("  TAHAN 3 DETIK ");
        lcd.setCursor(0, 1); lcd.print("  UNTUK RESET!  ");

      } else if (!resetExecuted && (now - resetPressStartMs >= RESET_HOLD_MS)) {
        // Sudah ditahan 3 detik -> 1x beep panjang konfirmasi lalu eksekusi reset
        beep(1, 400);
        doReset();
        resetExecuted = true;
      }
    } else {
      // Tombol dilepas
      if (resetButtonHeld && !resetExecuted) {
        // Dilepas sebelum 3 detik -> batalkan, kembalikan LCD
        updateLCDDisplay();
      }
      resetButtonHeld = false;
      resetExecuted   = false;
    }
  }

  lastResetState = reading;
}

/* =========================================================
 * 1️⃣7️⃣  HANDLER SENSOR QTY (Pin 7)
 * ========================================================= */
void handleSensorQty() {
  unsigned long now     = millis();
  bool          reading = digitalRead(SENSOR_QTY);

  // Trigger saat rising edge (LOW -> HIGH atau falling edge tergantung sensor)
  // Diasumsikan aktif LOW: produk terdeteksi saat LOW
  if (reading == LOW && lastQtyState == HIGH) {
    if ((now - lastDebounceQty) > DEBOUNCE_DELAY) {
      lastDebounceQty = now;
      if (actualOutput < MAX_COUNTER) {
        actualOutput++;
        needEEPROMSave   = true;
        lastEEPROMSaveMs = now;
        updateLCDDisplay();
        Serial.printf("QTY: %lu\n", actualOutput);
      }
    }
  }
  lastQtyState = reading;
}

/* =========================================================
 * 1️⃣8️⃣  STATE MACHINE
 * ========================================================= */
void setState(MachineState newState) {
  if (newState == currentState) return;

  unsigned long now     = millis();
  unsigned long elapsed = now - lastStateChangeMillis;

  // Akumulasi waktu state sebelumnya
  switch (currentState) {
    case STATE_RUNNING:  operatingTime += elapsed; break;
    case STATE_STANDBY:  standbyTime   += elapsed; break;
    case STATE_DOWNTIME: downtimeTotal += elapsed; break;
    default: break;
  }

  currentState          = newState;
  lastStateChangeMillis = now;

  updateLEDs();
  updateLCDDisplay();

  // 1x beep pendek setiap state berubah
  beep(1, 80);

  // Jadwalkan NVS save 10 detik setelah state change terakhir
  needEEPROMSave   = true;
  lastEEPROMSaveMs = now;

  const char* stateNames[] = {"IDLE", "RUNNING", "STANDBY", "DOWNTIME"};
  Serial.printf("State -> %s\n", stateNames[newState]);
}

/* =========================================================
 * BUZZER — Non-blocking multi-beep handler
 * Panggil beep(n) untuk antri n beep, handleBuzzer() di loop()
 * ========================================================= */
/* =========================================================
 * RTC HELPERS
 * ========================================================= */
String getRTCDateStr() {
  if (rtcAvailable) {
    DateTime now = rtc.now();
    char buf[12];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d", now.year(), now.month(), now.day());
    return String(buf);
  }
  return String(fallbackDate);
}

String getRTCTimeStr() {
  if (rtcAvailable) {
    DateTime now = rtc.now();
    char buf[9];
    snprintf(buf, sizeof(buf), "%02d:%02d:%02d", now.hour(), now.minute(), now.second());
    return String(buf);
  }
  return String(fallbackTime);
}

/* =========================================================
 * SAVE SHIFT TO HISTORY
 * Menghitung ulang OEE dari akumulator saat ini lalu menyimpan ke historyLog[]
 * ========================================================= */
void saveShiftToHistory() {
  // Skip jika tidak ada data bermakna
  if (operatingTime == 0 && downtimeTotal == 0 && actualOutput == 0) return;
  // Skip jika history penuh (wrap oldest — FIFO)
  if (historyCount >= MAX_HISTORY_RECORDS) {
    // Geser semua record satu posisi ke depan (hapus yang terlama)
    for (uint8_t i = 0; i < MAX_HISTORY_RECORDS - 1; i++) {
      historyLog[i] = historyLog[i + 1];
    }
    historyCount = MAX_HISTORY_RECORDS - 1;
  }

  // Hitung OEE saat ini
  float opMin   = operatingTime  / 60000.0f;
  float sbMin   = standbyTime    / 60000.0f;
  float dtMin   = downtimeTotal  / 60000.0f;
  unsigned long oeeBase = operatingTime + downtimeTotal;
  float avail   = (oeeBase > 0) ? (float)operatingTime / (float)oeeBase * 100.0f : 0.0f;
  float targetF = (idealCycleTimeMs > 0) ? (float)operatingTime / (float)idealCycleTimeMs : 0.0f;
  unsigned long tgt = (unsigned long)targetF;
  float perf    = (targetF > 0.0f) ? (float)actualOutput / targetF * 100.0f : 0.0f;
  unsigned long good = (actualOutput > defectCount) ? (actualOutput - defectCount) : 0;
  float qual    = (actualOutput > 0) ? (float)good / (float)actualOutput * 100.0f : 0.0f;
  float oee     = (avail / 100.0f) * (perf / 100.0f) * (qual / 100.0f) * 100.0f;

  ShiftRecord& r = historyLog[historyCount];
  memset(&r, 0, sizeof(ShiftRecord));  // bersihkan garbage sebelum isi
  strncpy(r.dateStr, getRTCDateStr().c_str(), sizeof(r.dateStr) - 1);
  r.dateStr[sizeof(r.dateStr) - 1] = '\0';
  strncpy(r.timeStr, getRTCTimeStr().c_str(), sizeof(r.timeStr) - 1);
  r.timeStr[sizeof(r.timeStr) - 1] = '\0';
  r.opTimeMin   = opMin;
  r.standbyMin  = sbMin;
  r.downTimeMin = dtMin;
  r.target      = tgt;
  r.actual      = actualOutput;
  r.defect      = defectCount;
  r.availability = avail;
  r.performance  = perf;
  r.quality      = qual;
  r.oee          = oee;

  historyCount++;
  Serial.printf("History disimpan [%d/%d]: %s %s OEE=%.1f%%\n",
    historyCount, MAX_HISTORY_RECORDS, r.dateStr, r.timeStr, oee);
}

/* =========================================================
 * /history/csv  — Download history sebagai file CSV
 * ========================================================= */
void handleHistoryCSV() {
  String csv = "No,Tanggal,Waktu,OpTime(mnt),Standby(mnt),Downtime(mnt),"
               "Target,Actual,Defect,Availability(%),Performance(%),Quality(%),OEE(%)\r\n";
  for (uint8_t i = 0; i < historyCount; i++) {
    ShiftRecord& r = historyLog[i];
    csv += String(i + 1)         + ",";
    csv += String(r.dateStr)     + ",";
    csv += String(r.timeStr)     + ",";
    csv += String(r.opTimeMin,   2) + ",";
    csv += String(r.standbyMin,  2) + ",";
    csv += String(r.downTimeMin, 2) + ",";
    csv += String(r.target)      + ",";
    csv += String(r.actual)      + ",";
    csv += String(r.defect)      + ",";
    csv += String(r.availability,1) + ",";
    csv += String(r.performance, 1) + ",";
    csv += String(r.quality,     1) + ",";
    csv += String(r.oee,         1) + "\r\n";
  }
  server.sendHeader("Content-Disposition", "attachment; filename=\"OEE_History.csv\"");
  server.send(200, "text/csv", csv);
}

/* =========================================================
 * /history/json — Download history sebagai JSON
 * ========================================================= */
void handleHistoryJSON() {
  String json = "{\"records\":[";
  for (uint8_t i = 0; i < historyCount; i++) {
    ShiftRecord& r = historyLog[i];
    if (i > 0) json += ",";
    json += "{";
    json += "\"no\":"           + String(i + 1)             + ",";
    json += "\"date\":\""       + String(r.dateStr)         + "\",";
    json += "\"time\":\""       + String(r.timeStr)         + "\",";
    json += "\"opTimeMin\":"    + String(r.opTimeMin,   2)  + ",";
    json += "\"standbyMin\":"   + String(r.standbyMin,  2)  + ",";
    json += "\"downTimeMin\":"  + String(r.downTimeMin, 2)  + ",";
    json += "\"target\":"       + String(r.target)          + ",";
    json += "\"actual\":"       + String(r.actual)          + ",";
    json += "\"defect\":"       + String(r.defect)          + ",";
    json += "\"availability\":" + String(r.availability, 1) + ",";
    json += "\"performance\":"  + String(r.performance,  1) + ",";
    json += "\"quality\":"      + String(r.quality,      1) + ",";
    json += "\"oee\":"          + String(r.oee,          1);
    json += "}";
  }
  json += "],\"total\":" + String(historyCount) + "}";
  server.sendHeader("Content-Disposition", "attachment; filename=\"OEE_History.json\"");
  server.send(200, "application/json", json);
}

void beep(uint8_t count, unsigned long duration, unsigned long gap) {
  if (count == 0) return;
  beepQueue    = count;
  beepDuration = duration;
  beepGap      = gap;
  // Mulai beep pertama langsung
  digitalWrite(BUZZER, HIGH);
  buzzerActive  = true;
  buzzerOffMs   = millis() + duration;
  beepQueue--;
}

void handleBuzzer() {
  if (!buzzerActive && beepQueue == 0) return;
  unsigned long now = millis();

  if (buzzerActive) {
    // Cek apakah sudah waktunya mati
    if (now >= buzzerOffMs) {
      digitalWrite(BUZZER, LOW);
      buzzerActive = false;
      if (beepQueue > 0) {
        // Ada beep berikutnya — jadwalkan setelah gap
        beepNextMs = now + beepGap;
      }
    }
  } else if (beepQueue > 0) {
    // Tunggu gap, lalu mulai beep berikutnya
    if (now >= beepNextMs) {
      digitalWrite(BUZZER, HIGH);
      buzzerActive = true;
      buzzerOffMs  = now + beepDuration;
      beepQueue--;
    }
  }
}

/* =========================================================
 * LED WIFI — Non-blocking blink / solid handler
 * softAPgetStationNum() hanya dipanggil tiap 500ms (bukan tiap loop)
 * agar tidak memblok sensor QTY dan tombol.
 * ========================================================= */
void handleWifiLed() {
  unsigned long now = millis();

  // softAPgetStationNum bisa blocking — cek max tiap 2 detik
  if (now - lastClientCheckMs >= 5000UL) {  // cek tiap 5 detik
    lastClientCheckMs = now;
    cachedClientCount = WiFi.softAPgetStationNum();
  }

  if (cachedClientCount > 0) {
    // Ada client → nyala solid
    digitalWrite(LED_WIFI, HIGH);
    wifiLedState    = true;
    lastWifiBlinkMs = now;
  } else {
    // Belum ada client → kedip lambat 500ms
    if (now - lastWifiBlinkMs >= 500) {
      lastWifiBlinkMs = now;
      wifiLedState    = !wifiLedState;
      digitalWrite(LED_WIFI, wifiLedState ? HIGH : LOW);
    }
  }
}

void updateLEDs() {
  digitalWrite(LED_RED,    currentState == STATE_DOWNTIME ? HIGH : LOW);
  digitalWrite(LED_YELLOW, currentState == STATE_STANDBY  ? HIGH : LOW);
  digitalWrite(LED_GREEN,  currentState == STATE_RUNNING  ? HIGH : LOW);
}

/* =========================================================
 * 1️⃣9️⃣  RESET SEMUA DATA
 * ========================================================= */
void doReset() {
  unsigned long now = millis();

  // Flush akumulasi waktu state yang sedang berjalan sebelum reset
  unsigned long elapsed = now - lastStateChangeMillis;
  switch (currentState) {
    case STATE_RUNNING:  operatingTime += elapsed; break;
    case STATE_STANDBY:  standbyTime   += elapsed; break;
    case STATE_DOWNTIME: downtimeTotal += elapsed; break;
    default: break;
  }

  // Simpan data shift ke history sebelum di-reset (otomatis)
  saveShiftToHistory();

  // Reset semua
  actualOutput          = 0;
  defectCount           = 0;
  operatingTime         = 0;
  standbyTime           = 0;
  downtimeTotal         = 0;
  lastStateChangeMillis = now;

  // Kembali ke IDLE setelah reset
  currentState = STATE_IDLE;
  updateLEDs();
  saveToEEPROM();

  // 3x beep pendek = reset berhasil
  beep(3, 80, 100);

  // Tampilkan konfirmasi di LCD — non-blocking
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print("  DATA DIRESET! ");
  lcd.setCursor(0, 1); lcd.print(" SHIFT BARU OK  ");
  // Tahan pesan 1.5 detik via millis, lalu update normal
  { unsigned long t = millis(); while (millis() - t < 1500) { server.handleClient(); dnsServer.processNextRequest(); } }
  updateLCDDisplay();
  Serial.println("=== RESET ALL - SHIFT BARU ===");
}

/* =========================================================
 * 2️⃣0️⃣  EEPROM HANDLER (Asinkron 2 Detik)
 * ========================================================= */
void loadFromEEPROM() {
  prefs.begin(NVS_NAMESPACE, true);  // buka read-only

  actualOutput     = prefs.getULong("output",    0);
  operatingTime    = prefs.getULong("optime",    0);
  downtimeTotal    = prefs.getULong("downtime",  0);
  defectCount      = prefs.getULong("defect",    0);
  standbyTime      = prefs.getULong("standby",   0);
  idealCycleTimeMs = prefs.getULong("cycletime", 60000UL);

  // Load fallback timestamp
  String fd = prefs.getString("fbdate", "N/A");
  String ft = prefs.getString("fbtime", "N/A");
  prefs.end();

  if (fd.length() > 4 && fd[0] >= '1' && fd[4] == '-') {
    strncpy(fallbackDate, fd.c_str(), sizeof(fallbackDate) - 1);
    strncpy(fallbackTime, ft.c_str(), sizeof(fallbackTime) - 1);
    Serial.printf("Timestamp loaded from NVS: %s %s\n", fallbackDate, fallbackTime);
  } else {
    Serial.println("Timestamp NVS kosong/invalid, pakai N/A");
  }

  // Sanity check: cegah nilai korup
  if (actualOutput     > MAX_COUNTER)     actualOutput     = 0;
  if (operatingTime    > 86400000UL * 30) operatingTime    = 0;
  if (downtimeTotal    > 86400000UL * 30) downtimeTotal    = 0;
  if (standbyTime      > 86400000UL * 30) standbyTime      = 0;
  if (defectCount      > MAX_COUNTER)     defectCount      = 0;
  if (idealCycleTimeMs < 1000UL || idealCycleTimeMs > 3600000UL) idealCycleTimeMs = 60000UL;

  Serial.printf("NVS loaded: out=%lu, op=%lu, sb=%lu, dt=%lu, def=%lu, ict=%lu ms\n",
    actualOutput, operatingTime, standbyTime, downtimeTotal, defectCount, idealCycleTimeMs);
}

void handleEEPROMSave() {
  if (!needEEPROMSave) return;
  if (millis() - lastEEPROMSaveMs < EEPROM_SAVE_DELAY) return;
  saveToEEPROM();
}

void saveToEEPROM() {
  // Hanya simpan data produksi — fbdate/fbtime disimpan terpisah saat set_rtc
  prefs.begin(NVS_NAMESPACE, false);
  prefs.putULong("output",    actualOutput);
  prefs.putULong("optime",    operatingTime);
  prefs.putULong("downtime",  downtimeTotal);
  prefs.putULong("defect",    defectCount);
  prefs.putULong("standby",   standbyTime);
  prefs.putULong("cycletime", idealCycleTimeMs);
  prefs.end();
  needEEPROMSave = false;
  Serial.println("NVS saved.");
}

/* =========================================================
 * 2️⃣1️⃣  LCD DISPLAY
 * ========================================================= */
void updateLCDDisplay() {
  char buf[17];
  // Baris 0: QTY
  snprintf(buf, sizeof(buf), "QTY:%-7lu     ", actualOutput);
  lcd.setCursor(0, 0);
  lcd.print(buf);
  // Baris 1: STATUS
  lcd.setCursor(0, 1);
  switch (currentState) {
    case STATE_RUNNING:  lcd.print("STATUS: RUNNING "); break;
    case STATE_STANDBY:  lcd.print("STATUS: STANDBY "); break;
    case STATE_DOWNTIME: lcd.print("STATUS:DOWNTIME "); break;
    default:             lcd.print("STATUS:  IDLE   "); break;
  }
}

void handleLCDRefresh() {
  // Refresh penuh (QTY + STATUS) tiap 1 detik — tanpa lcd.clear() = tidak flicker
  // Skip saat tombol reset ditekan (LCD sedang tampil pesan TAHAN 3 DETIK)
  if (resetButtonHeld) return;
  unsigned long now = millis();
  if (now - lastLcdRefreshMs < 1000UL) return;
  lastLcdRefreshMs = now;
  updateLCDDisplay();
}

/* =========================================================
 * 2️⃣2️⃣  HELPER FUNCTIONS
 * ========================================================= */
String formatDuration(unsigned long ms) {
  unsigned long s = ms / 1000;
  unsigned long m = s / 60;
  unsigned long h = m / 60;
  char buf[9];
  sprintf(buf, "%02lu:%02lu:%02lu", h, m % 60, s % 60);
  return String(buf);
}

/* =========================================================
 * 2️⃣3️⃣  WEB SERVER HANDLERS
 * ========================================================= */
// HTML di-cache saat pertama kali dipanggil — tidak generate ulang tiap request
static String cachedWebPage;
static String cachedLoginPage;

void handleRoot() {
  if (cachedWebPage.isEmpty()) cachedWebPage = getWebPage();
  server.send(200, "text/html", cachedWebPage);
}
void handleLoginPage() {
  if (cachedLoginPage.isEmpty()) cachedLoginPage = getLoginPage();
  server.send(200, "text/html", cachedLoginPage);
}

void handleAuth() {
  if (server.arg("password") == loginPassword) {
    isAuthenticated = true;
    server.sendHeader("Location", "/update", true);
    server.send(302, "text/plain", "");
  } else {
    server.send(401, "text/html",
      "<h2 style='font-family:sans-serif;color:red;padding:20px'>Password salah! <a href='/login'>Coba lagi</a></h2>");
  }
}

void handleUpdatePage() {
  if (!isAuthenticated) {
    server.sendHeader("Location", "/login", true);
    server.send(302, "text/plain", "");
    return;
  }
  server.send(200, "text/html", getUpdatePage());
}

/* /status - JSON response untuk dashboard (polling tiap 1 detik) */
void handleStatus() {
  unsigned long now     = millis();
  unsigned long elapsed = now - lastStateChangeMillis;

  // ── FLUSH elapsed ke akumulator sementara ────────────────────────────────
  // Tidak mengubah variabel global — hanya snapshot untuk kalkulasi ini.
  // Dengan cara ini nilai A/P/Q stabil dan tidak goyang akibat jitter millis().
  unsigned long liveOpTime   = operatingTime;
  unsigned long liveStandby  = standbyTime;
  unsigned long liveDowntime = downtimeTotal;

  switch (currentState) {
    case STATE_RUNNING:  liveOpTime   += elapsed; break;
    case STATE_STANDBY:  liveStandby  += elapsed; break;
    case STATE_DOWNTIME: liveDowntime += elapsed; break;
    default: break;
  }

  // ── AVAILABILITY ──────────────────────────────────────────────────────────
  // Rumus standar OEE:
  //   Availability = Operating Time / (Operating Time + Unplanned Downtime)
  // Standby (Planned Downtime) TIDAK masuk ke pembagi — tidak mempengaruhi Availability.
  unsigned long oeeBase = liveOpTime + liveDowntime;
  float availability = (oeeBase > 0)
                       ? (float)liveOpTime / (float)oeeBase * 100.0f
                       : 0.0f;

  // ── PERFORMANCE ───────────────────────────────────────────────────────────
  // Target Output = Operating Time / Ideal Cycle Time  (float agar presisi penuh)
  // Performance   = Actual Output / Target Output * 100%
  float liveTargetF = (idealCycleTimeMs > 0)
                      ? (float)liveOpTime / (float)idealCycleTimeMs
                      : 0.0f;
  unsigned long liveTarget = (unsigned long)liveTargetF;
  float performance = (liveTargetF > 0.0f)
                      ? (float)actualOutput / liveTargetF * 100.0f
                      : 0.0f;

  // ── QUALITY ───────────────────────────────────────────────────────────────
  // Quality = (Actual Output - Defect) / Actual Output * 100%
  // Default 0% jika belum ada produk (bukan 100%)
  unsigned long goodOut = (actualOutput > defectCount) ? (actualOutput - defectCount) : 0;
  float quality = (actualOutput > 0)
                  ? (float)goodOut / (float)actualOutput * 100.0f
                  : 0.0f;

  // ── OEE ───────────────────────────────────────────────────────────────────
  float oee = (availability / 100.0f) * (performance / 100.0f) * (quality / 100.0f) * 100.0f;

  // Konversi ms -> menit (1 desimal) untuk kalkulator
  float opTimeMin   = liveOpTime   / 60000.0f;
  float standbyMin  = liveStandby  / 60000.0f;
  float downTimeMin = liveDowntime / 60000.0f;
  float ictSec      = idealCycleTimeMs / 1000.0f;

  // State string
  const char* stateStr = "IDLE";
  switch (currentState) {
    case STATE_RUNNING:  stateStr = "RUNNING";  break;
    case STATE_STANDBY:  stateStr = "STANDBY";  break;
    case STATE_DOWNTIME: stateStr = "DOWNTIME"; break;
    default: break;
  }

  String json = "{";
  json += "\"state\":\""         + String(stateStr)             + "\",";
  json += "\"operatingTime\":\"" + formatDuration(liveOpTime)   + "\",";
  json += "\"standbyTime\":\""   + formatDuration(liveStandby)  + "\",";
  json += "\"downtimeTotal\":\"" + formatDuration(liveDowntime) + "\",";
  json += "\"actualOutput\":"    + String(actualOutput)   + ",";
  json += "\"targetOutput\":"    + String(liveTarget)     + ",";
  json += "\"defect\":"          + String(defectCount)    + ",";
  json += "\"goodOutput\":"      + String(goodOut)        + ",";
  json += "\"opTimeMin\":"       + String(opTimeMin, 2)   + ",";
  json += "\"standbyMin\":"      + String(standbyMin, 2)  + ",";
  json += "\"downTimeMin\":"     + String(downTimeMin, 2) + ",";
  json += "\"ictMs\":"           + String(idealCycleTimeMs) + ",";
  json += "\"ictSec\":"          + String(ictSec, 2)      + ",";
  json += "\"availability\":"    + String(availability, 1) + ",";
  json += "\"performance\":"     + String(performance, 1)  + ",";
  json += "\"quality\":"         + String(quality, 1)      + ",";
  json += "\"oee\":"             + String(oee, 1)          + ",";
  json += "\"rtcDate\":\""       + getRTCDateStr()         + "\",";
  json += "\"rtcTime\":\""       + getRTCTimeStr()         + "\",";
  json += "\"historyCount\":"    + String(historyCount);
  json += "}";

  server.sendHeader("Cache-Control", "no-cache");
  server.send(200, "application/json", json);
}

/* /control - POST dari dashboard operator */
void handleControl() {
  String action = server.arg("action");

  if (action == "reset_all") {
    doReset();

  } else if (action == "set_defect") {
    unsigned long val = (unsigned long)server.arg("value").toInt();
    if (val <= actualOutput) {
      defectCount      = val;
      needEEPROMSave   = true;
      lastEEPROMSaveMs = millis();
    }

  } else if (action == "set_cycle") {
    unsigned long val = (unsigned long)server.arg("value").toInt();
    if (val >= 1000UL && val <= 3600000UL) {
      idealCycleTimeMs = val;
      needEEPROMSave   = true;
      lastEEPROMSaveMs = millis();
      Serial.printf("Ideal Cycle Time diubah: %lu ms (%lu detik)\n", val, val/1000);
    }

  } else if (action == "save_shift") {
    // Simpan data shift saat ini ke history secara manual dari dashboard
    saveShiftToHistory();
    Serial.println("Shift disimpan manual ke history");

  } else if (action == "set_rtc") {
    // Set RTC dari browser: format "YYYY-MM-DDTHH:MM:SS"
    String dt = server.arg("value");
    if (dt.length() >= 19) {
      int y  = dt.substring(0,  4).toInt();
      int mo = dt.substring(5,  7).toInt();
      int d  = dt.substring(8,  10).toInt();
      int h  = dt.substring(11, 13).toInt();
      int mi = dt.substring(14, 16).toInt();
      int s  = dt.substring(17, 19).toInt();

      if (rtcAvailable) {
        rtc.adjust(DateTime(y, mo, d, h, mi, s));
      }
      // Update fallbackDate/Time dan langsung simpan ke NVS
      snprintf(fallbackDate, sizeof(fallbackDate), "%04d-%02d-%02d", y, mo, d);
      snprintf(fallbackTime, sizeof(fallbackTime), "%02d:%02d:%02d", h, mi, s);
      // Simpan ke NVS langsung (tidak tunggu delay asinkron)
      prefs.begin(NVS_NAMESPACE, false);
      prefs.putString("fbdate", fallbackDate);
      prefs.putString("fbtime", fallbackTime);
      prefs.end();
      Serial.printf("Timestamp diset & disimpan NVS: %s %s\n", fallbackDate, fallbackTime);
    }

  } else if (action == "clear_history") {
    historyCount = 0;
    Serial.println("History dihapus");
  }

  server.send(200, "text/plain", "OK");
}