from sqlalchemy import create_engine, Column, Integer, String, Boolean, Date, Time, DateTime, ForeignKey, Text
from sqlalchemy.ext.declarative import declarative_base
from sqlalchemy.orm import sessionmaker, relationship
from datetime import datetime

DATABASE_URL = "sqlite:///./room_booking.db"
engine = create_engine(DATABASE_URL, connect_args={"check_same_thread": False})
SessionLocal = sessionmaker(autocommit=False, autoflush=False, bind=engine)
Base = declarative_base()

class Room(Base):
    __tablename__ = "rooms"
    id          = Column(Integer, primary_key=True, index=True)
    name        = Column(String(100), nullable=False)
    capacity    = Column(Integer, default=10)
    location    = Column(String(100))
    description = Column(Text, default="")
    is_active   = Column(Boolean, default=True)
    bookings    = relationship("Booking", back_populates="room")

class User(Base):
    __tablename__ = "users"
    id       = Column(Integer, primary_key=True, index=True)
    name     = Column(String(100), nullable=False)
    role     = Column(String(50), default="staff")
    pin      = Column(String(10), default="1234")
    bookings = relationship("Booking", back_populates="user")

class Booking(Base):
    __tablename__ = "bookings"
    id         = Column(Integer, primary_key=True, index=True)
    room_id    = Column(Integer, ForeignKey("rooms.id"), nullable=False)
    user_id    = Column(Integer, ForeignKey("users.id"), nullable=False)
    title      = Column(String(200), nullable=False)
    date       = Column(Date, nullable=False)
    start_time = Column(Time, nullable=False)
    end_time   = Column(Time, nullable=False)
    status     = Column(String(20), default="confirmed")
    created_at = Column(DateTime, default=datetime.now)
    room       = relationship("Room", back_populates="bookings")
    user       = relationship("User", back_populates="bookings")

def init_db():
    Base.metadata.create_all(bind=engine)
    db = SessionLocal()
    if not db.query(Room).first():
        db.add_all([
            Room(name="Meeting Room A", capacity=12, location="Lantai 3", description="Ruangan utama dengan proyektor"),
            Room(name="Meeting Room B", capacity=6,  location="Lantai 3", description="Ruangan kecil untuk diskusi"),
            Room(name="Ruang Direksi", capacity=20,  location="Lantai 5", description="Ruangan board meeting"),
        ])
    if not db.query(User).first():
        db.add_all([
            User(name="Admin",       role="admin", pin="0000"),
            User(name="Resepsionis", role="staff", pin="1234"),
        ])
    db.commit()
    db.close()

def get_db():
    db = SessionLocal()
    try:
        yield db
    finally:
        db.close()