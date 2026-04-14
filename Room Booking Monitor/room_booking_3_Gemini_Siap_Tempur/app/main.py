import json
import time
from contextlib import asynccontextmanager

from fastapi import FastAPI, Request, Depends
from fastapi.responses import HTMLResponse
from fastapi.templating import Jinja2Templates
from fastapi.staticfiles import StaticFiles
from pathlib import Path
from sqlalchemy.orm import Session
import subprocess

from .database import init_db, get_db
from .models import ScheduleCache, Config
from .mqtt_handler import RoomMQTT

# ---------------------------------------------------------
# Inisialisasi MQTT pakai lifespan — lebih aman dari startup
# ---------------------------------------------------------
mqtt_client = RoomMQTT()

@asynccontextmanager
async def lifespan(app: FastAPI):
    # Startup: jalankan MQTT di background thread
    init_db()
    mqtt_client.start()
    print("✅ App started — MQTT running")
    yield
    # Shutdown: disconnect MQTT dengan bersih
    if mqtt_client.connected:
        mqtt_client.client.disconnect()
    print("🛑 App shutdown — MQTT disconnected")

app = FastAPI(lifespan=lifespan)

# BASE_DIR dulu sebelum dipakai
BASE_DIR = Path(__file__).resolve().parent.parent

# Mount static & templates
app.mount("/static", StaticFiles(directory=BASE_DIR / "static"), name="static")
templates = Jinja2Templates(directory=BASE_DIR / "templates")

# ---------------------------------------------------------
# ROUTE 1: Tampilkan UI di layar 7 inch
# ---------------------------------------------------------
@app.get("/", response_class=HTMLResponse)
async def tampilkan_layar(request: Request):
    return templates.TemplateResponse(request=request, name="index1.html")

# ---------------------------------------------------------
# ROUTE 2: API data jadwal (dengan cache database)
# ---------------------------------------------------------
@app.get("/api/jadwal")
async def get_jadwal_ruangan(db: Session = Depends(get_db)):
    try:
        # 1. Data jadwal (nanti ganti pakai httpx ke server IT)
        jadwal = [
            {"waktu": "08:00 - 09:00", "nama": "Daily Standup",      "divisi": "Tim Produksi",    "status": "done"},
            {"waktu": "09:00 - 10:00", "nama": "Weekly Meeting",      "divisi": "Semua Divisi",    "status": "current"},
            {"waktu": "10:15 - 11:00", "nama": "Engineering Meeting", "divisi": "R&D",             "status": "upcoming"},
            {"waktu": "12:30 - 13:30", "nama": "ISO Review",          "divisi": "QA & Compliance", "status": "upcoming"},
            {"waktu": "14:30 - 16:00", "nama": "QA Testing",          "divisi": "Tim QC",          "status": "upcoming"},
            {"waktu": "16:00 - 17:00", "nama": "Weekly Wrap-up",      "divisi": "Management",      "status": "upcoming"},
        ]

        # 2. Proses data jadwal
        current = next((j for j in jadwal if j["status"] == "current"), None)
        nxt     = next((j for j in jadwal if j["status"] == "upcoming"), None)

        def parse_waktu(waktu_str, ambil="start"):
            try:
                parts = waktu_str.replace("–", "-").split("-")
                return parts[0].strip() if ambil == "start" else parts[1].strip()
            except Exception:
                return "00:00"

        start_time = parse_waktu(current["waktu"], "start") if current else "00:00"
        end_time   = parse_waktu(current["waktu"], "end")   if current else "00:00"

        next_meeting = None
        if nxt:
            next_meeting = {
                "nama":   nxt["nama"],
                "divisi": nxt["divisi"] + " - " + parse_waktu(nxt["waktu"], "end"),
                "jam":    parse_waktu(nxt["waktu"], "start"),
            }

        data = {
            "status":        current["nama"] + " — Sedang Berlangsung" if current else "Ruangan Kosong",
            "room_name":     "Ruang Rapat — Lantai 2",
            "meeting_title": current["nama"].replace(" ", "<br>", 1) if current else "Kosong",
            "organizer":     "Ahmad H. &nbsp;·&nbsp; Semua Divisi",
            "start_time":    start_time,
            "end_time":      end_time,
            "next_meeting":  next_meeting,
            "jadwal_harian": jadwal,
        }

        # 3. Simpan ke cache database
        cache = db.query(ScheduleCache).first()
        if not cache:
            cache = ScheduleCache(json_data=json.dumps(data))
            db.add(cache)
        else:
            cache.json_data = json.dumps(data)
        db.commit()

        # 4. Kirim status ke MQTT (hanya kalau terkoneksi)
        status_payload = {
            "room":            "Lantai 2",
            "is_occupied":     current is not None,
            "current_meeting": current["nama"] if current else "None",
            "last_sync":       time.strftime("%H:%M:%S"),
        }
        mqtt_client.send_status(status_payload)

        return data

    except Exception as e:
        # 5. Kalau server IT mati / error, ambil dari cache database
        cache = db.query(ScheduleCache).first()
        if cache:
            return json.loads(cache.json_data)
        return {"status": "Offline — Tidak ada data"}

# ---------------------------------------------------------
# ROUTE 3: Scan daftar WiFi tersedia
# ---------------------------------------------------------
@app.get("/api/wifi-list")
async def get_wifi_list():
    try:
        cmd = ["nmcli", "-t", "-f", "SSID", "dev", "wifi", "list"]
        result = subprocess.run(cmd, capture_output=True, text=True, timeout=10)

        if result.returncode != 0:
            return {"ok": False, "message": "nmcli gagal dijalankan", "ssids": []}

        raw_ssids    = [line.strip() for line in result.stdout.splitlines() if line.strip()]
        unique_ssids = sorted(set(raw_ssids))

        return {"ok": True, "ssids": unique_ssids}

    except subprocess.TimeoutExpired:
        return {"ok": False, "message": "Scan timeout, coba lagi", "ssids": []}
    except FileNotFoundError:
        return {"ok": False, "message": "nmcli tidak tersedia di sistem ini", "ssids": []}
    except Exception as e:
        return {"ok": False, "message": str(e), "ssids": []}

# ---------------------------------------------------------
# ROUTE 4: Setup / ganti koneksi WiFi
# ---------------------------------------------------------
@app.post("/api/setup-wifi")
async def setup_wifi(request: Request, db: Session = Depends(get_db)):
    data     = await request.json()
    ssid     = data.get("ssid", "").strip()
    password = data.get("password", "").strip()

    if not ssid:
        return {"ok": False, "message": "SSID tidak boleh kosong"}

    try:
        if password:
            cmd = ["nmcli", "dev", "wifi", "connect", ssid, "password", password]
        else:
            cmd = ["nmcli", "dev", "wifi", "connect", ssid]

        result = subprocess.run(cmd, capture_output=True, text=True, timeout=30)

        if result.returncode == 0:
            # Simpan SSID terakhir ke database
            last_wifi = db.query(Config).filter(Config.key == "last_ssid").first()
            if not last_wifi:
                last_wifi = Config(key="last_ssid", value=ssid)
                db.add(last_wifi)
            else:
                last_wifi.value = ssid
            db.commit()

            return {"ok": True, "message": f"Berhasil terhubung ke {ssid}"}
        else:
            err_msg = result.stderr.strip() or result.stdout.strip()
            if "Secrets were required" in err_msg or "password" in err_msg.lower():
                user_msg = "Password salah atau tidak sesuai"
            elif "No network" in err_msg or "not found" in err_msg.lower():
                user_msg = f"Jaringan '{ssid}' tidak ditemukan"
            elif "Timeout" in err_msg:
                user_msg = "Koneksi timeout, sinyal terlalu lemah"
            else:
                user_msg = "Gagal terhubung, coba lagi"
            return {"ok": False, "message": user_msg}

    except subprocess.TimeoutExpired:
        return {"ok": False, "message": "Koneksi timeout (>30 detik), coba lagi"}
    except FileNotFoundError:
        return {"ok": False, "message": "nmcli tidak tersedia di sistem ini"}
    except Exception as e:
        return {"ok": False, "message": str(e)}