/*******************************************************
 * PROJECT : OEE Dashboard v3.0 - Sistem Industri
 * BOARD   : ESP32-S3
 * LCD     : 16x2 I2C (alamat 0x27)
 * AUTHOR  : Andri_Uhuy
 * DATE    : 2026
 * VERSION : 3.0 - Hybrid Sensor + Switch Logic
 *
 * PIN MAP:
 *   Pin 7  -> SENSOR_QTY   (Proximity/IR - hitung produk)
 *   Pin 18 -> SWITCH_MESIN (Tombol/Saklar - trigger downtime)
 *   Pin 4  -> LED_RED      (Indikator Downtime)
 *   Pin 6  -> LED_GREEN    (Indikator Running)
 *   Pin 8  -> SDA (I2C LCD)
 *   Pin 9  -> SCL (I2C LCD)
 *******************************************************/

#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Update.h>
#include <DNSServer.h>
#include <EEPROM.h>

/* =========================================================
 * 1. KONFIGURASI WIFI & WEBSERVER
 * ========================================================= */
const char* ap_ssid     = "OEE-Dashboard-S3";
const char* ap_password = "12345678";
const byte  DNS_PORT    = 53;

WebServer server(80);
DNSServer dnsServer;

/* =========================================================
 * 2. KONFIGURASI LCD
 * ========================================================= */
#define LCD_ADDR 0x27
#define LCD_COLS 16
#define LCD_ROWS 2
LiquidCrystal_I2C lcd(LCD_ADDR, LCD_COLS, LCD_ROWS);

/* =========================================================
 * 3. PIN DEFINITIONS
 * ========================================================= */
#define SDA_PIN       8
#define SCL_PIN       9

#define SENSOR_QTY    7    // Sensor proximity/IR hitung produk
#define SWITCH_MESIN  18   // Saklar mesin (LOW = Downtime, HIGH = Running)

#define LED_RED       4    // Indikator Downtime
#define LED_GREEN     6    // Indikator Running

/* =========================================================
 * 4. KONFIGURASI DEBOUNCE & TAKT TIME
 * ========================================================= */
const unsigned long DEBOUNCE_DELAY    = 50;
const unsigned long TAKT_TIME_MS      = 30000; // Target 1 produk per 30 detik
const unsigned long MAX_COUNTER       = 9999999UL;
const unsigned long EEPROM_SAVE_DELAY = 2000;

/* =========================================================
 * 5. ENUM & STATE MESIN
 * ========================================================= */
enum MachineState {
  STATE_RUNNING,   // Mesin berjalan normal (Operating Time)
  STATE_DOWNTIME   // Mesin berhenti/error (Unplanned Downtime)
};

MachineState currentState = STATE_RUNNING;

/* =========================================================
 * 6. VARIABEL GLOBAL
 * ========================================================= */
// Counters & timers
unsigned long actualOutput   = 0;   // Jumlah produk dari sensor
unsigned long defectCount    = 0;   // Reject/cacat dari operator

// Durasi waktu (dalam milidetik)
unsigned long operatingTime  = 0;   // Total Operating Time
unsigned long downtimeTotal  = 0;   // Total Unplanned Downtime
unsigned long lastStateChangeMillis = 0;

// Takt Time (untuk hitung Target Output)
unsigned long targetOutput   = 0;
unsigned long sessionStartMs = 0;   // Waktu mulai shift/sesi

// Debounce sensor & switch
unsigned long lastDebounceQty    = 0;
bool          lastQtyState       = HIGH;

unsigned long lastDebounceSwitch = 0;
bool          lastSwitchState    = HIGH;
bool          switchInitialized  = false;

// EEPROM save
bool          needEEPROMSave = false;
unsigned long lastEEPROMSaveMs = 0;

/* =========================================================
 * 7. EEPROM ADDRESS MAP
 *   0-3  : actualOutput (unsigned long, 4 bytes)
 *   4-7  : operatingTime (unsigned long, 4 bytes)
 *   8-11 : downtimeTotal (unsigned long, 4 bytes)
 *   12-15: defectCount (unsigned long, 4 bytes)
 *   16   : currentState (byte, 1 byte)
 * ========================================================= */
#define ADDR_OUTPUT    0
#define ADDR_OPTIME    4
#define ADDR_DOWNTIME  8
#define ADDR_DEFECT    12
#define ADDR_STATE     16
#define EEPROM_SIZE    20

/* =========================================================
 * 8. FORWARD DECLARATIONS
 * ========================================================= */
void handleRoot();
void handleStatus();
void handleControl();
void handleLoginPage();
void handleAuth();
void handleUpdatePage();
String getWebPage();
String getLoginPage();
String getUpdatePage();
String formatDuration(unsigned long ms);
void setState(MachineState newState);
void updateLCDDisplay();
void saveToEEPROM();
void loadFromEEPROM();

/* =========================================================
 * 9. SETUP
 * ========================================================= */
void setup() {
  Serial.begin(115200);
  delay(500);

  // Init I2C & LCD
  Wire.begin(SDA_PIN, SCL_PIN);
  lcd.init();
  lcd.backlight();
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print("  OEE PRO v3.0  ");
  lcd.setCursor(0, 1); lcd.print("  Initializing  ");

  // Init EEPROM
  EEPROM.begin(EEPROM_SIZE);
  loadFromEEPROM();

  // Init Pins
  pinMode(SENSOR_QTY,   INPUT_PULLUP);
  pinMode(SWITCH_MESIN, INPUT_PULLUP);
  pinMode(LED_RED,      OUTPUT);
  pinMode(LED_GREEN,    OUTPUT);

  // Baca state awal switch mesin
  bool initSwitch = digitalRead(SWITCH_MESIN);
  lastSwitchState = initSwitch;
  if (initSwitch == LOW) {
    currentState = STATE_DOWNTIME;
  } else {
    currentState = STATE_RUNNING;
  }
  updateLEDs();

  // Init WiFi AP
  WiFi.softAP(ap_ssid, ap_password);
  Serial.print("AP IP: ");
  Serial.println(WiFi.softAPIP());

  // DNS Captive Portal
  dnsServer.start(DNS_PORT, "*", WiFi.softAPIP());

  // Register routes
  server.on("/",        HTTP_GET,  handleRoot);
  server.on("/status",  HTTP_GET,  handleStatus);
  server.on("/control", HTTP_POST, handleControl);
  server.on("/login",   HTTP_GET,  handleLoginPage);
  server.on("/auth",    HTTP_POST, handleAuth);
  server.on("/update",  HTTP_GET,  handleUpdatePage);
  server.onNotFound([]() {
    server.sendHeader("Location", "/", true);
    server.send(302, "text/plain", "");
  });

  // OTA Update endpoint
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

  sessionStartMs          = millis();
  lastStateChangeMillis   = millis();
  switchInitialized       = true;

  lcd.clear();
  updateLCDDisplay();
  Serial.println("System Ready!");
}

/* =========================================================
 * 10. LOOP
 * ========================================================= */
void loop() {
  dnsServer.processNextRequest();
  server.handleClient();
  handleHardwareInputs();
  handleEEPROMSave();
}

/* =========================================================
 * 11. HARDWARE HANDLER
 * ========================================================= */
void handleHardwareInputs() {
  unsigned long now = millis();

  // --- SWITCH MESIN (Pin 18) - Trigger State ---
  bool switchReading = digitalRead(SWITCH_MESIN);
  if (switchReading != lastSwitchState) {
    if ((now - lastDebounceSwitch) > DEBOUNCE_DELAY) {
      lastDebounceSwitch = now;
      lastSwitchState = switchReading;

      if (switchReading == LOW) {
        // Saklar ditekan -> DOWNTIME
        setState(STATE_DOWNTIME);
      } else {
        // Saklar dilepas -> RUNNING
        setState(STATE_RUNNING);
      }
    }
  }

  // --- SENSOR QTY (Pin 7) - Hitung Produk ---
  bool qtyReading = digitalRead(SENSOR_QTY);
  if (qtyReading == LOW && lastQtyState == HIGH) {
    if ((now - lastDebounceQty) > DEBOUNCE_DELAY) {
      lastDebounceQty = now;
      if (actualOutput < MAX_COUNTER) {
        actualOutput++;
        needEEPROMSave  = true;
        lastEEPROMSaveMs = now;
        updateLCDDisplay();
        Serial.printf("QTY: %lu\n", actualOutput);
      }
    }
  }
  lastQtyState = qtyReading;
}

/* =========================================================
 * 12. STATE MACHINE
 * ========================================================= */
void setState(MachineState newState) {
  if (newState == currentState && switchInitialized) return;

  unsigned long now     = millis();
  unsigned long elapsed = now - lastStateChangeMillis;

  // Akumulasi durasi state sebelumnya
  if (currentState == STATE_RUNNING)   operatingTime += elapsed;
  else if (currentState == STATE_DOWNTIME) downtimeTotal += elapsed;

  currentState          = newState;
  lastStateChangeMillis = now;

  updateLEDs();
  updateLCDDisplay();

  needEEPROMSave   = true;
  lastEEPROMSaveMs = now;

  Serial.printf("State -> %s\n", newState == STATE_RUNNING ? "RUNNING" : "DOWNTIME");
}

void updateLEDs() {
  digitalWrite(LED_RED,   currentState == STATE_DOWNTIME ? HIGH : LOW);
  digitalWrite(LED_GREEN, currentState == STATE_RUNNING  ? HIGH : LOW);
}

/* =========================================================
 * 13. EEPROM HANDLER
 * ========================================================= */
void loadFromEEPROM() {
  EEPROM.get(ADDR_OUTPUT,   actualOutput);
  EEPROM.get(ADDR_OPTIME,   operatingTime);
  EEPROM.get(ADDR_DOWNTIME, downtimeTotal);
  EEPROM.get(ADDR_DEFECT,   defectCount);
  // Validasi nilai rusak/tidak terdefinisi
  if (actualOutput  > MAX_COUNTER)   actualOutput  = 0;
  if (operatingTime > 86400000UL*30) operatingTime = 0;
  if (downtimeTotal > 86400000UL*30) downtimeTotal = 0;
  if (defectCount   > MAX_COUNTER)   defectCount   = 0;
  Serial.printf("EEPROM loaded: output=%lu, opTime=%lu, downtime=%lu, defect=%lu\n",
    actualOutput, operatingTime, downtimeTotal, defectCount);
}

void handleEEPROMSave() {
  if (!needEEPROMSave) return;
  if (millis() - lastEEPROMSaveMs < EEPROM_SAVE_DELAY) return;

  saveToEEPROM();
}

void saveToEEPROM() {
  EEPROM.put(ADDR_OUTPUT,   actualOutput);
  EEPROM.put(ADDR_OPTIME,   operatingTime);
  EEPROM.put(ADDR_DOWNTIME, downtimeTotal);
  EEPROM.put(ADDR_DEFECT,   defectCount);
  EEPROM.commit();
  needEEPROMSave = false;
  Serial.println("EEPROM saved.");
}

/* =========================================================
 * 14. LCD DISPLAY
 * ========================================================= */
void updateLCDDisplay() {
  lcd.setCursor(0, 0);
  lcd.printf("QTY:%-7lu     ", actualOutput);
  lcd.setCursor(0, 1);
  if (currentState == STATE_RUNNING)
    lcd.print("STATUS: RUNNING ");
  else
    lcd.print("STATUS:DOWNTIME ");
}

/* =========================================================
 * 15. HELPER
 * ========================================================= */
String formatDuration(unsigned long ms) {
  unsigned long s  = ms / 1000;
  unsigned long m  = s / 60;
  unsigned long h  = m / 60;
  char buf[9];
  sprintf(buf, "%02lu:%02lu:%02lu", h, m % 60, s % 60);
  return String(buf);
}

/* =========================================================
 * 16. WEB SERVER HANDLERS
 * ========================================================= */
bool isAuthenticated = false;
const String loginPassword = "admin123";

void handleRoot() {
  server.send(200, "text/html", getWebPage());
}

void handleLoginPage() {
  server.send(200, "text/html", getLoginPage());
}

void handleAuth() {
  if (server.arg("password") == loginPassword) {
    isAuthenticated = true;
    server.sendHeader("Location", "/update", true);
    server.send(302, "text/plain", "");
  } else {
    server.send(401, "text/html", "<h2>Password salah! <a href='/login'>Coba lagi</a></h2>");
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

/* /status - JSON response untuk dashboard */
void handleStatus() {
  unsigned long now     = millis();
  unsigned long elapsed = now - lastStateChangeMillis;

  // Hitung live (termasuk durasi state berjalan saat ini)
  unsigned long liveOpTime  = operatingTime  + (currentState == STATE_RUNNING   ? elapsed : 0);
  unsigned long liveDowntime= downtimeTotal  + (currentState == STATE_DOWNTIME  ? elapsed : 0);

  // Target Output berdasarkan Operating Time / Takt Time
  unsigned long liveTarget  = (TAKT_TIME_MS > 0) ? (liveOpTime / TAKT_TIME_MS) : 0;

  // Hitung OEE
  unsigned long totalTime   = liveOpTime + liveDowntime;
  float availability        = (totalTime > 0)     ? (float)liveOpTime / totalTime * 100.0f : 0.0f;
  float performance         = (liveTarget > 0)    ? min((float)actualOutput / liveTarget * 100.0f, 100.0f) : 0.0f;
  unsigned long goodOutput  = (actualOutput > defectCount) ? actualOutput - defectCount : 0;
  float quality             = (actualOutput > 0)  ? (float)goodOutput / actualOutput * 100.0f : 100.0f;
  float oee                 = (availability / 100.0f) * (performance / 100.0f) * (quality / 100.0f) * 100.0f;

  String stateStr = (currentState == STATE_RUNNING) ? "RUNNING" : "DOWNTIME";

  String json = "{";
  json += "\"state\":\""        + stateStr + "\",";
  json += "\"actualOutput\":"   + String(actualOutput) + ",";
  json += "\"targetOutput\":"   + String(liveTarget) + ",";
  json += "\"defect\":"         + String(defectCount) + ",";
  json += "\"goodOutput\":"     + String(goodOutput) + ",";
  json += "\"operatingTime\":\"" + formatDuration(liveOpTime) + "\",";
  json += "\"downtimeTotal\":\"" + formatDuration(liveDowntime) + "\",";
  json += "\"availability\":"   + String(availability, 1) + ",";
  json += "\"performance\":"    + String(performance, 1) + ",";
  json += "\"quality\":"        + String(quality, 1) + ",";
  json += "\"oee\":"            + String(oee, 1);
  json += "}";

  server.send(200, "application/json", json);
}

/* /control - POST handler dari dashboard */
void handleControl() {
  String action = server.arg("action");

  if (action == "reset_all") {
    // Flush waktu berjalan sebelum reset
    unsigned long now = millis();
    unsigned long elapsed = now - lastStateChangeMillis;
    if (currentState == STATE_RUNNING)  operatingTime += elapsed;
    else                                downtimeTotal += elapsed;
    // Reset semua
    actualOutput          = 0;
    operatingTime         = 0;
    downtimeTotal         = 0;
    defectCount           = 0;
    lastStateChangeMillis = now;
    sessionStartMs        = now;
    saveToEEPROM();
    updateLCDDisplay();
    Serial.println("RESET ALL");

  } else if (action == "set_defect") {
    String valStr = server.arg("value");
    unsigned long val = valStr.toInt();
    if (val <= actualOutput) {
      defectCount    = val;
      needEEPROMSave = true;
      lastEEPROMSaveMs = millis();
    }
  }

  server.send(200, "text/plain", "OK");
}

/* =========================================================
 * 17. HTML PAGES
 * ========================================================= */

/* ----- MAIN DASHBOARD ----- */
String getWebPage() {
  return R"rawliteral(
<!DOCTYPE html>
<html lang="id">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>OEE Dashboard Pro</title>
<style>
  *{margin:0;padding:0;box-sizing:border-box}
  body{font-family:'Segoe UI',system-ui,sans-serif;background:linear-gradient(135deg,#0a1929 0%,#0d1b2a 50%,#1b263b 100%);min-height:100vh;padding:16px;color:#e0e7ff}
  .container{max-width:1400px;margin:0 auto}

  /* HEADER */
  .header{background:linear-gradient(135deg,#1e3a8a,#1e40af);border:1px solid rgba(59,130,246,.2);padding:20px 28px;border-radius:12px;margin-bottom:20px;display:flex;justify-content:space-between;align-items:center}
  .header h1{font-size:22px;font-weight:700;color:#fff}
  .header-sub{font-size:11px;color:rgba(255,255,255,.6);text-transform:uppercase;letter-spacing:1px;margin-top:3px}
  .upd-btn{background:rgba(255,255,255,.1);color:#fff;border:1px solid rgba(255,255,255,.2);padding:8px 16px;border-radius:8px;cursor:pointer;font-size:12px;text-decoration:none}

  /* STATUS BANNER */
  .status-banner{border-radius:12px;padding:20px 28px;margin-bottom:20px;display:flex;align-items:center;gap:16px;transition:all .3s;border:2px solid transparent}
  .status-running{background:linear-gradient(135deg,rgba(5,150,105,.15),rgba(16,185,129,.05));border-color:rgba(16,185,129,.4)}
  .status-downtime{background:linear-gradient(135deg,rgba(220,38,38,.15),rgba(239,68,68,.05));border-color:rgba(239,68,68,.4)}
  .status-dot{width:16px;height:16px;border-radius:50%;flex-shrink:0;animation:pulse 1.5s infinite}
  .dot-running{background:#10b981;box-shadow:0 0 12px #10b981}
  .dot-downtime{background:#ef4444;box-shadow:0 0 12px #ef4444}
  .status-text{font-size:20px;font-weight:700}
  .status-running .status-text{color:#10b981}
  .status-downtime .status-text{color:#ef4444}
  .status-sub{font-size:12px;color:rgba(255,255,255,.5);margin-top:2px}
  @keyframes pulse{0%,100%{opacity:1;transform:scale(1)}50%{opacity:.6;transform:scale(1.2)}}

  /* GRID TIMERS */
  .grid-2{display:grid;grid-template-columns:1fr 1fr;gap:16px;margin-bottom:20px}
  .grid-3{display:grid;grid-template-columns:repeat(3,1fr);gap:16px;margin-bottom:20px}
  .grid-4{display:grid;grid-template-columns:repeat(4,1fr);gap:16px;margin-bottom:20px}
  @media(max-width:700px){.grid-2,.grid-3,.grid-4{grid-template-columns:1fr 1fr}}
  @media(max-width:440px){.grid-3,.grid-4{grid-template-columns:1fr}}

  .card{background:rgba(255,255,255,.04);border:1px solid rgba(255,255,255,.08);border-radius:12px;padding:20px}
  .card-label{font-size:11px;color:rgba(255,255,255,.5);text-transform:uppercase;letter-spacing:1px;margin-bottom:8px}
  .card-value{font-size:28px;font-weight:700;font-variant-numeric:tabular-nums;letter-spacing:-0.5px}
  .card-sub{font-size:11px;color:rgba(255,255,255,.4);margin-top:4px}

  .val-green{color:#34d399}
  .val-red{color:#f87171}
  .val-blue{color:#60a5fa}
  .val-yellow{color:#fbbf24}
  .val-white{color:#f1f5f9}

  /* OEE SCORE */
  .oee-card{background:rgba(255,255,255,.04);border:1px solid rgba(255,255,255,.08);border-radius:12px;padding:24px;margin-bottom:20px;text-align:center}
  .oee-label{font-size:12px;color:rgba(255,255,255,.5);text-transform:uppercase;letter-spacing:2px;margin-bottom:8px}
  .oee-score{font-size:64px;font-weight:800;letter-spacing:-2px;line-height:1}
  .oee-sub{font-size:12px;color:rgba(255,255,255,.4);margin-top:8px}
  .oee-green{color:#10b981}
  .oee-yellow{color:#f59e0b}
  .oee-red{color:#ef4444}

  /* PROGRESS BARS */
  .progress-wrap{margin-bottom:12px}
  .progress-header{display:flex;justify-content:space-between;font-size:12px;margin-bottom:6px;color:rgba(255,255,255,.7)}
  .progress-bar{height:8px;background:rgba(255,255,255,.08);border-radius:4px;overflow:hidden}
  .progress-fill{height:100%;border-radius:4px;transition:width .5s ease}
  .fill-avail{background:linear-gradient(90deg,#3b82f6,#60a5fa)}
  .fill-perf{background:linear-gradient(90deg,#f59e0b,#fbbf24)}
  .fill-qual{background:linear-gradient(90deg,#10b981,#34d399)}

  /* CONTROLS */
  .ctrl-card{background:rgba(255,255,255,.04);border:1px solid rgba(255,255,255,.08);border-radius:12px;padding:20px}
  .ctrl-title{font-size:13px;font-weight:600;color:rgba(255,255,255,.8);margin-bottom:14px}
  .input-row{display:flex;gap:10px;align-items:center;margin-bottom:12px}
  .input-label{font-size:12px;color:rgba(255,255,255,.5);min-width:80px}
  .input-field{background:rgba(255,255,255,.07);border:1px solid rgba(255,255,255,.12);border-radius:8px;padding:8px 12px;color:#fff;font-size:14px;width:120px;outline:none}
  .input-field:focus{border-color:#3b82f6}
  .btn{padding:9px 18px;border-radius:8px;border:none;cursor:pointer;font-size:13px;font-weight:600;transition:all .2s}
  .btn-blue{background:#1d4ed8;color:#fff}
  .btn-blue:hover{background:#2563eb}
  .btn-red{background:#b91c1c;color:#fff}
  .btn-red:hover{background:#dc2626}
  .btn-sm{padding:6px 14px;font-size:12px}

  .divider{border:none;border-top:1px solid rgba(255,255,255,.06);margin:16px 0}
  .footer{text-align:center;font-size:11px;color:rgba(255,255,255,.2);margin-top:20px;padding-bottom:10px}
</style>
</head>
<body>
<div class="container">

  <!-- HEADER -->
  <div class="header">
    <div>
      <div class="header h1" style="font-size:22px;font-weight:700;color:#fff">⚙️ OEE Dashboard Pro</div>
      <div class="header-sub">ESP32-S3 · Industrial Monitor · v3.0</div>
    </div>
    <a href="/login" class="upd-btn">🔧 Firmware Update</a>
  </div>

  <!-- STATUS BANNER -->
  <div class="status-banner status-running" id="statusBanner">
    <div class="status-dot dot-running" id="statusDot"></div>
    <div>
      <div class="status-text" id="statusText">RUNNING (IDEAL)</div>
      <div class="status-sub" id="statusSub">Mesin beroperasi normal</div>
    </div>
  </div>

  <!-- TIMERS -->
  <div class="grid-2">
    <div class="card">
      <div class="card-label">🟢 Operating Time</div>
      <div class="card-value val-green" id="operatingTime">00:00:00</div>
      <div class="card-sub">Durasi mesin berjalan normal</div>
    </div>
    <div class="card">
      <div class="card-label">🔴 Unplanned Downtime</div>
      <div class="card-value val-red" id="downtimeTotal">00:00:00</div>
      <div class="card-sub">Durasi mesin berhenti/error</div>
    </div>
  </div>

  <!-- PRODUK -->
  <div class="grid-3">
    <div class="card">
      <div class="card-label">📦 Actual Output</div>
      <div class="card-value val-blue" id="actualOutput">0</div>
      <div class="card-sub">Produk dari sensor</div>
    </div>
    <div class="card">
      <div class="card-label">🎯 Target Output</div>
      <div class="card-value val-yellow" id="targetOutput">0</div>
      <div class="card-sub">Berdasarkan Takt Time</div>
    </div>
    <div class="card">
      <div class="card-label">✅ Good Output</div>
      <div class="card-value val-green" id="goodOutput">0</div>
      <div class="card-sub">Actual – Reject/Defect</div>
    </div>
  </div>

  <!-- OEE SCORE -->
  <div class="oee-card">
    <div class="oee-label">Overall Equipment Effectiveness</div>
    <div class="oee-score oee-green" id="oeeScore">0.0%</div>
    <div class="oee-sub">OEE = Availability × Performance × Quality</div>
  </div>

  <!-- OEE BREAKDOWN -->
  <div class="card" style="margin-bottom:20px">
    <div class="card-label" style="margin-bottom:16px">📊 OEE Breakdown</div>
    <div class="progress-wrap">
      <div class="progress-header">
        <span>Availability</span>
        <span id="avail-pct">0.0%</span>
      </div>
      <div class="progress-bar"><div class="progress-fill fill-avail" id="avail-bar" style="width:0%"></div></div>
    </div>
    <div class="progress-wrap">
      <div class="progress-header">
        <span>Performance</span>
        <span id="perf-pct">0.0%</span>
      </div>
      <div class="progress-bar"><div class="progress-fill fill-perf" id="perf-bar" style="width:0%"></div></div>
    </div>
    <div class="progress-wrap" style="margin-bottom:0">
      <div class="progress-header">
        <span>Quality</span>
        <span id="qual-pct">0.0%</span>
      </div>
      <div class="progress-bar"><div class="progress-fill fill-qual" id="qual-bar" style="width:0%"></div></div>
    </div>
  </div>

  <!-- KONTROL OPERATOR -->
  <div class="ctrl-card">
    <div class="ctrl-title">🎛️ Kontrol Operator</div>
    <div class="input-row">
      <span class="input-label">Reject/Defect:</span>
      <input type="number" id="defectInput" class="input-field" min="0" value="0" placeholder="0">
      <button class="btn btn-blue btn-sm" onclick="submitDefect()">Simpan</button>
    </div>
    <div class="input-row">
      <span class="input-label" style="color:rgba(255,100,100,.7)">Reset Shift:</span>
      <button class="btn btn-red btn-sm" onclick="confirmReset()">🔄 Reset Semua Data</button>
    </div>
    <div style="font-size:11px;color:rgba(255,255,255,.3);margin-top:8px">
      ⚠️ Reset akan menghapus semua counter & timer. Lakukan saat shift baru dimulai.
    </div>
  </div>

  <div class="footer">OEE Dashboard Pro · ESP32-S3 · Data auto-refresh setiap 1 detik</div>
</div>

<script>
function pad(n){return String(n).padStart(2,'0')}

function setOeeColor(el, val){
  el.className = el.className.replace(/oee-\w+/g,'');
  if(val >= 85) el.classList.add('oee-green');
  else if(val >= 60) el.classList.add('oee-yellow');
  else el.classList.add('oee-red');
}

async function fetchStatus(){
  try{
    const r = await fetch('/status');
    const d = await r.json();

    // Status banner
    const banner = document.getElementById('statusBanner');
    const dot    = document.getElementById('statusDot');
    const txt    = document.getElementById('statusText');
    const sub    = document.getElementById('statusSub');
    if(d.state === 'RUNNING'){
      banner.className = 'status-banner status-running';
      dot.className    = 'status-dot dot-running';
      txt.textContent  = '✅ RUNNING (IDEAL)';
      sub.textContent  = 'Mesin beroperasi normal · Operating Time berjalan';
    } else {
      banner.className = 'status-banner status-downtime';
      dot.className    = 'status-dot dot-downtime';
      txt.textContent  = '🔴 DOWNTIME (ERROR)';
      sub.textContent  = 'Mesin berhenti abnormal · Unplanned Downtime berjalan';
    }

    // Timers & counts
    document.getElementById('operatingTime').textContent = d.operatingTime;
    document.getElementById('downtimeTotal').textContent = d.downtimeTotal;
    document.getElementById('actualOutput').textContent  = d.actualOutput;
    document.getElementById('targetOutput').textContent  = d.targetOutput;
    document.getElementById('goodOutput').textContent    = d.goodOutput;

    // Input defect sync (hanya jika tidak sedang difokus)
    if(document.activeElement !== document.getElementById('defectInput')){
      document.getElementById('defectInput').value = d.defect;
    }

    // OEE
    const oeeEl = document.getElementById('oeeScore');
    oeeEl.textContent = d.oee.toFixed(1) + '%';
    setOeeColor(oeeEl, d.oee);

    // Bars
    document.getElementById('avail-pct').textContent = d.availability.toFixed(1) + '%';
    document.getElementById('perf-pct').textContent  = d.performance.toFixed(1) + '%';
    document.getElementById('qual-pct').textContent  = d.quality.toFixed(1) + '%';
    document.getElementById('avail-bar').style.width = Math.min(d.availability,100) + '%';
    document.getElementById('perf-bar').style.width  = Math.min(d.performance,100) + '%';
    document.getElementById('qual-bar').style.width  = Math.min(d.quality,100) + '%';

  }catch(e){ console.warn('Fetch error:', e); }
}

async function submitDefect(){
  const val = parseInt(document.getElementById('defectInput').value) || 0;
  await fetch('/control', {
    method:'POST',
    headers:{'Content-Type':'application/x-www-form-urlencoded'},
    body:'action=set_defect&value=' + val
  });
}

async function confirmReset(){
  if(!confirm('⚠️ Reset SEMUA data (counter QTY + timer)?\nLakukan saat shift baru dimulai!')) return;
  await fetch('/control', {
    method:'POST',
    headers:{'Content-Type':'application/x-www-form-urlencoded'},
    body:'action=reset_all'
  });
  document.getElementById('defectInput').value = 0;
}

// Auto-refresh setiap 1 detik
fetchStatus();
setInterval(fetchStatus, 1000);
</script>
</body>
</html>
)rawliteral";
}

/* ----- LOGIN PAGE ----- */
String getLoginPage() {
  return R"rawliteral(
<!DOCTYPE html><html lang="id">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>OEE - Login Firmware</title>
<style>
  body{font-family:'Segoe UI',sans-serif;background:#0a1929;color:#e0e7ff;
       display:flex;justify-content:center;align-items:center;min-height:100vh}
  .card{background:#1e3a8a;padding:40px;border-radius:14px;width:320px;
        box-shadow:0 8px 32px rgba(0,0,0,.5)}
  h2{text-align:center;margin-bottom:24px;font-size:20px}
  label{font-size:12px;color:rgba(255,255,255,.6)}
  input{width:100%;padding:10px;margin:6px 0 16px;border-radius:8px;
        border:1px solid rgba(255,255,255,.15);background:#0d1b2a;color:#fff;outline:none}
  input:focus{border-color:#3b82f6}
  button{width:100%;padding:12px;background:#1d4ed8;color:#fff;border:none;
         border-radius:8px;cursor:pointer;font-size:15px;font-weight:600}
  button:hover{background:#2563eb}
  .back{display:block;text-align:center;margin-top:14px;color:rgba(255,255,255,.4);
        font-size:12px;text-decoration:none}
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
</body></html>
)rawliteral";
}

/* ----- UPDATE PAGE ----- */
String getUpdatePage() {
  return R"rawliteral(
<!DOCTYPE html><html lang="id">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>OEE - Firmware Update</title>
<style>
  body{font-family:'Segoe UI',sans-serif;background:#0a1929;color:#e0e7ff;
       display:flex;justify-content:center;align-items:center;min-height:100vh}
  .card{background:#1e3a8a;padding:40px;border-radius:14px;width:380px;
        box-shadow:0 8px 32px rgba(0,0,0,.5)}
  h2{text-align:center;margin-bottom:24px;font-size:20px}
  input[type=file]{width:100%;margin:12px 0;color:#ccc}
  button{width:100%;padding:12px;background:#16a34a;color:#fff;border:none;
         border-radius:8px;cursor:pointer;font-size:15px;font-weight:600}
  button:hover{background:#15803d}
  #msg{margin-top:14px;text-align:center;font-size:13px;display:none;color:#fbbf24}
  .back{display:block;text-align:center;margin-top:14px;color:rgba(255,255,255,.4);
        font-size:12px;text-decoration:none}
</style>
</head>
<body>
<div class="card">
  <h2>⚙️ Upload Firmware</h2>
  <form method="POST" action="/update" enctype="multipart/form-data" id="frm">
    <label style="font-size:12px;color:rgba(255,255,255,.6)">Pilih file .bin:</label>
    <input type="file" name="update" accept=".bin" required>
    <button type="submit">⬆️ Upload Firmware</button>
  </form>
  <div id="msg">⏳ Mengupload firmware... Harap tunggu, jangan tutup halaman ini.</div>
  <a class="back" href="/">← Kembali ke Dashboard</a>
</div>
<script>
  document.getElementById('frm').onsubmit = function(){
    document.getElementById('msg').style.display='block';
  };
</script>
</body></html>
)rawliteral";
}
