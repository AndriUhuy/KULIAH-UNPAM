from sqlalchemy import Column, Integer, String, Text, DateTime
from datetime import datetime
from .database import Base

class Config(Base):
    __tablename__ = "configs"
    id = Column(Integer, primary_key=True, index=True)
    key = Column(String, unique=True, index=True) # Contoh: 'last_ssid'
    value = Column(Text)

class ScheduleCache(Base):
    __tablename__ = "schedule_cache"
    id = Column(Integer, primary_key=True, index=True)
    json_data = Column(Text) # Simpen seluruh JSON jadwal di sini
    last_updated = Column(DateTime, default=datetime.utcnow)