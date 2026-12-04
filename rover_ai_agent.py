import os
import json
import math
import time
import sqlite3
import threading
from typing import Literal
from pydantic import BaseModel
import paho.mqtt.client as mqtt
from langchain_google_genai import ChatGoogleGenerativeAI

# Set your Gemini API key before running
os.environ["GOOGLE_API_KEY"] = "google_api_key_here"

# MQTT Broker and Topic configuration
BROKER = "broker.emqx.io"
PORT = 1883
DATA_TOPIC = "esp32/trial/test123"   # Topic to receive telemetry from ESP32
CMD_TOPIC = "esp32/trial/cmd123"     # Topic to send safety commands to ESP32
DB_NAME = "rover.db"

# Standard Operating Procedure (SOP) rules for the AI safety agent
SOP_RULES = """
RULE 1: Motor temp between 65C and 85C -> Action: HALF_SPEED
RULE 2: Motor temp above 85C -> Action: STOP
RULE 3: Gas (mqv) above 2000 -> Action: STOP
RULE 4: Obstacle distance below 15 cm -> Action: STOP
RULE 5: Motor temp is -127C or Temp/Humidity is NaN (Sensor Fault) -> Action: STOP
RULE 6: Everything normal -> Action: FULL_SPEED
"""

# Enforces structured output from Gemini
class AIDecision(BaseModel):
    root_cause: str
    action: Literal["STOP", "HALF_SPEED", "FULL_SPEED"]
    reason: str

# Initialize Gemini LLM with structured output
llm = ChatGoogleGenerativeAI(model="gemini-2.5-flash", temperature=0)
ai_agent = llm.with_structured_output(AIDecision)

# Initialize SQLite tables for sensor telemetry and AI decisions
with sqlite3.connect(DB_NAME) as conn:
    conn.execute("""
        CREATE TABLE IF NOT EXISTS telemetry (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            timestamp TEXT,
            m1 REAL, m2 REAL, m3 REAL, m4 REAL,
            mqv REAL, cm REAL, temp REAL, hum REAL
        )
    """)
    conn.execute("""
        CREATE TABLE IF NOT EXISTS agent_logs (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            timestamp TEXT,
            anomaly TEXT, root_cause TEXT, action TEXT, reason TEXT
        )
    """)

# State variables for rate limiting, thread locking, and fault recovery
last_ai_time = 0       # Tracks the last AI call timestamp (10s cooldown)
ai_is_busy = False     # Prevents overlapping AI requests
in_fault_state = False # Ensures FULL_SPEED is published only once after recovery


def handle_fault_with_ai(client, report):
    """Evaluates sensor faults against SOP rules and publishes the safety command."""
    global ai_is_busy
    try:
        prompt = f"""
        You are a Rover Safety AI. Check the sensor report against the SOP rules and pick the exact action.
        Sensor Report: {report}
        SOP Rules: {SOP_RULES}
        """

        decision = ai_agent.invoke(prompt)
        client.publish(CMD_TOPIC, decision.action)

        # Log AI decision to SQLite
        now = time.strftime("%Y-%m-%d %H:%M:%S")
        with sqlite3.connect(DB_NAME) as conn:
            conn.execute(
                "INSERT INTO agent_logs (timestamp, anomaly, root_cause, action, reason) VALUES (?, ?, ?, ?, ?)",
                (now, report, decision.root_cause, decision.action, decision.reason)
            )

        print(f"\n[AI] Root Cause: {decision.root_cause}", flush=True)
        print(f"[AI] Reason: {decision.reason}", flush=True)
        print(f"[AI] Command Sent: {decision.action}\n", flush=True)

    except Exception as e:
        print("AI Error:", e, flush=True)
    finally:
        ai_is_busy = False


def on_connect(client, userdata, flags, reason_code, properties):
    """Subscribes to the ESP32 telemetry topic once connected to the broker."""
    print("Connected to server", flush=True)
    client.subscribe(DATA_TOPIC)


def on_message(client, userdata, msg):
    """Processes incoming ESP32 sensor telemetry, logs data, and triggers AI on faults."""
    global last_ai_time, ai_is_busy, in_fault_state
    try:
        # Decode and parse JSON telemetry payload
        raw_text = msg.payload.decode()
        print("ESP32 Data:", raw_text, flush=True)
        data = json.loads(raw_text)
        print("Parsed Data:", data)

        m1, m2, m3, m4 = [float(x) for x in data["motor_temp_Data"].split("#")]
        mqv, cm, temp, hum = [float(x) for x in data["data2"].split("#")]

        # Save sensor readings to SQLite
        now = time.strftime("%Y-%m-%d %H:%M:%S")
        with sqlite3.connect(DB_NAME) as conn:
            conn.execute(
                "INSERT INTO telemetry (timestamp, m1, m2, m3, m4, mqv, cm, temp, hum) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
                (now, m1, m2, m3, m4, mqv, cm, temp, hum)
            )

        # Check for sensor faults or threshold breaches
        sensor_fault = any(t <= -100 for t in [m1, m2, m3, m4]) or math.isnan(temp) or math.isnan(hum)
        motor_hot = max(m1, m2, m3, m4) > 65.0
        has_problem = sensor_fault or motor_hot or (mqv > 2000) or (cm < 15.0)

        # Run AI agent in a background thread at most once every 10 seconds
        if has_problem:
            in_fault_state = True
            if not ai_is_busy and (time.time() - last_ai_time >= 10):
                ai_is_busy = True
                last_ai_time = time.time()
                report = f"Motors: {m1}, {m2}, {m3}, {m4} C | Gas: {mqv} | Distance: {cm} cm | Temp: {temp} C | Hum: {hum}%"
                threading.Thread(target=handle_fault_with_ai, args=(client, report), daemon=True).start()

        # Resume normal operation once all sensor readings return to safe limits
        elif in_fault_state:
            client.publish(CMD_TOPIC, "FULL_SPEED")
            in_fault_state = False
            print("All parameters normal -> Command: FULL_SPEED", flush=True)

    except Exception as e:
        print("Message Error:", e, flush=True)


# Start MQTT client and listen continuously
client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
client.on_connect = on_connect
client.on_message = on_message

client.connect(BROKER, PORT, 60)
client.loop_forever()
