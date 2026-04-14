from pydantic import BaseModel
from datetime import date, time, datetime
from typing import Optional

class RoomOut(BaseModel):
    id: int
    name: str
    capacity: int
    location: str
    description: str
    is_active: bool
    class Config:
        from_attributes = True

class UserOut(BaseModel):
    id: int
    name: str
    role: str
    class Config:
        from_attributes = True

class BookingCreate(BaseModel):
    room_id: int
    user_id: int
    title: str
    date: date
    start_time: time
    end_time: time

class BookingOut(BaseModel):
    id: int
    room_id: int
    user_id: int
    title: str
    date: date
    start_time: time
    end_time: time
    status: str
    created_at: datetime
    room: RoomOut
    user: UserOut
    class Config:
        from_attributes = True

class PinVerify(BaseModel):
    pin: str