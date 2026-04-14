/*******************************************************
 *  PROJECT : OEE Dashboard dengan ESP8266
 *  BOARD   : ESP8266 (NodeMCU)
 *  LCD     : 16x2 I2C (alamat default 0x27)
 *  AUTHOR  : Andri_Uhuy (Refactored by Gemini)
 *  DATE    : 21/10/2025
 *  VERSION : 1.2 (Refactored State & Button Logic)
 *  
 *  PERBAIKAN (v1.2):
 * - Penyesuaian UI A s,d F
 * - penambahan padding 
 *******************************************************/

#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266HTTPUpdateServer.h>
#include <DNSServer.h>
#include <EEPROM.h>

/* =========================================================
 *  1️⃣  KONFIGURASI WIFI & WEBSERVER
 * ========================================================= */
const char* ap_ssid     = "OEE-Dashboard";
const char* ap_password = "12345678";
const byte  DNS_PORT    = 53;

ESP8266WebServer server(80);
ESP8266HTTPUpdateServer httpUpdater;
DNSServer dnsServer;

/* =========================================================
 *  2️⃣ SECURITY (LOGIN UNTUK FIRMWARE UPDATE)
 * ========================================================= */
bool isAuthenticated = false;
const String loginPassword = "admin123";

/* =========================================================
 *  3️⃣  KONFIGURASI LCD
 * ========================================================= */
#define LCD_ADDR 0x27
#define LCD_COLS 16
#define LCD_ROWS 2
LiquidCrystal_I2C lcd(LCD_ADDR, LCD_COLS, LCD_ROWS);

/* =========================================================
 *  4️⃣  PIN DEFINITIONS
 * ========================================================= */
#define BUTTON_RED      2   // D4
#define BUTTON_YELLOW  12   // D6
#define BUTTON_GREEN    0   // D3
#define BUTTON_COUNTER 14   // D5

#define LED_RED        15   // D8
#define LED_YELLOW     16   // D0
#define LED_GREEN      13   // D7

/* =========================================================
 *  5️⃣  KONFIGURASI TOMBOL & TAKT TIME
 * ========================================================= */
const unsigned long DEBOUNCE_DELAY = 50;
const unsigned long DOUBLE_CLICK_DELAY = 500;
const unsigned long LONG_PRESS_DURATION = 3000;   // 3 detik untuk reset

const unsigned long TAKT_TIME_INTERVAL = 30000;  // 30 detik (30000 ms)
const unsigned long MAX_TAKT_TIME = 999999;      // max 6 digit
const unsigned long MAX_COUNTER = 999999;        // max 6 digit

/* =========================================================
 *  6️⃣  VARIABEL GLOBAL (REFACTORED)
 * ========================================================= */
// Enum untuk mendefinisikan state OEE secara eksplisit
enum OeeState {
  STATE_OFF,
  STATE_AVAILABILITY, // Merah
  STATE_PERFORMANCE,  // Kuning
  STATE_QUALITY       // Hijau
};

// Variabel tunggal untuk menyimpan state saat ini
OeeState currentState = STATE_OFF;

// Struct untuk mengelola data setiap tombol warna
struct Button {
  const uint8_t pin;
  OeeState stateToSet;
  unsigned long lastClickTime;
  unsigned long lastDebounceTime;
  bool lastState;
};

// Buat array untuk semua tombol warna
Button colorButtons[] = {
  {BUTTON_RED,    STATE_AVAILABILITY, 0, 0, HIGH},
  {BUTTON_YELLOW, STATE_PERFORMANCE,  0, 0, HIGH},
  {BUTTON_GREEN,  STATE_QUALITY,      0, 0, HIGH}
};

// Variabel untuk tombol counter
unsigned long lastDebounceCounter = 0;
unsigned long counterButtonPressTime = 0;
bool counterButtonPressed = false;
bool lastCounterState = HIGH;

// Counters
unsigned long counter = 0;
unsigned long taktTimeCounter = 0;
bool taktTimeEnabled = false;
unsigned long lastTaktTime = 0;

// Variabel Timer Durasi
unsigned long redStateDuration = 0;
unsigned long yellowStateDuration = 0;
unsigned long greenStateDuration = 0;
unsigned long lastStateChangeMillis = 0;

// EEPROM save control
bool needEEPROMSave = false;
unsigned long lastEEPROMSave = 0;
const unsigned long EEPROM_SAVE_DELAY = 2000; // 2 detik idle sebelum save

/* =========================================================
 *  7️⃣  EEPROM ADDRESS MAP
 * ========================================================= */
#define EEPROM_COUNTER_ADDR        0   // 4 bytes untuk counter
#define EEPROM_TAKT_STATE_ADDR     4   // 1 byte untuk status takt time (on/off)
#define EEPROM_TAKT_COUNTER_ADDR   5   // 4 bytes untuk takt time counter

/* =========================================================
 *  8️⃣  HTML UI - DASHBOARD + DARK THEME (v1.2 - Fixed)
 * ========================================================= */
const char* getWebPage() {
  static const char webPage[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="id">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>OEE Dashboard Pro - Industrial Monitor</title>
    <style>
        * {
            margin: 0;
            padding: 0;
            box-sizing: border-box;
        }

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
            top: 0;
            left: 0;
            width: 100%;
            height: 100%;
            background: 
                linear-gradient(90deg, rgba(30, 58, 138, 0.03) 1px, transparent 1px),
                linear-gradient(rgba(30, 58, 138, 0.03) 1px, transparent 1px);
            background-size: 50px 50px;
            pointer-events: none;
            z-index: 0;
        }

        .container {
            max-width: 1600px;
            margin: 0 auto;
            position: relative;
            z-index: 1;
        }

        /* ===== HEADER ===== */
        .header {
            background: linear-gradient(135deg, #1e3a8a 0%, #1e40af 100%);
            border: 1px solid rgba(59, 130, 246, 0.2);
            padding: 24px 32px;
            border-radius: 12px;
            margin-bottom: 24px;
            box-shadow: 0 4px 24px rgba(0, 0, 0, 0.4);
            position: relative;
            overflow: hidden;
        }

        .header::before {
            content: '';
            position: absolute;
            top: 0;
            left: 0;
            right: 0;
            height: 2px;
            background: linear-gradient(90deg, transparent, #60a5fa, transparent);
        }

        .header-content {
            display: flex;
            justify-content: space-between;
            align-items: center;
        }

        .header-title {
            display: flex;
            align-items: center;
            gap: 16px;
        }

        .header-icon {
            width: 48px;
            height: 48px;
            background: rgba(255, 255, 255, 0.1);
            border-radius: 10px;
            display: flex;
            align-items: center;
            justify-content: center;
            font-size: 24px;
        }

        .header h1 {
            font-size: 28px;
            font-weight: 700;
            letter-spacing: -0.5px;
            color: #ffffff;
            margin: 0;
        }

        .header-subtitle {
            font-size: 13px;
            color: rgba(255, 255, 255, 0.7);
            margin-top: 4px;
            text-transform: uppercase;
            letter-spacing: 1px;
        }

        .header-info {
            display: flex;
            gap: 20px;
            align-items: center;
        }

        .info-badge {
            background: rgba(255, 255, 255, 0.1);
            padding: 8px 16px;
            border-radius: 8px;
            font-size: 13px;
            font-weight: 600;
            backdrop-filter: blur(10px);
            border: 1px solid rgba(255, 255, 255, 0.1);
            transition: all 0.3s ease;
        }

        .info-badge.online {
            background: rgba(34, 197, 94, 0.2);
            border-color: rgba(34, 197, 94, 0.3);
            color: #22c55e;
        }

        .info-badge.offline {
            background: rgba(239, 68, 68, 0.2);
            border-color: rgba(239, 68, 68, 0.3);
            color: #ef4444;
        }

        /* ===== DASHBOARD GRID ===== */
        .dashboard-grid {
            display: grid;
            grid-template-columns: 2fr 1fr;
            gap: 20px;
            margin-bottom: 20px;
        }

        .card {
            background: rgba(15, 23, 42, 0.8);
            backdrop-filter: blur(20px);
            border: 1px solid rgba(30, 58, 138, 0.3);
            border-radius: 12px;
            padding: 24px;
            box-shadow: 0 4px 16px rgba(0, 0, 0, 0.3);
            transition: all 0.3s ease;
        }

        .card:hover {
            border-color: rgba(59, 130, 246, 0.5);
            box-shadow: 0 8px 24px rgba(30, 58, 138, 0.2);
        }

        .card-header {
            display: flex;
            align-items: center;
            gap: 12px;
            margin-bottom: 20px;
            padding-bottom: 16px;
            border-bottom: 1px solid rgba(30, 58, 138, 0.3);
        }

        .card-icon {
            width: 36px;
            height: 36px;
            background: linear-gradient(135deg, #1e40af, #3b82f6);
            border-radius: 8px;
            display: flex;
            align-items: center;
            justify-content: center;
            font-size: 18px;
        }

        .card-title {
            font-size: 16px;
            font-weight: 600;
            color: #e0e7ff;
            text-transform: uppercase;
            letter-spacing: 0.5px;
        }

        /* ===== TAKT TIME SECTION ===== */
        .takt-main {
            display: grid;
            grid-template-columns: 1fr 1fr;
            gap: 20px;
        }

        .takt-display-box {
            background: linear-gradient(135deg, rgba(30, 58, 138, 0.3), rgba(30, 64, 175, 0.2));
            border: 2px solid rgba(59, 130, 246, 0.3);
            border-radius: 10px;
            padding: 24px;
            text-align: center;
        }

        .takt-label {
            font-size: 12px;
            color: #94a3b8;
            text-transform: uppercase;
            letter-spacing: 1px;
            margin-bottom: 12px;
        }

        .takt-value {
            font-size: 56px;
            font-weight: 800;
            color: #60a5fa;
            font-family: 'Courier New', monospace;
            text-shadow: 0 0 20px rgba(96, 165, 250, 0.3);
        }

        .takt-status {
            display: flex;
            align-items: center;
            justify-content: center;
            gap: 12px;
            margin-top: 16px;
            padding: 10px;
            background: rgba(0, 0, 0, 0.2);
            border-radius: 8px;
        }

        .status-dot {
            width: 12px;
            height: 12px;
            border-radius: 50%;
            background: #475569;
            position: relative;
        }

        .status-dot.active {
            background: #22c55e;
            box-shadow: 0 0 16px rgba(34, 197, 94, 0.6);
            animation: pulse 2s infinite;
        }

        @keyframes pulse {
            0%, 100% { opacity: 1; }
            50% { opacity: 0.5; }
        }

        .status-text {
            font-size: 13px;
            font-weight: 600;
            color: #94a3b8;
        }

        .status-text.active {
            color: #22c55e;
        }

        .takt-controls {
            display: flex;
            flex-direction: column;
            gap: 12px;
        }

        .control-btn {
            padding: 14px 20px;
            border: none;
            border-radius: 8px;
            font-weight: 600;
            font-size: 14px;
            cursor: pointer;
            transition: all 0.2s ease;
            text-transform: uppercase;
            letter-spacing: 0.5px;
            display: flex;
            align-items: center;
            justify-content: center;
            gap: 8px;
        }

        .btn-start {
            background: linear-gradient(135deg, #059669 0%, #10b981 100%);
            color: white;
            box-shadow: 0 4px 12px rgba(16, 185, 129, 0.3);
        }

        .btn-start:hover:not(:disabled) {
            transform: translateY(-2px);
            box-shadow: 0 6px 16px rgba(16, 185, 129, 0.4);
        }

        .btn-stop {
            background: linear-gradient(135deg, #dc2626 0%, #ef4444 100%);
            color: white;
            box-shadow: 0 4px 12px rgba(239, 68, 68, 0.3);
        }

        .btn-stop:hover:not(:disabled) {
            transform: translateY(-2px);
            box-shadow: 0 6px 16px rgba(239, 68, 68, 0.4);
        }

        .btn-reset {
            background: linear-gradient(135deg, #1e40af 0%, #3b82f6 100%);
            color: white;
            box-shadow: 0 4px 12px rgba(59, 130, 246, 0.3);
        }

        .btn-reset:hover:not(:disabled) {
            transform: translateY(-2px);
            box-shadow: 0 6px 16px rgba(59, 130, 246, 0.4);
        }

        .control-btn:disabled {
            opacity: 0.4;
            cursor: not-allowed;
            transform: none !important;
        }

        .takt-info {
            margin-top: 16px;
            padding: 12px;
            background: rgba(30, 58, 138, 0.2);
            border-left: 3px solid #3b82f6;
            border-radius: 4px;
            font-size: 12px;
            color: #94a3b8;
        }

        /* ===== QTY COUNTER ===== */
        .qty-display {
            background: linear-gradient(135deg, rgba(30, 58, 138, 0.3), rgba(30, 64, 175, 0.2));
            border: 2px solid rgba(59, 130, 246, 0.3);
            border-radius: 10px;
            padding: 32px;
            text-align: center;
            margin-bottom: 20px;
        }

        .qty-label {
            font-size: 12px;
            color: #94a3b8;
            text-transform: uppercase;
            letter-spacing: 1px;
            margin-bottom: 16px;
        }

        .qty-value {
            font-size: 72px;
            font-weight: 800;
            color: #60a5fa;
            font-family: 'Courier New', monospace;
            text-shadow: 0 0 30px rgba(96, 165, 250, 0.4);
            line-height: 1;
        }

        .qty-controls {
            display: grid;
            grid-template-columns: 1fr 1fr;
            gap: 12px;
        }

        /* ===== OEE INDICATORS ===== */
        .oee-section {
            grid-column: 1 / -1;
        }

        .oee-indicators {
            display: grid;
            grid-template-columns: repeat(3, 1fr);
            gap: 16px;
            margin-bottom: 20px;
        }

        .oee-indicator {
            background: rgba(15, 23, 42, 0.6);
            border: 1px solid rgba(30, 58, 138, 0.3);
            border-radius: 10px;
            padding: 20px;
            text-align: center;
            position: relative;
            transition: all 0.3s ease;
        }

        .oee-indicator::before {
            content: '';
            position: absolute;
            top: 0;
            left: 0;
            right: 0;
            height: 3px;
            border-radius: 10px 10px 0 0;
        }

        .oee-indicator.availability::before {
            background: linear-gradient(90deg, #dc2626, #ef4444);
        }

        .oee-indicator.performance::before {
            background: linear-gradient(90deg, #d97706, #f59e0b);
        }

        .oee-indicator.quality::before {
            background: linear-gradient(90deg, #059669, #10b981);
        }

        .oee-indicator.active {
            background: rgba(30, 58, 138, 0.4);
            border-color: rgba(59, 130, 246, 0.6);
            box-shadow: 0 8px 24px rgba(0, 0, 0, 0.3);
        }

        .oee-indicator-icon {
            width: 48px;
            height: 48px;
            margin: 0 auto 12px;
            border-radius: 50%;
            display: flex;
            align-items: center;
            justify-content: center;
            font-size: 24px;
            background: rgba(30, 58, 138, 0.3);
        }

        .oee-indicator.availability .oee-indicator-icon {
            background: rgba(220, 38, 38, 0.2);
            color: #ef4444;
        }

        .oee-indicator.performance .oee-indicator-icon {
            background: rgba(217, 119, 6, 0.2);
            color: #f59e0b;
        }

        .oee-indicator.quality .oee-indicator-icon {
            background: rgba(5, 150, 105, 0.2);
            color: #10b981;
        }

        .oee-indicator-label {
            font-size: 13px;
            color: #94a3b8;
            text-transform: uppercase;
            letter-spacing: 0.5px;
            margin-bottom: 8px;
        }

        .oee-indicator-desc {
            font-size: 12px;
            color: #64748b;
            line-height: 1.4;
        }

        /* ===== CALCULATOR ===== */
        .calc-grid {
            display: grid;
            grid-template-columns: repeat(auto-fit, minmax(200px, 1fr));
            gap: 16px;
            margin-bottom: 24px;
        }

        .input-group {
            display: flex;
            flex-direction: column;
            gap: 8px;
        }

        .input-group label {
            font-size: 12px;
            color: #94a3b8;
            font-weight: 500;
            text-transform: uppercase;
            letter-spacing: 0.5px;
        }

        .input-group input {
            padding: 12px 14px;
            background: rgba(30, 58, 138, 0.2);
            border: 1px solid rgba(30, 58, 138, 0.3);
            border-radius: 8px;
            color: #e0e7ff;
            font-size: 15px;
            font-weight: 600;
            font-family: 'Courier New', monospace;
            transition: all 0.3s ease;
        }

        .input-group input:focus {
            outline: none;
            border-color: #3b82f6;
            background: rgba(30, 58, 138, 0.3);
            box-shadow: 0 0 0 3px rgba(59, 130, 246, 0.1);
        }

        .results-grid {
            display: grid;
            grid-template-columns: repeat(4, 1fr);
            gap: 16px;
        }

        .result-box {
            background: rgba(30, 58, 138, 0.2);
            border: 1px solid rgba(30, 58, 138, 0.3);
            border-radius: 10px;
            padding: 20px;
            text-align: center;
            position: relative;
            overflow: hidden;
        }

        .result-box::before {
            content: '';
            position: absolute;
            top: 0;
            left: 0;
            right: 0;
            height: 3px;
        }

        .result-box.avail::before {
            background: linear-gradient(90deg, #dc2626, #ef4444);
        }

        .result-box.perf::before {
            background: linear-gradient(90deg, #d97706, #f59e0b);
        }

        .result-box.qual::before {
            background: linear-gradient(90deg, #059669, #10b981);
        }

        .result-box.oee::before {
            background: linear-gradient(90deg, #1e40af, #3b82f6);
        }

        .result-label {
            font-size: 11px;
            color: #94a3b8;
            text-transform: uppercase;
            letter-spacing: 0.5px;
            margin-bottom: 8px;
        }

        .result-value {
            font-size: 32px;
            font-weight: 800;
            color: #e0e7ff;
            font-family: 'Courier New', monospace;
        }

        /* ===== FOOTER ===== */
        .footer {
            text-align: center;
            padding: 24px;
            margin-top: 32px;
            border-top: 1px solid rgba(30, 58, 138, 0.3);
            color: #64748b;
            font-size: 13px;
        }

        .footer a {
            color: #3b82f6;
            text-decoration: none;
            font-weight: 500;
            transition: color 0.3s;
        }

        .footer a:hover {
            color: #60a5fa;
        }

        /* ===== CUSTOM MODAL/POPUP ===== */
        .modal-overlay {
            display: none;
            position: fixed;
            top: 0;
            left: 0;
            right: 0;
            bottom: 0;
            background: rgba(0, 0, 0, 0.8);
            z-index: 9999;
            animation: fadeIn 0.2s ease;
        }

        .modal-overlay.show {
            display: flex;
            align-items: center;
            justify-content: center;
        }

        @keyframes fadeIn {
            from { opacity: 0; }
            to { opacity: 1; }
        }

        .modal-box {
            background: #2d2d2d;
            border-radius: 12px;
            padding: 32px 28px;
            max-width: 480px;
            width: 90%;
            box-shadow: 0 24px 48px rgba(0, 0, 0, 0.6);
            animation: slideUp 0.3s ease;
            text-align: center;
        }

        @keyframes slideUp {
            from {
                opacity: 0;
                transform: translateY(30px) scale(0.95);
            }
            to {
                opacity: 1;
                transform: translateY(0) scale(1);
            }
        }

        .modal-icon {
            font-size: 48px;
            margin-bottom: 16px;
            display: block;
        }

        .modal-title {
            font-size: 24px;
            font-weight: 700;
            color: #fbbf24;
            margin: 0 0 16px 0;
        }

        .modal-message {
            font-size: 16px;
            color: #e5e5e5;
            line-height: 1.5;
            margin: 0 0 28px 0;
        }

        .modal-buttons {
            display: grid;
            grid-template-columns: 1fr 1fr;
            gap: 12px;
        }

        .modal-btn {
            padding: 14px 24px;
            border: none;
            border-radius: 8px;
            font-weight: 700;
            font-size: 16px;
            cursor: pointer;
            transition: all 0.2s ease;
        }

        .modal-btn-cancel {
            background: #ef4444;
            color: white;
        }

        .modal-btn-cancel:hover {
            background: #dc2626;
            transform: translateY(-2px);
            box-shadow: 0 4px 12px rgba(239, 68, 68, 0.4);
        }

        .modal-btn-confirm {
            background: #22c55e;
            color: white;
        }

        .modal-btn-confirm:hover {
            background: #16a34a;
            transform: translateY(-2px);
            box-shadow: 0 4px 12px rgba(34, 197, 94, 0.4);
        }

        /* ===== RESPONSIVE ===== */
        @media (max-width: 1200px) {
            .dashboard-grid {
                grid-template-columns: 1fr;
            }
        }

        @media (max-width: 768px) {
            .header-content {
                flex-direction: column;
                gap: 16px;
            }

            .header-info {
                flex-direction: column;
                width: 100%;
                gap: 8px;
            }

            .info-badge {
                width: 100%;
                text-align: center;
            }

            .takt-main {
                grid-template-columns: 1fr;
            }

            .qty-controls,
            .results-grid {
                grid-template-columns: 1fr;
            }

            .oee-indicators {
                grid-template-columns: 1fr;
            }

            .qty-value {
                font-size: 48px;
            }

            .takt-value {
                font-size: 42px;
            }
        }
    </style>
</head>
<body>
    <!-- CUSTOM MODAL -->
    <div class="modal-overlay" id="modalOverlay">
        <div class="modal-box">
            <div class="modal-icon" id="modalIcon">⚠️</div>
            <h2 class="modal-title" id="modalTitle">Konfirmasi Reset</h2>
            <p class="modal-message" id="modalMessage">Apakah Anda yakin?</p>
            <div class="modal-buttons">
                <button class="modal-btn modal-btn-cancel" onclick="closeModal()">Batal</button>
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
                        <div class="header-subtitle">Overall Equipment Effectiveness Monitor</div>
                    </div>
                </div>
                <div class="header-info">
                    <div class="info-badge">🔧 v1.2 Pro</div>
                    <div class="info-badge" id="connectionStatus">📡 CHECKING...</div>
                </div>
            </div>
        </div>

        <div class="dashboard-grid">
            <!-- TAKT TIME CONTROL -->
            <div class="card">
                <div class="card-header">
                    <div class="card-icon">⏱️</div>
                    <div class="card-title">Takt Time Control</div>
                </div>
                <div class="takt-main">
                    <div class="takt-display-box">
                        <div class="takt-label">Takt Time Counter</div>
                        <div class="takt-value" id="taktDisplay">0</div>
                        <div class="takt-status">
                            <div class="status-dot" id="taktIndicator"></div>
                            <div class="status-text" id="taktStatus">OFFLINE</div>
                        </div>
                    </div>
                    <div class="takt-controls">
                        <button class="control-btn btn-start" id="btnStart" onclick="startTaktTime()">
                            ▶ Start
                        </button>
                        <button class="control-btn btn-stop" id="btnStop" onclick="stopTaktTime()" disabled>
                            ⏸ Stop
                        </button>
                        <button class="control-btn btn-reset" id="btnResetTakt" onclick="resetTaktTime()">
                            🔄 Reset
                        </button>
                    </div>
                </div>
                <div class="takt-info">
                    ⏰ <strong>Auto Increment:</strong> Takt Time bertambah +1 setiap 60 detik
                </div>
            </div>

            <!-- QTY COUNTER -->
            <div class="card">
                <div class="card-header">
                    <div class="card-icon">📦</div>
                    <div class="card-title">QTY Counter</div>
                </div>
                <div class="qty-display">
                    <div class="qty-label">Total Quantity</div>
                    <div class="qty-value" id="qtyDisplay">0</div>
                </div>
                <div class="qty-controls">
                    <button class="control-btn btn-start" onclick="incrementCounter()">
                        ➕ Increment
                    </button>
                    <button class="control-btn btn-reset" onclick="resetCounter()">
                        🔄 Reset
                    </button>
                </div>
            </div>

            <!-- OEE INDICATORS -->
            <div class="card oee-section">
                <div class="card-header">
                    <div class="card-icon">📊</div>
                    <div class="card-title">OEE Visual Monitor</div>
                </div>
                <div class="oee-indicators">
                    <div class="oee-indicator availability" id="availabilityIndicator">
                        <div class="oee-indicator-icon">🔴</div>
                        <div class="oee-indicator-label">Availability</div>
                        <div class="oee-indicator-desc">Net Operating Time / Running Time</div>
                    </div>
                    <div class="oee-indicator performance" id="performanceIndicator">
                        <div class="oee-indicator-icon">🟡</div>
                        <div class="oee-indicator-label">Performance</div>
                        <div class="oee-indicator-desc">Target Output / Actual Output</div>
                    </div>
                    <div class="oee-indicator quality" id="qualityIndicator">
                        <div class="oee-indicator-icon">🟢</div>
                        <div class="oee-indicator-label">Quality</div>
                        <div class="oee-indicator-desc">Actual Output / Good Output</div>
                    </div>
                </div>
            </div>

            <!-- OEE CALCULATOR -->
            <div class="card oee-section">
                <div class="card-header">
                    <div class="card-icon">🧮</div>
                    <div class="card-title">OEE Calculator</div>
                </div>
                <div class="calc-grid">
                    <div class="input-group">
                        <label>Net Operating Time (min)</label>
                        <input type="number" id="netOp" value="480" oninput="calculate()">
                    </div>
                    <div class="input-group">
                        <label>Running Time (min)</label>
                        <input type="number" id="running" value="432" oninput="calculate()">
                    </div>
                    <div class="input-group">
                        <label>Target Output (units)</label>
                        <input type="number" id="target" value="500" oninput="calculate()">
                    </div>
                    <div class="input-group">
                        <label>Actual Output (units)</label>
                        <input type="number" id="actual" value="475" oninput="calculate()">
                    </div>
                    <div class="input-group">
                        <label>Good Output (units)</label>
                        <input type="number" id="good" value="472" oninput="calculate()">
                    </div>
                </div>
                <div class="results-grid">
                    <div class="result-box avail">
                        <div class="result-label">🔴 Availability</div>
                        <div class="result-value" id="availResult">90.0%</div>
                    </div>
                    <div class="result-box perf">
                        <div class="result-label">🟡 Performance</div>
                        <div class="result-value" id="perfResult">95.0%</div>
                    </div>
                    <div class="result-box qual">
                        <div class="result-label">🟢 Quality</div>
                        <div class="result-value" id="qualResult">99.4%</div>
                    </div>
                    <div class="result-box oee">
                        <div class="result-label">⭐ Overall OEE</div>
                        <div class="result-value" id="oeeResult">85.0%</div>
                    </div>
                </div>
            </div>
        </div>

        <!-- FOOTER -->
        <div class="footer">
            <p><strong>© 2025 OEE Dashboard System Pro</strong></p>
            <p>Industrial Manufacturing Monitor | <a href="/update">🔧 Firmware Update</a></p>
        </div>
    </div>

    <script>
    let modalCallback = null;
    let isOnline = false;  // ✅ START dengan OFFLINE
    let reconnectAttempts = 0;
    const maxReconnectAttempts = 3;

    function showModal(title, message, icon, confirmText) {
        return new Promise((resolve) => {
            document.getElementById('modalTitle').textContent = title;
            document.getElementById('modalMessage').textContent = message;
            document.getElementById('modalIcon').textContent = icon;
            document.getElementById('modalConfirmBtn').textContent = confirmText;
            
            document.getElementById('modalOverlay').classList.add('show');
            modalCallback = resolve;
        });
    }

    function closeModal() {
        document.getElementById('modalOverlay').classList.remove('show');
        if (modalCallback) {
            modalCallback(false);
            modalCallback = null;
        }
    }

    function confirmAction() {
        document.getElementById('modalOverlay').classList.remove('show');
        if (modalCallback) {
            modalCallback(true);
            modalCallback = null;
        }
    }

    // Close modal when clicking overlay
    document.getElementById('modalOverlay').addEventListener('click', function(e) {
        if (e.target === this) {
            closeModal();
        }
    });

    // ESC key to close modal
    document.addEventListener('keydown', function(e) {
        if (e.key === 'Escape' && document.getElementById('modalOverlay').classList.contains('show')) {
            closeModal();
        }
    });

    // ✅ FUNGSI UPDATE CONNECTION STATUS
    function updateConnectionStatus(online) {
        const statusBadge = document.getElementById('connectionStatus');
        if (online) {
            statusBadge.textContent = '🌐 CONNECTED';
            statusBadge.classList.remove('offline');
            statusBadge.classList.add('online');
            reconnectAttempts = 0;
            isOnline = true;
            console.log('✅ Status: ONLINE');
        } else {
            statusBadge.textContent = '🌐 DISCONNECTED';
            statusBadge.classList.remove('online');
            statusBadge.classList.add('offline');
            isOnline = false;
            console.log('❌ Status: OFFLINE');
        }
    }

    function calculate() {
        const netOp = parseFloat(document.getElementById('netOp').value) || 0;
        const running = parseFloat(document.getElementById('running').value) || 0;
        const target = parseFloat(document.getElementById('target').value) || 0;
        const actual = parseFloat(document.getElementById('actual').value) || 0;
        const good = parseFloat(document.getElementById('good').value) || 0;

        const availability = netOp > 0 ? (running / netOp) * 100 : 0;
        const performance = target > 0 ? (actual / target) * 100 : 0;
        const quality = actual > 0 ? (good / actual) * 100 : 0;
        const oee = (availability * performance * quality) / 10000;

        document.getElementById('availResult').textContent = availability.toFixed(1) + '%';
        document.getElementById('perfResult').textContent = performance.toFixed(1) + '%';
        document.getElementById('qualResult').textContent = quality.toFixed(1) + '%';
        document.getElementById('oeeResult').textContent = oee.toFixed(1) + '%';
    }

    function startTaktTime() {
        fetch('/control', {
            method: 'POST',
            headers: {'Content-Type': 'application/x-www-form-urlencoded'},
            body: 'action=takt_start'
        }).then(() => console.log('Takt Time Started'));
    }

    function stopTaktTime() {
        fetch('/control', {
            method: 'POST',
            headers: {'Content-Type': 'application/x-www-form-urlencoded'},
            body: 'action=takt_stop'
        }).then(() => console.log('Takt Time Stopped'));
    }

    async function resetTaktTime() {
        const confirmed = await showModal(
            'Konfirmasi Reset', 
            'Apakah Anda yakin ingin mereset Takt Time ke 0?',
            '⚠️',
            'Ya, Reset'
        );
        
        if (confirmed) {
            fetch('/control', {
                method: 'POST',
                headers: {'Content-Type': 'application/x-www-form-urlencoded'},
                body: 'action=takt_reset'
            }).then(() => console.log('Takt Time Reset'));
        }
    }

    function incrementCounter() {
        fetch('/control', {
            method: 'POST',
            headers: {'Content-Type': 'application/x-www-form-urlencoded'},
            body: 'action=increment'
        }).then(() => console.log('Counter incremented'));
    }

    async function resetCounter() {
        const confirmed = await showModal(
            'Konfirmasi Reset', 
            'Apakah Anda yakin ingin mereset Counter QTY ke 0?',
            '⚠️',
            'Ya, Reset'
        );
        
        if (confirmed) {
            fetch('/control', {
                method: 'POST',
                headers: {'Content-Type': 'application/x-www-form-urlencoded'},
                body: 'action=reset'
            }).then(() => console.log('Counter reset'));
        }
    }

    // ✅ FUNGSI UPDATE STATUS - DENGAN CONNECTION DETECTION
    function updateStatus() {
        fetch('/status', {
            method: 'GET',
            cache: 'no-cache'
        })
        .then(response => {
            if (!response.ok) {
                throw new Error('HTTP error! status: ' + response.status);
            }
            return response.json();
        })
        .then(data => {
            // ✅ KONEKSI BERHASIL - SET ONLINE
            if (!isOnline) {
                updateConnectionStatus(true);
            }
            
            // Update OEE Indicators
            document.querySelectorAll('.oee-indicator').forEach(el => el.classList.remove('active'));
            
            if (data.color === 'red') {
                document.getElementById('availabilityIndicator').classList.add('active');
            } else if (data.color === 'yellow') {
                document.getElementById('performanceIndicator').classList.add('active');
            } else if (data.color === 'green') {
                document.getElementById('qualityIndicator').classList.add('active');
            }

            // Update Takt Time
            const taktIndicator = document.getElementById('taktIndicator');
            const taktStatus = document.getElementById('taktStatus');
            const btnStart = document.getElementById('btnStart');
            const btnStop = document.getElementById('btnStop');
            const taktDisplay = document.getElementById('taktDisplay');

            taktDisplay.textContent = data.takt_time;

            if (data.takt_enabled) {
                taktIndicator.classList.add('active');
                taktStatus.textContent = 'RUNNING';
                taktStatus.classList.add('active');
                btnStart.disabled = true;
                btnStop.disabled = false;
            } else {
                taktIndicator.classList.remove('active');
                taktStatus.textContent = 'OFFLINE';
                taktStatus.classList.remove('active');
                btnStart.disabled = false;
                btnStop.disabled = true;
            }

            // Update QTY Counter
            document.getElementById('qtyDisplay').textContent = data.counter;
        })
        .catch(error => {
            // ❌ KONEKSI GAGAL - INCREMENT RECONNECT ATTEMPTS
            console.error('Connection error:', error);
            
            if (isOnline) {
                reconnectAttempts++;
                console.log('⚠️ Reconnect attempt: ' + reconnectAttempts + '/' + maxReconnectAttempts);
                
                if (reconnectAttempts >= maxReconnectAttempts) {
                    updateConnectionStatus(false);
                }
            }
        });
    }

    // ✅ INITIALIZE SAAT PAGE LOAD
    calculate();
    updateStatus();  // Panggil pertama kali
    setInterval(updateStatus, 1000);  // Update setiap 1 detik
</script>
</body>
</html>
)rawliteral";
  return webPage;
}

/* =========================================================
 *  9️⃣  LOGIN PAGE & AUTHENTICATION
 * ========================================================= */
void handleLoginPage() {
  String html = R"rawliteral(
  <!DOCTYPE html>
  <html lang="id">
  <head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>Firmware Update Access</title>
    <style>
      * { margin: 0; padding: 0; box-sizing: border-box; }
      body { background: #0f0f0f; font-family: 'Segoe UI', Tahoma, Geneva, Verdana, sans-serif; color: #e0e0e0; display: flex; align-items: center; justify-content: center; height: 100vh; padding: 20px; }
      .login-box { background: #1a1a1a; border: 1px solid #333; border-radius: 14px; box-shadow: 0 8px 30px rgba(0,0,0,0.7); padding: 45px 35px; width: 100%; max-width: 380px; text-align: center; animation: fadeIn 0.6s ease; }
      @keyframes fadeIn { from { opacity: 0; transform: translateY(-15px); } to { opacity: 1; transform: translateY(0); } }
      .icon { font-size: 2.5em; margin-bottom: 10px; display: block; color: #60a5fa; }
      h2 { color: #e0e0e0; font-size: 1.6em; font-weight: 600; margin-bottom: 8px; }
      .subtitle { color: #aaa; font-size: 0.9em; margin-bottom: 25px; line-height: 1.4em; }
      input[type="password"] { width: 100%; padding: 12px; border: 2px solid #333; border-radius: 6px; background: #252525; color: #e0e0e0; margin-bottom: 18px; font-size: 1em; text-align: center; transition: border-color 0.3s ease; }
      input[type="password"]:focus { border-color: #3b82f6; outline: none; }
      button { width: 100%; padding: 12px; background: linear-gradient(135deg, #1e3a8a, #3b82f6); border: none; border-radius: 6px; color: white; font-weight: bold; cursor: pointer; transition: all 0.3s ease; font-size: 1em; letter-spacing: 0.5px; }
      button:hover { background: linear-gradient(135deg, #2563eb, #60a5fa); transform: translateY(-2px); box-shadow: 0 4px 15px rgba(59,130,246,0.4); }
      .msg { margin-top: 15px; min-height: 20px; font-size: 0.9em; font-weight: bold; }
      .footer { color: #666; margin-top: 25px; font-size: 0.8em; }
    </style>
  </head>
  <body>
    <div class="login-box">
      <div class="icon">🛡️</div>
      <h2>Firmware Update Access</h2>
      <div class="subtitle">Masukkan password untuk melanjutkan pembaruan firmware.</div>
      <input type="password" id="password" placeholder="••••••••">
      <button id="loginBtn">Lanjutkan</button>
      <div class="msg" id="msg"></div>
      <div class="footer">&copy; 2025 OEE Dashboard</div>
    </div>
    <script>
      function login() {
        const pass = document.getElementById('password').value;
        const msgEl = document.getElementById('msg');
        fetch('/auth', { method: 'POST', headers: {'Content-Type': 'application/x-www-form-urlencoded'}, body: 'password=' + encodeURIComponent(pass) })
        .then(res => res.text())
        .then(txt => {
          if (txt === 'OK') {
            msgEl.style.color = '#4ade80';
            msgEl.textContent = 'Berhasil! Mengalihkan...';
            setTimeout(() => window.location.href = '/update', 800);
          } else {
            msgEl.style.color = '#ef4444';
            msgEl.textContent = '⚠️ Password salah!';
          }
        });
      }
      document.getElementById('loginBtn').addEventListener('click', login);
      document.getElementById('password').addEventListener('keyup', function(event) { if (event.key === 'Enter') { login(); } });
    </script>
  </body>
  </html>
  )rawliteral";

  server.send(200, "text/html", html);
}

void handleAuth() {
  String pass = server.arg("password");
  if (pass == loginPassword) {
    isAuthenticated = true;
    server.send(200, "text/plain", "OK");
  } else {
    isAuthenticated = false;
    server.send(403, "text/plain", "FAIL");
  }
}

/* =========================================================
 *  🔟  UPDATE FIRMWARE PAGE (UI)
 * ========================================================= */
const char* getUpdatePage() {
  static const char updatePage[] PROGMEM = R"rawliteral(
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
        <div class="alert alert-error" id="errorAlert">❌ <span id="errorMessage">Terjadi kesalahan.</span></div>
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
        const fileInput = document.getElementById('firmwareFile');
        const updateBtn = document.getElementById('updateBtn');
        const fileNameEl = document.getElementById('fileName');
        function handleFileSelect() {
            if (fileInput.files && fileInput.files[0]) {
                selectedFile = fileInput.files[0];
                fileNameEl.textContent = selectedFile.name;
                updateBtn.disabled = false;
            } else {
                selectedFile = null;
                fileNameEl.textContent = 'Belum ada file dipilih';
                updateBtn.disabled = true;
            }
        }
        function updateFirmware() {
            if (!selectedFile) return;
            const progressContainer = document.getElementById('progressContainer');
            const progressBar = document.getElementById('progressBar');
            const progressText = document.getElementById('progressText');
            const spinner = document.getElementById('spinner');
            const errorAlert = document.getElementById('errorAlert');
            const successAlert = document.getElementById('successAlert');
            updateBtn.disabled = true;
            progressContainer.style.display = 'block';
            spinner.style.display = 'block';
            errorAlert.style.display = 'none';
            successAlert.style.display = 'none';
            const formData = new FormData();
            formData.append('firmware', selectedFile);
            const xhr = new XMLHttpRequest();
            xhr.upload.addEventListener('progress', function(e) {
                if (e.lengthComputable) {
                    const percentComplete = Math.round((e.loaded / e.total) * 100);
                    progressBar.style.width = percentComplete + '%';
                    progressBar.textContent = percentComplete + '%';
                    progressText.textContent = 'Mengunggah: ' + percentComplete + '%';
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
        }
        fileInput.addEventListener('change', handleFileSelect);
        updateBtn.addEventListener('click', updateFirmware);
    </script>
</body>
</html>
)rawliteral";
  return updatePage;
}

/* =========================================================
 *  1️⃣1️⃣ SETUP PROGRAM
 * ========================================================= */
void setup() {
  Serial.begin(115200);
  Wire.begin(4, 5); // SDA=4, SCL=5
  lcd.init();
  lcd.backlight();
  EEPROM.begin(32);

  // Load data dari EEPROM
  EEPROM.get(EEPROM_COUNTER_ADDR, counter);
  if (counter > MAX_COUNTER || counter < 0) counter = 0;
  EEPROM.get(EEPROM_TAKT_COUNTER_ADDR, taktTimeCounter);
  if (taktTimeCounter > MAX_TAKT_TIME || taktTimeCounter < 0) taktTimeCounter = 0;
  taktTimeEnabled = (EEPROM.read(EEPROM_TAKT_STATE_ADDR) == 1);

  // Setup pin mode
  pinMode(BUTTON_RED, INPUT_PULLUP);
  pinMode(BUTTON_YELLOW, INPUT_PULLUP);
  pinMode(BUTTON_GREEN, INPUT_PULLUP);
  pinMode(BUTTON_COUNTER, INPUT_PULLUP);
  pinMode(LED_RED, OUTPUT);
  pinMode(LED_YELLOW, OUTPUT);
  pinMode(LED_GREEN, OUTPUT);
  digitalWrite(LED_RED, LOW);
  digitalWrite(LED_YELLOW, LOW);
  digitalWrite(LED_GREEN, LOW);

  // Setup WiFi Access Point
  WiFi.mode(WIFI_AP);
  WiFi.softAP(ap_ssid, ap_password);
  IPAddress local_ip(192, 168, 4, 1);
  WiFi.softAPConfig(local_ip, local_ip, IPAddress(255, 255, 255, 0));
  dnsServer.start(DNS_PORT, "*", WiFi.softAPIP());
  Serial.println("WiFi AP Started: " + String(ap_ssid));
  Serial.print("IP Address: "); Serial.println(WiFi.softAPIP());

  // Setup Web Server Endpoints
  server.on("/", HTTP_GET, handleRoot);
  server.on("/login", HTTP_GET, handleLoginPage);
  server.on("/auth", HTTP_POST, handleAuth);
  server.on("/update", HTTP_GET, handleUpdatePage);
  server.on("/status", HTTP_GET, handleStatus);
  server.on("/control", HTTP_POST, handleControl);
  server.on("/reset_availability", HTTP_POST, handleResetAvailability);
  server.on("/reset_performance", HTTP_POST, handleResetPerformance);
  server.on("/reset_quality", HTTP_POST, handleResetQuality);
  server.onNotFound(handleNotFound);
  
  httpUpdater.setup(&server);
  server.begin();
  Serial.println("HTTP server started");

  // Tampilan splash di LCD
  lcd.setCursor(0, 0); lcd.print("    SITD-KSDI    ");
  delay(2000);
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print("  OEE ver.1.2   ");
  lcd.setCursor(0, 1); lcd.print("    Ready...    ");
  delay(2000);
  lcd.clear();

  updateLCDDisplay();
  lastTaktTime = millis();
  lastStateChangeMillis = millis(); // Inisialisasi timer durasi
}

/* =========================================================
 *  1️⃣2️⃣ LOOP PROGRAM
 * ========================================================= */
void loop() {
  dnsServer.processNextRequest();
  server.handleClient();
  handleTaktTime();
  handlePhysicalButtons();
  handleEEPROMSave();
}

/* =========================================================
 *  1️⃣3️⃣ TAKT TIME & EEPROM HANDLERS
 * ========================================================= */
void handleTaktTime() {
  if (!taktTimeEnabled) return;
  unsigned long currentMillis = millis();
  if (currentMillis - lastTaktTime >= TAKT_TIME_INTERVAL) {
    lastTaktTime = currentMillis;
    if (taktTimeCounter < MAX_TAKT_TIME) {
      taktTimeCounter++;
      needEEPROMSave = true;
      lastEEPROMSave = currentMillis;
      updateLCDDisplay();
    }
  }
}

void handleEEPROMSave() {
  if (!needEEPROMSave) return;
  if (millis() - lastEEPROMSave >= EEPROM_SAVE_DELAY) {
    EEPROM.put(EEPROM_COUNTER_ADDR, counter);
    EEPROM.put(EEPROM_TAKT_COUNTER_ADDR, taktTimeCounter);
    EEPROM.commit();
    needEEPROMSave = false;
    Serial.println("Data saved to EEPROM");
  }
}

/* =========================================================
 *  1️⃣4️⃣ HANDLER TOMBOL FISIK (REFACTORED)
 * ========================================================= */
void handleButtonPress(Button &button) {
  unsigned long now = millis();
  // Jika tombol yang sama ditekan dua kali dengan cepat (double click) dan state-nya sedang aktif, matikan.
  if ((now - button.lastClickTime < DOUBLE_CLICK_DELAY) && (currentState == button.stateToSet)) {
    setState(STATE_OFF);
  } else {
    // Jika tidak, set state sesuai tombol yang ditekan.
    setState(button.stateToSet);
  }
  button.lastClickTime = now;
}

void handlePhysicalButtons() {
  unsigned long now = millis();

  // Loop melalui semua tombol warna
  for (int i = 0; i < 3; i++) {
    bool reading = digitalRead(colorButtons[i].pin);
    if (reading != colorButtons[i].lastState && (now - colorButtons[i].lastDebounceTime) > DEBOUNCE_DELAY) {
      colorButtons[i].lastDebounceTime = now;
      if (reading == LOW) {
        handleButtonPress(colorButtons[i]);
      }
    }
    colorButtons[i].lastState = reading;
  }
  
  // Logika untuk tombol counter (tidak berubah)
  bool counterState = digitalRead(BUTTON_COUNTER);
  if (counterState != lastCounterState && (now - lastDebounceCounter) > DEBOUNCE_DELAY) {
    lastDebounceCounter = now;
    if (counterState == LOW) { 
      counterButtonPressTime = now; 
      counterButtonPressed = true; 
    } else { 
      if (counterButtonPressed) { 
        if (now - counterButtonPressTime >= LONG_PRESS_DURATION) {
          handleCounterReset(); 
        } else {
          handleCounterButton(); 
        }
        counterButtonPressed = false; 
      } 
    }
  }
  if (counterButtonPressed && (now - counterButtonPressTime >= LONG_PRESS_DURATION)) { 
    handleCounterReset(); 
    counterButtonPressed = false; 
  }
  lastCounterState = counterState;
}

/* =========================================================
 *  1️⃣5️⃣ WEB SERVER HANDLERS
 * ========================================================= */
void handleRoot() { server.send(200, "text/html", getWebPage()); }

void handleStatus() {
  unsigned long now = millis();
  unsigned long liveElapsed = now - lastStateChangeMillis;
  unsigned long totalRed = redStateDuration;
  unsigned long totalYellow = yellowStateDuration;
  unsigned long totalGreen = greenStateDuration;

  // Tambahkan durasi yang sedang berjalan ke total
  switch (currentState) {
    case STATE_AVAILABILITY: totalRed += liveElapsed; break;
    case STATE_PERFORMANCE:  totalYellow += liveElapsed; break;
    case STATE_QUALITY:      totalGreen += liveElapsed; break;
    default: break;
  }

  String colorStr = "off";
  switch (currentState) {
    case STATE_AVAILABILITY: colorStr = "red"; break;
    case STATE_PERFORMANCE:  colorStr = "yellow"; break;
    case STATE_QUALITY:      colorStr = "green"; break;
    default: break;
  }

  String json = "{";
  json += "\"counter\":" + String(counter) + ",";
  json += "\"takt_time\":" + String(taktTimeCounter) + ",";
  json += "\"takt_enabled\":" + String(taktTimeEnabled ? "true" : "false") + ",";
  json += "\"availabilityTime\":\"" + formatDuration(totalRed) + "\",";
  json += "\"performanceTime\":\"" + formatDuration(totalYellow) + "\",";
  json += "\"qualityTime\":\"" + formatDuration(totalGreen) + "\",";
  json += "\"color\":\"" + colorStr + "\"}";
  server.send(200, "application/json", json);
}

void handleControl() {
  String action = server.arg("action");
  if (action == "takt_start") { taktTimeEnabled = true; lastTaktTime = millis(); EEPROM.write(EEPROM_TAKT_STATE_ADDR, 1); }
  else if (action == "takt_stop") { taktTimeEnabled = false; EEPROM.write(EEPROM_TAKT_STATE_ADDR, 0); }
  else if (action == "takt_reset") { taktTimeCounter = 0; needEEPROMSave = true; lastEEPROMSave = millis(); }
  EEPROM.commit();
  updateLCDDisplay();
  server.send(200, "text/plain", "OK");
}

void handleUpdatePage() {
  if (!isAuthenticated) { server.sendHeader("Location", "/login", true); server.send(302, "text/plain", ""); return; }
  server.send(200, "text/html", getUpdatePage());
}

void handleNotFound() { server.sendHeader("Location", "/", true); server.send(302, "text/plain", ""); }

/* =========================================================
 *  1️⃣6️⃣ HELPER FUNCTIONS (REFACTORED)
 * ========================================================= */
void handleResetAvailability() {
  redStateDuration = 0;
  if (currentState == STATE_AVAILABILITY) lastStateChangeMillis = millis();
  server.send(200, "text/plain", "OK");
  Serial.println("Availability (Red) Timer reset.");
}

void handleResetPerformance() {
  yellowStateDuration = 0;
  if (currentState == STATE_PERFORMANCE) lastStateChangeMillis = millis();
  server.send(200, "text/plain", "OK");
  Serial.println("Performance (Yellow) Timer reset.");
}

void handleResetQuality() {
  greenStateDuration = 0;
  if (currentState == STATE_QUALITY) lastStateChangeMillis = millis();
  server.send(200, "text/plain", "OK");
  Serial.println("Quality (Green) Timer reset.");
}

String formatDuration(unsigned long ms) {
  unsigned long seconds = ms / 1000;
  unsigned long minutes = seconds / 60;
  unsigned long hours = minutes / 60;
  char timeStr[9];
  sprintf(timeStr, "%02lu:%02lu:%02lu", hours, minutes % 60, seconds % 60);
  return String(timeStr);
}

// Fungsi terpusat untuk mengubah state sistem
void setState(OeeState newState) {
  unsigned long now = millis();
  unsigned long elapsed = now - lastStateChangeMillis;

  // Simpan durasi state sebelumnya sebelum berganti
  switch (currentState) {
    case STATE_AVAILABILITY: redStateDuration += elapsed; break;
    case STATE_PERFORMANCE:  yellowStateDuration += elapsed; break;
    case STATE_QUALITY:      greenStateDuration += elapsed; break;
    default: break; // Tidak melakukan apa-apa jika state OFF
  }

  // Set state baru
  currentState = newState;
  lastStateChangeMillis = now;

  // Update LED berdasarkan state baru
  digitalWrite(LED_RED,    (currentState == STATE_AVAILABILITY));
  digitalWrite(LED_YELLOW, (currentState == STATE_PERFORMANCE));
  digitalWrite(LED_GREEN,  (currentState == STATE_QUALITY));

  // Update tampilan LCD
  updateLCDDisplay();
  
  Serial.print("State changed to: ");
  Serial.println(newState);
}

/* =========================================================
 *   1️⃣7️⃣ DISPLAY HANDLING (LCD - REFACTORED)
 * ========================================================= */
void updateLCDDisplay() {
  lcd.setCursor(0, 0);
  lcd.printf("T:%-6lu C:%-6lu", taktTimeCounter, counter);
  lcd.setCursor(0, 1);
  lcd.print("S:");
  
  switch (currentState) {
    case STATE_AVAILABILITY: lcd.print("MAINTENANCE  "); break;
    case STATE_PERFORMANCE:  lcd.print("PRODUCTION   "); break;
    case STATE_QUALITY:      lcd.print("QUALITY      "); break;
    default:                 lcd.print("---          "); break;
  }
}

/* =========================================================
 *  1️⃣8️⃣ HANDLER TOMBOL COUNTER
 * ========================================================= */
void handleCounterButton() {
  if (counter < MAX_COUNTER) {
    counter++;
    needEEPROMSave = true;
    lastEEPROMSave = millis();
  }
  updateLCDDisplay();
}

void handleCounterReset() {
  counter = 0;
  needEEPROMSave = true;
  lastEEPROMSave = millis();
  updateLCDDisplay();
}