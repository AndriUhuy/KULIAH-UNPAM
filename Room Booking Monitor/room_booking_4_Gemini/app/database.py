from sqlalchemy import create_engine
from sqlalchemy.ext.declarative import declarative_base
from sqlalchemy.orm import sessionmaker

SQLALCHEMY_DATABASE_URL = "sqlite:///./room_monitor.db"

engine = create_engine(SQLALCHEMY_DATABASE_URL, connect_args={"check_same_thread": False})
SessionLocal = sessionmaker(autocommit=False, autoflush=False, bind=engine)
Base = declarative_base()

def init_db():
    from . import models # Import di sini buat hindarin circular import
    Base.metadata.create_all(bind=engine)

# Dependency untuk dapetin session DB di route FastAPI
def get_db():
    db = SessionLocal()
    try:
        yield db
    finally:
        db.close()