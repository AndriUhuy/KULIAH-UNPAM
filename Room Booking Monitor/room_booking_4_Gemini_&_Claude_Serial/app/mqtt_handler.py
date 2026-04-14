import paho.mqtt.client as mqtt
import json
import threading
import time

class RoomMQTT:
    def __init__(self, broker="broker.emqx.io", port=1883, topic="trafoindo/lantai2/room1"):
        self.broker = broker
        self.port = port
        self.topic = topic
        self.client = mqtt.Client()
        self.connected = False

    def on_connect(self, client, userdata, flags, rc):
        if rc == 0:
            self.connected = True
            print("✅ MQTT: Connected to Broker")
        else:
            self.connected = False
            print(f"❌ MQTT: Connection Failed (rc {rc})")

    def on_disconnect(self, client, userdata, rc):
        self.connected = False
        print("⚠️ MQTT: Disconnected")

    def start(self):
        # Jalankan di background thread biar nggak nge-block FastAPI
        def run_loop():
            self.client.on_connect = self.on_connect
            self.client.on_disconnect = self.on_disconnect
            while True:
                try:
                    if not self.connected:
                        self.client.connect(self.broker, self.port, 60)
                    self.client.loop_forever()
                except:
                    print("🔄 MQTT: Reconnecting...")
                    time.sleep(5)

        thread = threading.Thread(target=run_loop, daemon=True)
        thread.start()

    def send_status(self, data):
        if self.connected:
            payload = json.dumps(data)
            self.client.publish(self.topic, payload, qos=1)