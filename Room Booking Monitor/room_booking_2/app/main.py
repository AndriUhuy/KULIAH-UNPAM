from fastapi import FastAPI, Depends, HTTPException
from fastapi.staticfiles import StaticFiles
from fastapi.responses import FileResponse
from sqlalchemy.orm import Session
from datetime import date
from typing import List
import os

from .database import get_db, init_db, Room, User, Booking
from .schemas import RoomOut, BookingOut, BookingCreate, UserOut, PinVerify

app = FastAPI(title="Room Booking API")

BASE_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

@app.get("/")
def serve_display():
    return FileResponse(os.path.join(BASE_DIR, "templates", "display.html"))

@app.get("/display")
def serve_display2():
    return FileResponse(os.path.join(BASE_DIR, "templates", "display.html"))

@app.get("/booking")
def serve_booking():
    return FileResponse(os.path.join(BASE_DIR, "templates", "booking.html"))

@app.on_event("startup")
def startup():
    init_db()

@app.get("/api/rooms", response_model=List[RoomOut])
def get_rooms(db: Session = Depends(get_db)):
    return db.query(Room).filter(Room.is_active == True).all()

@app.get("/api/rooms/{room_id}", response_model=RoomOut)
def get_room(room_id: int, db: Session = Depends(get_db)):
    room = db.query(Room).filter(Room.id == room_id).first()
    if not room:
        raise HTTPException(status_code=404, detail="Room not found")
    return room

@app.get("/api/bookings", response_model=List[BookingOut])
def get_bookings(room_id: int = None, date: date = None, db: Session = Depends(get_db)):
    q = db.query(Booking).filter(Booking.status == "confirmed")
    if room_id:
        q = q.filter(Booking.room_id == room_id)
    if date:
        q = q.filter(Booking.date == date)
    return q.order_by(Booking.date, Booking.start_time).all()

@app.post("/api/bookings", response_model=BookingOut)
def create_booking(booking: BookingCreate, db: Session = Depends(get_db)):
    conflict = db.query(Booking).filter(
        Booking.room_id   == booking.room_id,
        Booking.date      == booking.date,
        Booking.status    == "confirmed",
        Booking.start_time < booking.end_time,
        Booking.end_time  > booking.start_time,
    ).first()
    if conflict:
        raise HTTPException(status_code=409, detail="Jadwal bentrok dengan booking lain")
    new_booking = Booking(**booking.model_dump())
    db.add(new_booking)
    db.commit()
    db.refresh(new_booking)
    return new_booking

@app.delete("/api/bookings/{booking_id}")
def cancel_booking(booking_id: int, db: Session = Depends(get_db)):
    booking = db.query(Booking).filter(Booking.id == booking_id).first()
    if not booking:
        raise HTTPException(status_code=404, detail="Booking not found")
    booking.status = "cancelled"
    db.commit()
    return {"message": "Booking dibatalkan"}

@app.get("/api/users", response_model=List[UserOut])
def get_users(db: Session = Depends(get_db)):
    return db.query(User).all()

@app.post("/api/verify-pin")
def verify_pin(data: PinVerify, db: Session = Depends(get_db)):
    user = db.query(User).filter(User.pin == data.pin).first()
    if not user:
        raise HTTPException(status_code=401, detail="PIN salah")
    return {"id": user.id, "name": user.name, "role": user.role}