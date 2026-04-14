/*******************************************************
 * PROJECT : OEE Dashboard S3 Pro
 * BOARD   : ESP32-S3
 * LCD     : 16x2 I2C (alamat default 0x27)
 * AUTHOR  : Andri_Uhuy
 * DATE    : 2026
 * VERSION : 9.0 (Presisi 2 desimal di kalkulator — opTimeMin/standbyMin/downTimeMin/ictSec)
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
 *   Pin 8  -> SDA (I2C LCD)
 *   Pin 9  -> SCL (I2C LCD)
 *
 * ALUR KERJA:
 *   STATE_IDLE     : Sistem baru nyala, belum ada input
 *   STATE_RUNNING  : Mesin produksi normal -> Operating Time naik
 *   STATE_STANDBY  : Istirahat/pemanasan  -> Standby Time naik (TIDAK potong OEE)
 *   STATE_DOWNTIME : Mesin rusak/error    -> Unplanned Downtime naik (POTONG OEE)
 *
 * FORMULA OEE:
 *   Availability = Operating / (Operating + Unplanned Downtime)
 *   Performance  = Actual Output / Target Output (via Takt Time)
 *   Quality      = (Actual - Defect) / Actual
 *   OEE          = A × P × Q
 *******************************************************/

#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Update.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <RTClib.h>

/* =========================================================
 * 1️⃣  KONFIGURASI WIFI & WEBSERVER
 * ========================================================= */
const char* ap_ssid     = "OEE-Dashboard-S3";
const char* ap_password = "12345678";
const byte  DNS_PORT    = 53;

WebServer server(80);
DNSServer dnsServer;

/* =========================================================
 * 2️⃣  SECURITY (LOGIN UNTUK FIRMWARE UPDATE)
 * ========================================================= */
bool isAuthenticated = false;
const String loginPassword = "admin123";

/* =========================================================
 * 3️⃣  KONFIGURASI LCD
 * ========================================================= */
#define LCD_ADDR 0x27
#define LCD_COLS 16
#define LCD_ROWS 2
LiquidCrystal_I2C lcd(LCD_ADDR, LCD_COLS, LCD_ROWS);

/* RTC & NVS */
RTC_DS3231  rtc;
bool        rtcAvailable = false;
Preferences prefs;
#define NVS_NS "oee"

/* Shift History */
#define MAX_HISTORY_RECORDS 50
struct ShiftRecord {
  char          dateStr[12];
  char          timeStr[9];
  float         opTimeMin;
  float         standbyMin;
  float         downTimeMin;
  unsigned long target;
  unsigned long actual;
  unsigned long defect;
  float         availability;
  float         performance;
  float         quality;
  float         oee;
};
ShiftRecord historyLog[MAX_HISTORY_RECORDS];
uint8_t     historyCount = 0;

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

/* =========================================================
 * 5️⃣  KONFIGURASI SISTEM
 * ========================================================= */
const unsigned long DEBOUNCE_DELAY    = 50;
const unsigned long RESET_HOLD_MS     = 3000UL;   // Tahan 3 detik untuk reset
const unsigned long MAX_COUNTER       = 9999999UL;
const unsigned long EEPROM_SAVE_DELAY = 2000UL;   // Simpan EEPROM asinkron tiap 2 detik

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
  unsigned long   lastDebounceTime;
  bool            lastState;
};

ColorButton colorButtons[] = {
  { BUTTON_RED,    STATE_DOWNTIME, 0, HIGH },
  { BUTTON_YELLOW, STATE_STANDBY,  0, HIGH },
  { BUTTON_GREEN,  STATE_RUNNING,  0, HIGH }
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

// --- LCD control ---
bool          lcdSplashDone    = false;
unsigned long lcdSplashStartMs = 0;
unsigned long lastLCDUpdateMs  = 0;
// cache untuk deteksi perubahan
unsigned long lcdLastQty       = 0xFFFFFFFF;
MachineState  lcdLastState     = STATE_IDLE;
float         lcdLastOEE       = -1.0f;

/* =========================================================
 * 8️⃣  NVS KEYS: "out","opt","dwn","def","sby","ict"
 * ========================================================= */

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
void saveShiftToHistory();
String getRTCDateStr();
String getRTCTimeStr();
String getWebPage();
String getLoginPage();
String getUpdatePage();
String formatDuration(unsigned long ms);
void setState(MachineState newState);
void updateLEDs();
void updateLCDDisplay();
void handleLCD();
void saveToEEPROM();
void loadFromEEPROM();
void doReset();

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

        .container { max-width: 1600px; margin: 0 auto; position: relative; z-index: 1; overflow-x: hidden; }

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
            background: rgba(0,0,0,0.75);
            backdrop-filter: blur(4px);
            z-index: 9999;
            animation: fadeIn 0.2s ease;
        }

        .modal-overlay.show { display: flex; align-items: center; justify-content: center; }

        @keyframes fadeIn { from{opacity:0} to{opacity:1} }

        .modal-box {
            background: linear-gradient(135deg, #0f172a 0%, #1e293b 100%);
            border: 1px solid rgba(59,130,246,0.35);
            border-radius: 14px;
            padding: 36px 32px 28px;
            max-width: 460px;
            width: 90%;
            box-shadow: 0 24px 64px rgba(0,0,0,0.7), 0 0 0 1px rgba(59,130,246,0.1);
            animation: slideUp 0.3s ease;
            text-align: center;
            position: relative;
            overflow: hidden;
        }

        .modal-box::before {
            content: '';
            position: absolute;
            top: 0; left: 0; right: 0;
            height: 2px;
            background: linear-gradient(90deg, transparent, #3b82f6, transparent);
        }

        @keyframes slideUp { from{opacity:0;transform:translateY(30px) scale(0.95)} to{opacity:1;transform:translateY(0) scale(1)} }

        .modal-icon  { font-size: 48px; margin-bottom: 16px; display: block; }
        .modal-title { font-size: 20px; font-weight: 700; color: #93c5fd; margin: 0 0 12px 0; letter-spacing: -0.3px; }
        .modal-message { font-size: 14px; color: #94a3b8; line-height: 1.6; margin: 0 0 24px 0; white-space: pre-line; }

        .modal-buttons { display: grid; grid-template-columns: 1fr 1fr; gap: 12px; }

        .modal-btn { padding: 12px 20px; border: none; border-radius: 8px; font-weight: 700; font-size: 14px; cursor: pointer; transition: all 0.2s ease; letter-spacing: 0.3px; }
        .modal-btn-cancel  { background: rgba(100,116,139,0.2); border: 1px solid rgba(100,116,139,0.4); color: #94a3b8; }
        .modal-btn-cancel:hover  { background: rgba(100,116,139,0.35); transform: translateY(-2px); color: #e0e7ff; }
        .modal-btn-confirm { background: linear-gradient(135deg,#1d4ed8,#3b82f6); color: white; box-shadow: 0 4px 12px rgba(59,130,246,0.3); }
        .modal-btn-confirm:hover { background: linear-gradient(135deg,#1e40af,#60a5fa); transform: translateY(-2px); box-shadow: 0 6px 16px rgba(59,130,246,0.4); }
        .modal-btn-confirm.danger { background: linear-gradient(135deg,#dc2626,#ef4444); box-shadow: 0 4px 12px rgba(239,68,68,0.3); }
        .modal-btn-confirm.danger:hover { background: linear-gradient(135deg,#b91c1c,#f87171); box-shadow: 0 6px 16px rgba(239,68,68,0.4); }
        .modal-btn-confirm.success { background: linear-gradient(135deg,#059669,#10b981); box-shadow: 0 4px 12px rgba(16,185,129,0.3); }
        .modal-btn-confirm.success:hover { background: linear-gradient(135deg,#047857,#34d399); box-shadow: 0 6px 16px rgba(16,185,129,0.4); }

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

        /* Tablet (max 768px) */
        @media (max-width: 768px) {
            body { padding: 12px; }

            /* Header */
            .header { padding: 16px 16px; }
            .header-content { flex-direction: column; align-items: stretch; gap: 12px; }
            .header-title { gap: 12px; }
            .header-icon { width: 40px; height: 40px; font-size: 20px; border-radius: 8px; flex-shrink: 0; }
            .header h1 { font-size: 20px; }
            .header-subtitle { font-size: 11px; }
            .header-info { display: grid; grid-template-columns: 1fr 1fr; gap: 8px; width: 100%; }
            .info-badge { min-width: 0; width: 100%; text-align: center; font-size: 12px; padding: 7px 8px; box-sizing: border-box; }
            .clock-badge { min-width: 0; width: 100%; text-align: center; font-size: 13px; padding: 7px 8px; box-sizing: border-box; }

            /* Machine status */
            .machine-status { padding: 14px 16px; }
            .machine-status-text { font-size: 18px; }
            .machine-status-sub { font-size: 11px; }

            /* Cards */
            .card { padding: 16px; box-sizing: border-box; width: 100%; }
            .card-header { margin-bottom: 14px; padding-bottom: 12px; }

            /* Timer */
            .timer-grid { grid-template-columns: 1fr; gap: 10px; }
            .timer-box { padding: 14px 12px; display: flex; align-items: center; justify-content: space-between; text-align: left; box-sizing: border-box; width: 100%; }
            .timer-label { margin-bottom: 0; font-size: 11px; }
            .timer-value { font-size: 28px; }
            .timer-sub { display: none; }

            /* QTY */
            .qty-display { padding: 20px; box-sizing: border-box; width: 100%; }
            .qty-value { font-size: 52px; }

            /* OEE Indicators */
            .oee-indicators { grid-template-columns: 1fr; gap: 10px; }
            .oee-indicator { padding: 14px 16px; display: flex; align-items: center; gap: 14px; text-align: left; box-sizing: border-box; width: 100%; }
            .oee-indicator::before { width: 3px; height: 100%; top: 0; left: 0; right: auto; border-radius: 10px 0 0 10px; }
            .oee-indicator-icon { width: 40px; height: 40px; font-size: 20px; flex-shrink: 0; margin: 0; }
            .oee-pct { font-size: 26px; margin-bottom: 2px; }
            .oee-indicator-desc { font-size: 10px; }

            /* Calculator */
            .calc-grid { grid-template-columns: 1fr 1fr; gap: 10px; }
            .results-grid { grid-template-columns: 1fr 1fr; gap: 10px; }
            .result-value { font-size: 24px; }
            .result-box { box-sizing: border-box; }
            .input-group input { box-sizing: border-box; width: 100%; }

            /* Operator */
            .operator-grid { grid-template-columns: 1fr; gap: 10px; }
            .operator-box { box-sizing: border-box; width: 100%; }
            .operator-row { width: 100%; box-sizing: border-box; }
            .operator-input { box-sizing: border-box; }
            .cycle-setting-row { flex-wrap: wrap; width: 100%; box-sizing: border-box; }
            .cycle-input-wrap { box-sizing: border-box; }

            /* History table - fix overflow */
            #historyPanel { max-width: 100%; overflow: hidden; }
            #historyPanel > div { overflow-x: auto; -webkit-overflow-scrolling: touch; max-width: 100%; }
            #historyPanel table { min-width: 600px; font-size: 11px; }
            #historyPanel th, #historyPanel td { padding: 6px 5px !important; white-space: nowrap; }

            /* History card stack (portrait only) */
            #historyTableWrap { display: none; }
            #historyCardStack { display: flex; flex-direction: column; gap: 10px; }
            .hist-card {
                background: rgba(15,23,42,0.8);
                border: 1px solid rgba(30,58,138,0.35);
                border-radius: 10px;
                padding: 14px;
                position: relative;
                overflow: hidden;
                box-sizing: border-box;
                width: 100%;
            }
            .hist-card::before {
                content: '';
                position: absolute;
                top: 0; left: 0; right: 0;
                height: 2px;
            }
            .hist-card.oee-good::before   { background: linear-gradient(90deg,#059669,#10b981); }
            .hist-card.oee-warn::before   { background: linear-gradient(90deg,#d97706,#f59e0b); }
            .hist-card.oee-bad::before    { background: linear-gradient(90deg,#dc2626,#ef4444); }
            .hist-card-header {
                display: flex;
                justify-content: space-between;
                align-items: center;
                margin-bottom: 10px;
            }
            .hist-card-date { font-size: 12px; color: #94a3b8; }
            .hist-card-oee  { font-size: 22px; font-weight: 800; font-family: 'Courier New', monospace; }
            .hist-card.oee-good .hist-card-oee { color: #10b981; }
            .hist-card.oee-warn .hist-card-oee { color: #f59e0b; }
            .hist-card.oee-bad  .hist-card-oee { color: #ef4444; }
            .hist-card-grid {
                display: grid;
                grid-template-columns: 1fr 1fr 1fr;
                gap: 8px;
            }
            .hist-card-item { text-align: center; }
            .hist-card-item-label { font-size: 9px; color: #64748b; text-transform: uppercase; letter-spacing: 0.5px; margin-bottom: 3px; }
            .hist-card-item-val   { font-size: 13px; font-weight: 700; font-family: 'Courier New', monospace; }
            .hist-empty { text-align: center; padding: 24px; color: #64748b; font-size: 13px; }
        }

        /* Mobile kecil (max 480px) */
        @media (max-width: 480px) {
            body { padding: 8px; }

            /* Header - lebih compact */
            .header { padding: 12px 12px; border-radius: 10px; }
            .header h1 { font-size: 16px; letter-spacing: -0.3px; }
            .header-subtitle { font-size: 10px; letter-spacing: 0.5px; }
            .header-icon { width: 34px; height: 34px; font-size: 17px; }
            .header-info { grid-template-columns: 1fr 1fr; gap: 6px; }
            .info-badge { font-size: 11px; padding: 6px 6px; }
            .clock-badge { font-size: 11px; padding: 6px 6px; }

            /* Sembunyikan badge versi, sisakan clock, status & firmware */
            .info-badge:first-child { display: none; }

            /* Machine status */
            .machine-status { padding: 12px 14px; border-radius: 10px; }
            .machine-status-text { font-size: 16px; }
            .machine-status-sub { font-size: 10px; }

            /* Cards */
            .card { padding: 14px 12px; border-radius: 10px; box-sizing: border-box; width: 100%; }
            .dashboard-grid { gap: 12px; }

            /* Timer */
            .timer-value { font-size: 24px; }
            .timer-label { font-size: 10px; }

            /* QTY */
            .qty-value { font-size: 44px; }
            .qty-display { padding: 16px; }

            /* OEE */
            .oee-pct { font-size: 22px; }

            /* Results */
            .results-grid { grid-template-columns: 1fr 1fr; }
            .result-value { font-size: 20px; }
            .result-label { font-size: 10px; }

            /* Calc grid */
            .calc-grid { grid-template-columns: 1fr 1fr; }
            .input-group input { font-size: 13px; padding: 8px 10px; }

            /* Tombol */
            .control-btn { font-size: 12px; padding: 9px 12px; }
            .operator-input { font-size: 14px; }

            /* History table */
            #historyPanel table { min-width: 520px; font-size: 10px; }
            #historyPanel th, #historyPanel td { padding: 5px 4px !important; }
        }

        /* Mobile sangat kecil (max 360px, e.g. iPhone SE) */
        @media (max-width: 360px) {
            .header { padding: 10px 10px; }
            .header h1 { font-size: 14px; }
            .header-info { gap: 4px; }
            .info-badge, .clock-badge { font-size: 10px; padding: 5px 5px; }
            .machine-status-text { font-size: 15px; }
            .results-grid { grid-template-columns: 1fr 1fr; }
            .result-value { font-size: 18px; }
            .oee-pct { font-size: 20px; }
            .qty-value { font-size: 38px; }
            .timer-value { font-size: 22px; }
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

    <!-- MODAL NOTIFIKASI (1 tombol) -->
    <div class="modal-overlay" id="notifOverlay">
        <div class="modal-box">
            <div class="modal-icon" id="notifIcon">✅</div>
            <h2 class="modal-title" id="notifTitle">Berhasil</h2>
            <p class="modal-message" id="notifMessage"></p>
            <div>
                <button class="modal-btn modal-btn-confirm success" style="width:100%" onclick="closeNotif()">OK</button>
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
                        <div class="header-subtitle">Overall Equipment Effectiveness Monitor · v20.0</div>
                    </div>
                </div>
                <div class="header-info">
                    <div class="info-badge">🔧 v20.0 Pro</div>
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

            <!-- SHIFT HISTORY CARD -->
            <div class="card oee-section">
                <div class="card-header">
                    <div class="card-icon">&#128203;</div>
                    <div>
                        <div class="card-title">Shift History</div>
                        <div style="font-size:11px;color:#64748b;margin-top:2px">Riwayat OEE per shift &mdash; max 50 record di RAM</div>
                    </div>
                </div>
                <div style="display:flex;gap:10px;flex-wrap:wrap;margin-bottom:14px">
                    <button class="control-btn" style="background:linear-gradient(135deg,#0ea5e9,#0284c7);flex:1;min-width:140px" onclick="saveShiftManual()">&#128190; Simpan Shift Sekarang</button>
                    <button class="control-btn" style="background:linear-gradient(135deg,#059669,#047857);flex:1;min-width:140px" onclick="downloadHistory('csv')">&#128229; Download CSV</button>
                    <button class="control-btn" style="background:linear-gradient(135deg,#7c3aed,#6d28d9);flex:1;min-width:140px" onclick="downloadHistory('json')">&#128229; Download JSON</button>
                    <button class="control-btn" style="background:linear-gradient(135deg,#64748b,#475569);flex:1;min-width:140px" onclick="toggleHistory()">&#128065; Lihat History (<span id="historyCountBadge">0</span>)</button>
                </div>
                <div id="historyPanel" style="display:none">
                    <div id="historyTableWrap" style="overflow-x:auto">
                        <table style="width:100%;border-collapse:collapse;font-size:12px;min-width:800px">
                            <thead>
                                <tr style="background:#1e3a5f;color:#93c5fd">
                                    <th style="padding:8px;border:1px solid #334155">#</th>
                                    <th style="padding:8px;border:1px solid #334155">Tanggal</th>
                                    <th style="padding:8px;border:1px solid #334155">Waktu</th>
                                    <th style="padding:8px;border:1px solid #334155">Op(mnt)</th>
                                    <th style="padding:8px;border:1px solid #334155">DT(mnt)</th>
                                    <th style="padding:8px;border:1px solid #334155">Target</th>
                                    <th style="padding:8px;border:1px solid #334155">Actual</th>
                                    <th style="padding:8px;border:1px solid #334155">Defect</th>
                                    <th style="padding:8px;border:1px solid #334155">A%</th>
                                    <th style="padding:8px;border:1px solid #334155">P%</th>
                                    <th style="padding:8px;border:1px solid #334155">Q%</th>
                                    <th style="padding:8px;border:1px solid #334155">OEE%</th>
                                </tr>
                            </thead>
                            <tbody id="historyBody">
                                <tr><td colspan="12" style="text-align:center;padding:20px;color:#64748b">Belum ada data history</td></tr>
                            </tbody>
                        </table>
                    </div>
                    <div id="historyCardStack" style="display:none">
                        <div class="hist-empty">Belum ada data history</div>
                    </div>
                    <div style="margin-top:10px;display:flex;justify-content:flex-end">
                        <button class="control-btn btn-reset" style="max-width:200px;font-size:12px" onclick="confirmClearHistory()">&#128465; Hapus Semua History</button>
                    </div>
                </div>
                <div style="margin-top:14px;padding-top:14px;border-top:1px solid #1e3a5f">
                    <label style="color:#94a3b8;font-size:12px;display:block;margin-bottom:8px">&#128336; Sync Waktu RTC DS3231 dari Browser</label>
                    <div style="display:flex;gap:8px;flex-wrap:wrap;align-items:center">
                        <button class="control-btn" style="background:linear-gradient(135deg,#f59e0b,#d97706);flex:1;min-width:160px" onclick="syncRTCFromBrowser()">&#128260; Sync Waktu dari Browser</button>
                        <div id="rtcStatus" style="font-size:12px;color:#94a3b8;padding:0 8px">RTC: menunggu...</div>
                    </div>
                </div>
            </div>

        </div>

        <div class="footer">
            <p><strong>© 2026 OEE Dashboard System Pro · v20.0</strong></p>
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

    function showNotif(title, message, icon) {
        document.getElementById('notifTitle').textContent   = title;
        document.getElementById('notifMessage').textContent = message;
        document.getElementById('notifIcon').textContent    = icon;
        document.getElementById('notifOverlay').classList.add('show');
    }

    function closeNotif() {
        document.getElementById('notifOverlay').classList.remove('show');
    }

    document.getElementById('notifOverlay').addEventListener('click', function(e) {
        if (e.target === this) closeNotif();
    });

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
            if (data.historyCount !== undefined)
                document.getElementById('historyCountBadge').textContent = data.historyCount;
            if (data.rtcDate && data.rtcDate !== 'N/A')
                document.getElementById('rtcStatus').textContent = 'RTC: ' + data.rtcDate + ' ' + data.rtcTime;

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
        if (totalMs < 1000) { showNotif('Input Tidak Valid', 'Minimal 1 detik per produk!', '⚠️'); return; }
        await fetch('/control', {
            method: 'POST',
            headers: {'Content-Type': 'application/x-www-form-urlencoded'},
            body: 'action=set_cycle&value=' + totalMs
        });
    }

    async function confirmReset() {
        document.getElementById('modalConfirmBtn').className = 'modal-btn modal-btn-confirm danger';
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

    /* ===== INIT ===== */
    /* ===== HISTORY ===== */
    let historyVisible = false;

    function toggleHistory() {
        historyVisible = !historyVisible;
        document.getElementById('historyPanel').style.display = historyVisible ? 'block' : 'none';
        if (historyVisible) fetchHistory();
    }

    async function fetchHistory() {
        try {
            const res = await fetch('/history/json');
            const data = await res.json();
            renderHistoryTable(data.records || []);
        } catch(e) { console.error('Gagal fetch history:', e); }
    }

    function isPortrait() {
        return window.innerWidth <= 768;
    }

    function renderHistoryTable(records) {
        if (isPortrait()) {
            renderHistoryCards(records);
        } else {
            renderHistoryDesktop(records);
        }
    }

    function renderHistoryDesktop(records) {
        document.getElementById('historyTableWrap').style.display = 'block';
        document.getElementById('historyCardStack').style.display = 'none';
        const tbody = document.getElementById('historyBody');
        if (!records || records.length === 0) {
            tbody.innerHTML = '<tr><td colspan="12" style="text-align:center;padding:20px;color:#64748b">Belum ada data history</td></tr>';
            return;
        }
        tbody.innerHTML = records.map(r => {
            const col = r.oee >= 85 ? '#10b981' : r.oee >= 65 ? '#f59e0b' : '#ef4444';
            return `<tr style="background:${r.no%2===0?'#1e293b':'#0f172a'}">
                <td style="padding:7px;text-align:center;border:1px solid #334155;color:#94a3b8">${r.no}</td>
                <td style="padding:7px;border:1px solid #334155;color:#cbd5e1">${r.date}</td>
                <td style="padding:7px;border:1px solid #334155;color:#cbd5e1">${r.time}</td>
                <td style="padding:7px;text-align:center;border:1px solid #334155;color:#93c5fd">${r.opTimeMin}</td>
                <td style="padding:7px;text-align:center;border:1px solid #334155;color:#fca5a5">${r.downTimeMin}</td>
                <td style="padding:7px;text-align:center;border:1px solid #334155;color:#94a3b8">${r.target}</td>
                <td style="padding:7px;text-align:center;border:1px solid #334155;color:#e2e8f0">${r.actual}</td>
                <td style="padding:7px;text-align:center;border:1px solid #334155;color:#fca5a5">${r.defect}</td>
                <td style="padding:7px;text-align:center;border:1px solid #334155;color:#f87171">${r.availability}%</td>
                <td style="padding:7px;text-align:center;border:1px solid #334155;color:#fbbf24">${r.performance}%</td>
                <td style="padding:7px;text-align:center;border:1px solid #334155;color:#34d399">${r.quality}%</td>
                <td style="padding:7px;text-align:center;border:1px solid #334155;font-weight:bold;color:${col}">${r.oee}%</td>
            </tr>`;
        }).join('');
    }

    function renderHistoryCards(records) {
        document.getElementById('historyTableWrap').style.display = 'none';
        document.getElementById('historyCardStack').style.display = 'flex';
        const stack = document.getElementById('historyCardStack');
        if (!records || records.length === 0) {
            stack.innerHTML = '<div class="hist-empty">Belum ada data history</div>';
            return;
        }
        stack.innerHTML = records.map(r => {
            const cls = r.oee >= 85 ? 'oee-good' : r.oee >= 65 ? 'oee-warn' : 'oee-bad';
            return `<div class="hist-card ${cls}">
                <div class="hist-card-header">
                    <div>
                        <div class="hist-card-date">#${r.no} &nbsp;📅 ${r.date} &nbsp;🕐 ${r.time}</div>
                    </div>
                    <div class="hist-card-oee">OEE ${r.oee}%</div>
                </div>
                <div class="hist-card-grid">
                    <div class="hist-card-item">
                        <div class="hist-card-item-label">Availability</div>
                        <div class="hist-card-item-val" style="color:#f87171">${r.availability}%</div>
                    </div>
                    <div class="hist-card-item">
                        <div class="hist-card-item-label">Performance</div>
                        <div class="hist-card-item-val" style="color:#fbbf24">${r.performance}%</div>
                    </div>
                    <div class="hist-card-item">
                        <div class="hist-card-item-label">Quality</div>
                        <div class="hist-card-item-val" style="color:#34d399">${r.quality}%</div>
                    </div>
                    <div class="hist-card-item">
                        <div class="hist-card-item-label">Op Time</div>
                        <div class="hist-card-item-val" style="color:#93c5fd">${r.opTimeMin} mnt</div>
                    </div>
                    <div class="hist-card-item">
                        <div class="hist-card-item-label">Actual</div>
                        <div class="hist-card-item-val" style="color:#e2e8f0">${r.actual}</div>
                    </div>
                    <div class="hist-card-item">
                        <div class="hist-card-item-label">Defect</div>
                        <div class="hist-card-item-val" style="color:#fca5a5">${r.defect}</div>
                    </div>
                </div>
            </div>`;
        }).join('');
    }

    async function saveShiftManual() {
        await fetch('/control', {method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'action=save_shift'});
        if (historyVisible) fetchHistory();
        showNotif('Shift Tersimpan', 'Data shift berhasil disimpan ke history!', '💾');
    }

    function downloadHistory(fmt) { window.location.href = '/history/' + fmt; }

    async function confirmClearHistory() {
        document.getElementById('modalConfirmBtn').className = 'modal-btn modal-btn-confirm danger';
        const ok = await showModal('Hapus Semua History','Semua data history di RAM akan dihapus permanen!\nTindakan ini tidak bisa dibatalkan.','🗑️','Ya, Hapus');
        if (ok) {
            await fetch('/control', {method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'action=clear_history'});
            renderHistoryTable([]);
            document.getElementById('historyCountBadge').textContent = '0';
        }
    }

    async function syncRTCFromBrowser() {
        const now = new Date();
        const p = n => String(n).padStart(2,'0');
        const dt = `${now.getFullYear()}-${p(now.getMonth()+1)}-${p(now.getDate())}T${p(now.getHours())}:${p(now.getMinutes())}:${p(now.getSeconds())}`;
        await fetch('/control', {method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'action=set_rtc&value='+encodeURIComponent(dt)});
        document.getElementById('rtcStatus').textContent = 'RTC: ' + dt.replace('T',' ');
    }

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
        body {
            font-family:'Inter','Segoe UI',system-ui,sans-serif;
            background: linear-gradient(135deg, #0a1929 0%, #0d1b2a 50%, #1b263b 100%);
            display:flex; justify-content:center; align-items:center; min-height:100vh;
            color:#e0e7ff;
        }
        body::before {
            content:'';
            position:fixed; top:0; left:0; width:100%; height:100%;
            background: linear-gradient(90deg,rgba(30,58,138,0.03) 1px,transparent 1px),
                        linear-gradient(rgba(30,58,138,0.03) 1px,transparent 1px);
            background-size:50px 50px;
            pointer-events:none;
        }
        .card {
            background: rgba(15,23,42,0.9);
            backdrop-filter: blur(20px);
            border: 1px solid rgba(59,130,246,0.25);
            padding: 40px 36px;
            border-radius: 14px;
            width: 360px;
            box-shadow: 0 24px 64px rgba(0,0,0,0.6), 0 0 0 1px rgba(59,130,246,0.1);
            position: relative;
            overflow: hidden;
            z-index: 1;
        }
        .card::before {
            content:'';
            position:absolute; top:0; left:0; right:0;
            height:2px;
            background: linear-gradient(90deg, transparent, #3b82f6, transparent);
        }
        .logo { text-align:center; margin-bottom:28px; }
        .logo-icon {
            width:56px; height:56px;
            background: linear-gradient(135deg,#1e3a8a,#3b82f6);
            border-radius:14px;
            display:inline-flex; align-items:center; justify-content:center;
            font-size:28px; margin-bottom:14px;
            box-shadow: 0 8px 24px rgba(59,130,246,0.3);
        }
        h2 { font-size:20px; font-weight:700; color:#e0e7ff; margin:0; letter-spacing:-0.3px; }
        .subtitle { font-size:12px; color:#64748b; margin-top:4px; text-transform:uppercase; letter-spacing:1px; }
        label { font-size:11px; color:#94a3b8; font-weight:500; text-transform:uppercase; letter-spacing:0.5px; display:block; margin-bottom:6px; margin-top:20px; }
        input {
            width:100%; padding:11px 14px;
            border-radius:8px;
            border: 1px solid rgba(30,58,138,0.4);
            background: rgba(30,58,138,0.15);
            color:#e0e7ff;
            font-size:15px; outline:none;
            transition: border-color 0.2s;
            font-family: inherit;
        }
        input:focus { border-color:#3b82f6; background: rgba(30,58,138,0.25); }
        button {
            width:100%; padding:13px;
            background: linear-gradient(135deg,#1d4ed8,#3b82f6);
            color:#fff; border:none;
            border-radius:8px; cursor:pointer;
            font-size:14px; font-weight:700;
            margin-top:24px;
            transition: all 0.2s ease;
            box-shadow: 0 4px 16px rgba(59,130,246,0.3);
            letter-spacing:0.3px;
        }
        button:hover { background: linear-gradient(135deg,#1e40af,#60a5fa); transform:translateY(-2px); box-shadow:0 6px 20px rgba(59,130,246,0.4); }
        .back {
            display:block; text-align:center; margin-top:16px;
            color:#475569; font-size:13px; text-decoration:none;
            transition: color 0.2s;
        }
        .back:hover { color:#60a5fa; }
    </style>
</head>
<body>
    <div class="card">
        <div class="logo">
            <div class="logo-icon">🔐</div>
            <h2>Firmware Update</h2>
            <div class="subtitle">OEE Dashboard Pro · v20.0</div>
        </div>
        <div id="errMsg" style="display:none;background:rgba(239,68,68,0.15);border:1px solid rgba(239,68,68,0.3);color:#f87171;padding:10px 14px;border-radius:8px;font-size:13px;text-align:center;margin-bottom:16px">
            &#10060; Password salah! Coba lagi.
        </div>
        <script>
        if(window.location.search.includes('error=1'))
            document.getElementById('errMsg').style.display='block';
        </script>
        <form method="POST" action="/auth">
            <label>Password Admin</label>
            <input type="password" name="password" placeholder="Masukkan password" autofocus>
            <button type="submit">🚀 Login & Update</button>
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
        body {
            font-family: 'Inter','Segoe UI',system-ui,sans-serif;
            background: linear-gradient(135deg, #0a1929 0%, #0d1b2a 50%, #1b263b 100%);
            min-height: 100vh; padding: 20px;
            color: #e0e7ff;
            display: flex; align-items: center; justify-content: center;
        }
        body::before {
            content:'';
            position:fixed; top:0; left:0; width:100%; height:100%;
            background: linear-gradient(90deg,rgba(30,58,138,0.03) 1px,transparent 1px),
                        linear-gradient(rgba(30,58,138,0.03) 1px,transparent 1px);
            background-size:50px 50px;
            pointer-events:none;
        }
        .container {
            max-width: 520px; width: 100%;
            background: rgba(15,23,42,0.9);
            backdrop-filter: blur(20px);
            padding: 0;
            border-radius: 14px;
            border: 1px solid rgba(59,130,246,0.25);
            box-shadow: 0 24px 64px rgba(0,0,0,0.6);
            overflow: hidden;
            position: relative;
            z-index: 1;
        }
        .container::before {
            content:'';
            position:absolute; top:0; left:0; right:0;
            height:2px;
            background: linear-gradient(90deg, transparent, #3b82f6, transparent);
        }
        .header {
            background: linear-gradient(135deg, #1e3a8a 0%, #1e40af 100%);
            color: white; text-align: center;
            padding: 28px 24px;
            border-bottom: 1px solid rgba(59,130,246,0.2);
        }
        .header-icon { font-size:36px; display:block; margin-bottom:10px; }
        .header h1 { font-size: 20px; font-weight:700; letter-spacing:-0.3px; }
        .header-sub { font-size:11px; color:rgba(255,255,255,0.6); margin-top:4px; text-transform:uppercase; letter-spacing:1px; }
        .body { padding: 28px; }
        .alert { padding: 12px 16px; border-radius: 8px; margin-bottom: 16px; font-size: 13px; font-weight: 600; display:flex; align-items:center; gap:8px; }
        .alert-warning { background: rgba(202,138,4,0.15); border: 1px solid rgba(234,179,8,0.3); color: #fbbf24; }
        .alert-success { display:none; background: rgba(5,150,105,0.15); border: 1px solid rgba(16,185,129,0.3); color: #10b981; }
        .alert-error   { display:none; background: rgba(220,38,38,0.15); border: 1px solid rgba(239,68,68,0.3); color: #f87171; }
        .upload-section {
            background: rgba(30,58,138,0.15);
            border: 1px solid rgba(30,58,138,0.3);
            padding: 20px;
            border-radius: 10px;
            margin-bottom: 16px;
        }
        .file-input-wrapper { position: relative; overflow: hidden; margin-bottom: 12px; }
        .file-input-wrapper input[type=file] { position: absolute; left: -9999px; }
        .file-input-label {
            display: block; padding: 12px;
            background: linear-gradient(135deg,#1d4ed8,#3b82f6);
            color: white; text-align: center;
            border-radius: 8px; cursor: pointer;
            font-weight: 700; font-size:14px;
            transition: all 0.2s ease;
            box-shadow: 0 4px 12px rgba(59,130,246,0.3);
        }
        .file-input-label:hover { background: linear-gradient(135deg,#1e40af,#60a5fa); transform:translateY(-1px); }
        .file-name {
            text-align: center; padding: 10px;
            background: rgba(15,23,42,0.6);
            border-radius: 8px; margin-bottom: 14px;
            color: #64748b; font-size: 13px;
            border: 1px solid rgba(30,58,138,0.3);
        }
        .update-btn {
            width: 100%; padding: 13px;
            background: linear-gradient(135deg,#059669,#10b981);
            color: white; border: none;
            border-radius: 8px; font-size: 14px;
            font-weight: 700; cursor: pointer;
            transition: all 0.2s ease;
            box-shadow: 0 4px 12px rgba(16,185,129,0.3);
            letter-spacing:0.3px;
        }
        .update-btn:hover:not(:disabled) { background: linear-gradient(135deg,#047857,#34d399); transform:translateY(-2px); box-shadow:0 6px 20px rgba(16,185,129,0.4); }
        .update-btn:disabled { background: rgba(100,116,139,0.3); border:1px solid rgba(100,116,139,0.3); color:#475569; cursor:not-allowed; box-shadow:none; }
        .progress-container { display:none; margin-top:14px; }
        .progress-bar-wrapper {
            width:100%; height:22px;
            background: rgba(15,23,42,0.8);
            border-radius:11px; overflow:hidden;
            border:1px solid rgba(30,58,138,0.3);
            margin-bottom:8px;
        }
        .progress-bar {
            height:100%;
            background: linear-gradient(90deg,#1d4ed8,#3b82f6,#60a5fa);
            width:0%; transition:width 0.3s;
            display:flex; align-items:center; justify-content:center;
            color:white; font-weight:700; font-size:12px;
        }
        .progress-text { text-align:center; color:#60a5fa; font-size:12px; }
        .back-btn {
            display:block; width:100%; padding:11px;
            background: rgba(30,58,138,0.2);
            border: 1px solid rgba(30,58,138,0.3);
            color:#94a3b8; text-align:center;
            text-decoration:none; border-radius:8px;
            transition: all 0.2s ease; font-size:14px; font-weight:600;
            margin-top:12px;
        }
        .back-btn:hover { background:rgba(30,58,138,0.35); color:#e0e7ff; }
        @keyframes spin { to { transform: rotate(360deg); } }
        .spinner {
            display:none; border:3px solid rgba(30,58,138,0.3);
            border-top:3px solid #3b82f6;
            border-radius:50%; width:28px; height:28px;
            animation:spin 1s linear infinite;
            margin:12px auto;
        }
    </style>
</head>
<body>
    <div class="container">
        <div class="header">
            <span class="header-icon">⚙️</span>
            <h1>Firmware Update</h1>
            <div class="header-sub">OEE Dashboard Pro · ESP32-S3</div>
        </div>
        <div class="body">
            <div class="alert alert-warning">⚠️ Jangan matikan perangkat saat proses update!</div>
            <div class="alert alert-success" id="successAlert">✅ Update berhasil! Perangkat akan restart dalam 5 detik...</div>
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
            <a href="/" class="back-btn">← Kembali ke Dashboard</a>
        </div>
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
                fileNameEl.style.color = '#60a5fa';
                updateBtn.disabled = false;
            } else {
                selectedFile = null;
                fileNameEl.textContent = 'Belum ada file dipilih';
                fileNameEl.style.color = '';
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
                    successAlert.style.display = 'flex';
                    setTimeout(() => { window.location.href = '/'; }, 5000);
                } else {
                    errorAlert.style.display = 'flex';
                    document.getElementById('errorMessage').textContent = 'Error: ' + xhr.status + ' ' + xhr.statusText;
                    updateBtn.disabled = false;
                    progressContainer.style.display = 'none';
                }
            });
            xhr.addEventListener('error', function() {
                spinner.style.display = 'none';
                errorAlert.style.display = 'flex';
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
  delay(300);

  // Init I2C & LCD
  Wire.begin(SDA_PIN, SCL_PIN);
  lcd.init();
  lcd.backlight();
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print(" OEE Dashboard  ");
  lcd.setCursor(0, 1); lcd.print("  v20.0 Ready!  ");
  lcdSplashStartMs = millis();

  // Init RTC DS3231
  if (rtc.begin()) {
    if (!rtc.lostPower() && rtc.now().year() > 2000) {
      rtcAvailable = true;
      DateTime t = rtc.now();
      Serial.printf("RTC OK: %04d-%02d-%02d %02d:%02d:%02d\n",
        t.year(), t.month(), t.day(), t.hour(), t.minute(), t.second());
    }
  }
  if (!rtcAvailable) Serial.println("RTC: tidak tersedia");

  // Load data dari NVS
  loadFromEEPROM();

  // Init Pin Tombol (INPUT_PULLUP -> aktif LOW)
  pinMode(SENSOR_QTY,    INPUT_PULLUP);
  pinMode(BUTTON_RESET,  INPUT_PULLUP);
  pinMode(BUTTON_RED,    INPUT_PULLUP);
  pinMode(BUTTON_YELLOW, INPUT_PULLUP);
  pinMode(BUTTON_GREEN,  INPUT_PULLUP);

  // Init Pin LED
  pinMode(LED_RED,    OUTPUT);
  pinMode(LED_YELLOW, OUTPUT);
  pinMode(LED_GREEN,  OUTPUT);
  digitalWrite(LED_RED,    LOW);
  digitalWrite(LED_YELLOW, LOW);
  digitalWrite(LED_GREEN,  LOW);

  // Setup WiFi AP dengan IP statis
  WiFi.mode(WIFI_AP);
  WiFi.softAP(ap_ssid, ap_password);
  IPAddress local_ip(192, 168, 4, 1);
  IPAddress subnet(255, 255, 255, 0);
  WiFi.softAPConfig(local_ip, local_ip, subnet);
  Serial.print("AP IP: "); Serial.println(WiFi.softAPIP());

  // DNS Captive Portal
  dnsServer.start(DNS_PORT, "*", WiFi.softAPIP());

  // Register Routes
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
  lastStateChangeMillis = millis();

  Serial.println("OEE System v20.0 Ready!");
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
  handleLCD();
}

/* =========================================================
 * 1️⃣5️⃣  HANDLER TOMBOL WARNA (Merah / Kuning / Hijau)
 * ========================================================= */
void handleColorButtons() {
  unsigned long now = millis();
  for (int i = 0; i < 3; i++) {
    bool reading = digitalRead(colorButtons[i].pin);
    if (reading != colorButtons[i].lastState) {
      if ((now - colorButtons[i].lastDebounceTime) > DEBOUNCE_DELAY) {
        colorButtons[i].lastDebounceTime = now;
        if (reading == LOW) {  // Aktif saat ditekan (LOW)
          setState(colorButtons[i].stateToSet);
        }
      }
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
        // Sudah ditahan 3 detik -> eksekusi reset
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

  needEEPROMSave   = true;
  lastEEPROMSaveMs = now;

  const char* stateNames[] = {"IDLE", "RUNNING", "STANDBY", "DOWNTIME"};
  Serial.printf("State -> %s\n", stateNames[newState]);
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

  // Simpan ke history sebelum reset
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

  // Tampilkan konfirmasi di LCD
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print("  DATA DIRESET! ");
  lcd.setCursor(0, 1); lcd.print(" SHIFT BARU OK  ");
  delay(2000);

  updateLCDDisplay();
  Serial.println("=== RESET ALL - SHIFT BARU ===");
}

/* =========================================================
 * 2️⃣0️⃣  EEPROM HANDLER (Asinkron 2 Detik)
 * ========================================================= */
void loadFromEEPROM() {
  prefs.begin(NVS_NS, true);
  actualOutput     = prefs.getULong("out", 0);
  operatingTime    = prefs.getULong("opt", 0);
  downtimeTotal    = prefs.getULong("dwn", 0);
  defectCount      = prefs.getULong("def", 0);
  standbyTime      = prefs.getULong("sby", 0);
  idealCycleTimeMs = prefs.getULong("ict", 60000UL);
  prefs.end();

  if (actualOutput     > MAX_COUNTER)      actualOutput     = 0;
  if (operatingTime    > 86400000UL * 30)  operatingTime    = 0;
  if (downtimeTotal    > 86400000UL * 30)  downtimeTotal    = 0;
  if (standbyTime      > 86400000UL * 30)  standbyTime      = 0;
  if (defectCount      > MAX_COUNTER)      defectCount      = 0;
  if (idealCycleTimeMs < 1000UL || idealCycleTimeMs > 3600000UL) idealCycleTimeMs = 60000UL;

  Serial.printf("NVS loaded: out=%lu, op=%lu, sb=%lu, dt=%lu, def=%lu, ict=%lu ms\n",
    actualOutput, operatingTime, standbyTime, downtimeTotal, defectCount, idealCycleTimeMs);
}

void handleEEPROMSave() {
  if (!needEEPROMSave) return;
  if (millis() - lastEEPROMSaveMs < EEPROM_SAVE_DELAY) return;  // 2 detik
  saveToEEPROM();
}

void saveToEEPROM() {
  prefs.begin(NVS_NS, false);
  prefs.putULong("out", actualOutput);
  prefs.putULong("opt", operatingTime);
  prefs.putULong("dwn", downtimeTotal);
  prefs.putULong("def", defectCount);
  prefs.putULong("sby", standbyTime);
  prefs.putULong("ict", idealCycleTimeMs);
  prefs.end();
  needEEPROMSave = false;
  Serial.println("NVS saved.");
}

/* =========================================================
 * 2️⃣1️⃣  LCD DISPLAY
 * ========================================================= */
void updateLCDDisplay() {
  // Hitung live target & OEE snapshot (tidak ubah variabel global)
  unsigned long now     = millis();
  unsigned long elapsed = now - lastStateChangeMillis;

  unsigned long liveOp  = operatingTime;
  unsigned long liveDT  = downtimeTotal;
  if (currentState == STATE_RUNNING)  liveOp += elapsed;
  if (currentState == STATE_DOWNTIME) liveDT += elapsed;

  float liveTargetF = (idealCycleTimeMs > 0)
                      ? (float)liveOp / (float)idealCycleTimeMs : 0.0f;
  unsigned long liveTarget = (unsigned long)liveTargetF;

  unsigned long oeeBase = liveOp + liveDT;
  float avail = (oeeBase > 0) ? (float)liveOp / (float)oeeBase * 100.0f : 0.0f;
  float perf  = (liveTargetF > 0.0f) ? (float)actualOutput / liveTargetF * 100.0f : 0.0f;
  unsigned long goodOut = (actualOutput > defectCount) ? (actualOutput - defectCount) : 0;
  float qual  = (actualOutput > 0) ? (float)goodOut / (float)actualOutput * 100.0f : 0.0f;
  float oee   = (avail / 100.0f) * (perf / 100.0f) * (qual / 100.0f) * 100.0f;

  // Baris 1: Q:xxxxx  T:xxxxx  (16 char)
  char row0[17], row1[17];
  snprintf(row0, sizeof(row0), "Q:%-5lu  T:%-5lu", actualOutput, liveTarget);

  // Baris 2: STATE    OEE:xx%  (16 char)
  const char* stLbl;
  switch (currentState) {
    case STATE_RUNNING:  stLbl = "RUNNING "; break;
    case STATE_STANDBY:  stLbl = "STANDBY "; break;
    case STATE_DOWNTIME: stLbl = "DOWNTIME"; break;
    default:             stLbl = "IDLE    "; break;
  }
  // OEE max 3 digit (0-100) + "%" = 4 char, label "OEE:" = 4 char -> total 8
  snprintf(row1, sizeof(row1), "%s OEE:%3.0f%%", stLbl, oee);

  lcd.setCursor(0, 0); lcd.print(row0);
  lcd.setCursor(0, 1); lcd.print(row1);

  // Simpan cache
  lcdLastQty   = actualOutput;
  lcdLastState = currentState;
  lcdLastOEE   = oee;
}

void handleLCD() {
  unsigned long now = millis();

  // ── SPLASH: tampilkan selama 5 detik, non-blocking ──────────────────────
  if (!lcdSplashDone) {
    if (now - lcdSplashStartMs >= 5000UL) {
      lcdSplashDone = true;
      lcd.clear();
      updateLCDDisplay();
      lastLCDUpdateMs = now;
    }
    return; // selama splash, tidak update info utama
  }

  // ── MAIN: update jika ada perubahan state/QTY, atau tiap 5 detik ────────
  bool changed = (actualOutput != lcdLastQty) || (currentState != lcdLastState);
  if (changed || (now - lastLCDUpdateMs >= 5000UL)) {
    updateLCDDisplay();
    lastLCDUpdateMs = now;
  }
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
void handleRoot()      { server.send(200, "text/html", getWebPage()); }
void handleLoginPage() { server.send(200, "text/html", getLoginPage()); }


/* =========================================================
 * RTC HELPERS
 * ========================================================= */
String getRTCDateStr() {
  if (!rtcAvailable) return "N/A";
  DateTime t = rtc.now();
  char buf[12];
  snprintf(buf, sizeof(buf), "%04d-%02d-%02d", t.year(), t.month(), t.day());
  return String(buf);
}

String getRTCTimeStr() {
  if (!rtcAvailable) return "N/A";
  DateTime t = rtc.now();
  char buf[9];
  snprintf(buf, sizeof(buf), "%02d:%02d:%02d", t.hour(), t.minute(), t.second());
  return String(buf);
}

/* =========================================================
 * SAVE SHIFT TO HISTORY
 * ========================================================= */
void saveShiftToHistory() {
  if (operatingTime == 0 && downtimeTotal == 0 && actualOutput == 0) return;
  if (historyCount >= MAX_HISTORY_RECORDS) {
    for (uint8_t i = 0; i < MAX_HISTORY_RECORDS - 1; i++) historyLog[i] = historyLog[i+1];
    historyCount = MAX_HISTORY_RECORDS - 1;
  }
  float opMin  = operatingTime / 60000.0f;
  float sbMin  = standbyTime   / 60000.0f;
  float dtMin  = downtimeTotal / 60000.0f;
  unsigned long oeeBase = operatingTime + downtimeTotal;
  float avail  = (oeeBase > 0) ? (float)operatingTime / (float)oeeBase * 100.0f : 0.0f;
  float tgtF   = (idealCycleTimeMs > 0) ? (float)operatingTime / (float)idealCycleTimeMs : 0.0f;
  float perf   = (tgtF > 0.0f) ? (float)actualOutput / tgtF * 100.0f : 0.0f;
  unsigned long good = (actualOutput > defectCount) ? (actualOutput - defectCount) : 0;
  float qual   = (actualOutput > 0) ? (float)good / (float)actualOutput * 100.0f : 0.0f;
  float oee    = (avail/100.0f) * (perf/100.0f) * (qual/100.0f) * 100.0f;

  ShiftRecord& r = historyLog[historyCount];
  memset(&r, 0, sizeof(ShiftRecord));
  strncpy(r.dateStr, getRTCDateStr().c_str(), sizeof(r.dateStr)-1);
  strncpy(r.timeStr, getRTCTimeStr().c_str(), sizeof(r.timeStr)-1);
  r.opTimeMin=opMin; r.standbyMin=sbMin; r.downTimeMin=dtMin;
  r.target=(unsigned long)tgtF; r.actual=actualOutput; r.defect=defectCount;
  r.availability=avail; r.performance=perf; r.quality=qual; r.oee=oee;
  historyCount++;
  Serial.printf("History [%d/%d]: %s %s OEE=%.1f%%\n",
    historyCount, MAX_HISTORY_RECORDS, r.dateStr, r.timeStr, oee);
}

/* =========================================================
 * HISTORY CSV DOWNLOAD
 * ========================================================= */
void handleHistoryCSV() {
  String csv = F("No,Tanggal,Waktu,OpTime(mnt),Standby(mnt),Downtime(mnt),Target,Actual,Defect,Avail(%),Perf(%),Qual(%),OEE(%)\r\n");
  for (uint8_t i = 0; i < historyCount; i++) {
    ShiftRecord& r = historyLog[i];
    csv += String(i+1)               + ",";
    csv += String(r.dateStr)         + ",";
    csv += String(r.timeStr)         + ",";
    csv += String(r.opTimeMin,   2)  + ",";
    csv += String(r.standbyMin,  2)  + ",";
    csv += String(r.downTimeMin, 2)  + ",";
    csv += String(r.target)          + ",";
    csv += String(r.actual)          + ",";
    csv += String(r.defect)          + ",";
    csv += String(r.availability, 1) + ",";
    csv += String(r.performance,  1) + ",";
    csv += String(r.quality,      1) + ",";
    csv += String(r.oee,          1) + "\r\n";
  }
  server.sendHeader("Content-Disposition", "attachment; filename=\"OEE_History.csv\"");
  server.send(200, "text/csv", csv);
}

/* =========================================================
 * HISTORY JSON DOWNLOAD
 * ========================================================= */
void handleHistoryJSON() {
  String json = "{\"records\":[";
  for (uint8_t i = 0; i < historyCount; i++) {
    ShiftRecord& r = historyLog[i];
    if (i > 0) json += ",";
    json += "{";
    json += "\"no\":" + String(i+1) + ",";
    json += "\"date\":\"" + String(r.dateStr) + "\",";
    json += "\"time\":\"" + String(r.timeStr) + "\",";
    json += "\"opTimeMin\":" + String(r.opTimeMin, 2) + ",";
    json += "\"standbyMin\":" + String(r.standbyMin, 2) + ",";
    json += "\"downTimeMin\":" + String(r.downTimeMin, 2) + ",";
    json += "\"target\":" + String(r.target) + ",";
    json += "\"actual\":" + String(r.actual) + ",";
    json += "\"defect\":" + String(r.defect) + ",";
    json += "\"availability\":" + String(r.availability, 1) + ",";
    json += "\"performance\":" + String(r.performance, 1) + ",";
    json += "\"quality\":" + String(r.quality, 1) + ",";
    json += "\"oee\":" + String(r.oee, 1);
    json += "}";
  }
  json += "],\"total\":" + String(historyCount) + "}";
  server.sendHeader("Content-Disposition", "attachment; filename=\"OEE_History.json\"");
  server.send(200, "application/json", json);
}

void handleAuth() {
  if (server.arg("password") == loginPassword) {
    isAuthenticated = true;
    server.sendHeader("Location", "/update", true);
    server.send(302, "text/plain", "");
  } else {
    server.sendHeader("Location", "/login?error=1", true);
    server.send(302, "text/plain", "");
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
  json += "\"historyCount\":"   + String(historyCount);
  json += "}";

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
    if (val >= 1000UL && val <= 3600000UL) { // 1 detik - 60 menit
      idealCycleTimeMs = val;
      needEEPROMSave   = true;
      lastEEPROMSaveMs = millis();
      Serial.printf("Ideal Cycle Time diubah: %lu ms (%lu detik)\n", val, val/1000);
    }

  } else if (action == "save_shift") {
    saveShiftToHistory();

  } else if (action == "set_rtc") {
    String dt = server.arg("value");
    if (rtcAvailable && dt.length() >= 19) {
      rtc.adjust(DateTime(
        dt.substring(0,4).toInt(),  dt.substring(5,7).toInt(),
        dt.substring(8,10).toInt(), dt.substring(11,13).toInt(),
        dt.substring(14,16).toInt(),dt.substring(17,19).toInt()
      ));
      Serial.printf("RTC set: %s\n", dt.c_str());
    }

  } else if (action == "clear_history") {
    historyCount = 0;
    Serial.println("History dihapus");
  }

  server.send(200, "text/plain", "OK");
}
