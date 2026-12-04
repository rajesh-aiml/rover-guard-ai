# rover-guard-ai
AI-powered safety supervisor for an ESP32 rover using MQTT, SQLite, and Gemini 2.5 Flash for real-time telemetry logging and closed-loop SOP fault control.
# AI-Assisted Rover Safety Monitor (ESP32 + MQTT + Gemini)

A 4-motor rover simulated on **Wokwi** that streams sensor telemetry over **MQTT** to a **Python** program. The Python side stores the data in **SQLite** and, whenever something looks unsafe, asks a **Gemini** LLM agent to pick a safety action based on a Standard Operating Procedure (SOP). The chosen command is sent back to the ESP32, which controls the motors.

---

## Table of Contents

1. [Features](#features)
2. [System Architecture](#system-architecture)
3. [Hardware / Sensors](#hardware--sensors)
4. [Pin Configuration](#pin-configuration)
5. [Project Structure](#project-structure)
6. [How Data Moves from Wokwi to Python](#how-data-moves-from-wokwi-to-python)
7. [Setup and Running](#setup-and-running)
8. [MQTT Topics and Payload Format](#mqtt-topics-and-payload-format)
9. [SOP Rules (AI Safety Logic)](#sop-rules-ai-safety-logic)
10. [Database Schema](#database-schema)
11. [Example Output](#example-output)
12. [Security Notes](#security-notes)
13. [Troubleshooting](#troubleshooting)
14. [Future Improvements](#future-improvements)

---

## Features

- Real-time telemetry from an ESP32 (simulated in Wokwi) every ~500 ms
- Monitors 4 motor temperatures, gas level, obstacle distance, ambient temperature/humidity, and motion (accelerometer + gyroscope)
- Two-way communication over MQTT (telemetry up, commands down)
- LLM-based safety agent (Gemini 2.5 Flash) with **structured output** (`root_cause`, `action`, `reason`)
- Local failsafe on the ESP32: reduces speed if any motor exceeds 65 °C, even if Python is offline
- All telemetry and AI decisions logged to SQLite
- Rate-limited AI calls (one every 10 s) and automatic recovery to `FULL_SPEED` when readings return to normal

---

## System Architecture

```
┌──────────────────────────┐        MQTT (TCP 1883)        ┌──────────────────────────┐
│   ESP32 (Wokwi)          │                               │   Public MQTT Broker     │
│                          │ ── publish telemetry ───────► │   broker.emqx.io         │
│  DHT22, DS18B20 x4,      │   esp32/trial/test123         │                          │
│  HC-SR04, MQ gas,        │                               └────────────┬─────────────┘
│  MPU6050, L298N motors   │ ◄── subscribe commands ────────            │
│                          │   esp32/trial/cmd123                       │ subscribe telemetry
└──────────────────────────┘                                            │ publish commands
                                                                        ▼
                                                     ┌─────────────────────────────────┐
                                                     │  Python (paho-mqtt)             │
                                                     │  • parse JSON                   │
                                                     │  • save to SQLite (rover.db)    │
                                                     │  • detect fault                 │
                                                     │  • call Gemini agent (SOP)      │
                                                     │  • publish STOP/HALF/FULL_SPEED │
                                                     └─────────────────────────────────┘
```

---

## Hardware / Sensors

| Component | Purpose | Library (ESP32) |
|---|---|---|
| ESP32 DevKit | Main microcontroller with WiFi | `WiFi.h` |
| DHT22 | Ambient temperature & humidity | `DHT sensor library` |
| DS18B20 (x4) | Motor temperatures (FL, FR, RL, RR) | `OneWire`, `DallasTemperature` |
| HC-SR04 | Obstacle distance | built-in (`pulseIn`) |
| MQ gas sensor (analog) | Gas level | built-in (`analogRead`) |
| MPU6050 | 3-axis accelerometer + gyroscope (I2C) | `Wire.h` |
| L298N motor driver + 2 DC motors | Drive control | built-in (`analogWrite`) |

---

## Pin Configuration

| Signal | ESP32 Pin |
|---|---|
| HC-SR04 TRIG | 5 |
| HC-SR04 ECHO | 18 |
| MQ gas sensor (analog) | 34 |
| DHT22 data | 4 |
| DS18B20 OneWire bus | 13 |
| MPU6050 SDA / SCL | 21 / 22 |
| Motor 1 IN1 / IN2 | 16 / 17 |
| Motor 2 IN1 / IN2 | 2 / 19 |
| Motor 1 Enable (PWM) | 23 |
| Motor 2 Enable (PWM) | 26 |

---

## Project Structure

```
.
├── esp32_rover.ino      # ESP32 firmware (run in Wokwi)
├── rover_ai_agent.py    # Python MQTT subscriber + Gemini safety agent
├── rover.db             # SQLite database (auto-created on first run)
└── README.md
```

> Rename the files above to match whatever you named them in your repo.

---

## How Data Moves from Wokwi to Python

This is the full path a sensor reading takes, step by step.

### Step 1: ESP32 reads the sensors (Wokwi)
Every loop iteration the firmware reads the gas sensor, DHT22, ultrasonic sensor, four DS18B20 temperature probes and the MPU6050.

### Step 2: ESP32 connects to WiFi
Wokwi provides a simulated open WiFi network called `Wokwi-GUEST` (no password) that gives the simulated ESP32 real internet access.

```cpp
const char* ssid = "Wokwi-GUEST";
const char* password = "";
WiFi.begin(ssid, password, 6);   // channel 6 makes the connection faster in Wokwi
```

### Step 3: ESP32 connects to an MQTT broker
MQTT is a lightweight publish/subscribe protocol. Instead of the ESP32 talking directly to your PC, both sides talk to a **broker** in the middle. This project uses the free public broker `broker.emqx.io` on port `1883`.

```cpp
client.setServer("broker.emqx.io", 1883);
client.setBufferSize(512);          // payload is larger than PubSubClient's 256-byte default
```

The ESP32 uses the **PubSubClient** library for this.

### Step 4: ESP32 publishes telemetry as JSON
The sensor values are packed into a JSON string. Values inside each group are separated by `#`, which keeps the JSON small and easy to split.

```cpp
client.publish("esp32/trial/test123", msg.c_str());
```

### Step 5: Python subscribes to the same topic (paho-mqtt)
On your computer, the Python script uses the **paho-mqtt** library to connect to the same broker and subscribe to the same topic.

```python
client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
client.on_connect = on_connect      # subscribes to DATA_TOPIC
client.on_message = on_message      # runs for every telemetry message
client.connect("broker.emqx.io", 1883, 60)
client.loop_forever()
```

Because both the Wokwi ESP32 and your Python script use the same broker and the same topic name, the data flows from the simulation to your PC automatically. No port forwarding or IP addresses are needed.

### Step 6: Python parses and stores the data
`on_message()` decodes the payload, parses the JSON, splits on `#`, converts to floats, and inserts a row into the SQLite `telemetry` table.

```python
data = json.loads(msg.payload.decode())
m1, m2, m3, m4 = [float(x) for x in data["motor_temp_Data"].split("#")]
mqv, cm, temp, hum = [float(x) for x in data["data2"].split("#")]
```

### Step 7: Python checks for problems and asks the AI
A fault is flagged if any of these is true:

- A motor temperature is above 65 °C
- A DS18B20 returns -127 °C or the DHT22 returns `NaN` (sensor fault)
- Gas reading is above 2000
- Obstacle distance is below 15 cm

If there is a fault (and at least 10 seconds have passed since the last AI call), a background thread sends the sensor report and the SOP rules to Gemini. Gemini returns a structured decision.

### Step 8: Python sends the command back to the ESP32
The decision (`STOP`, `HALF_SPEED` or `FULL_SPEED`) is published to a second topic.

```python
client.publish("esp32/trial/cmd123", decision.action)
```

### Step 9: ESP32 receives the command and acts
The ESP32 subscribed to `esp32/trial/cmd123`. Its `callback()` function stores the command in `ai_cmd` and immediately changes the motor behaviour.

```
Wokwi ESP32  --telemetry-->  MQTT Broker  --telemetry-->  Python + Gemini
Wokwi ESP32  <--command----  MQTT Broker  <--command----  Python + Gemini
```

---

## Setup and Running

### 1. ESP32 side (Wokwi)

1. Create a new **ESP32** project at [wokwi.com](https://wokwi.com).
2. Build the circuit using the pin table above (ESP32, DHT22, 4x DS18B20, HC-SR04, MQ sensor, MPU6050, L298N, 2 motors).
3. Paste the contents of the `.ino` file into `sketch.ino`.
4. Add these libraries in the Wokwi **Library Manager** (or in `libraries.txt`):
5. https://wokwi.com/projects/481948960121381889

   ```
   PubSubClient
   DHT sensor library
   OneWire
   DallasTemperature
   ```

6. Click **Start Simulation**. You should see in the serial monitor:

   ```
   WiFi Connected!
   MQTT Connected!
   Subscribed to CMD: esp32/trial/cmd123
   Sent: {"motor_temp_Data": "...", "data1": "...", "data2": "..."}
   ```

### 2. Python side

**Requirements:** Python 3.9+ and a free [Google Gemini API key](https://aistudio.google.com/app/apikey).

```bash
pip install paho-mqtt langchain-google-genai pydantic
```

Set your API key as an environment variable (recommended) instead of hard-coding it:

```bash
# Linux / macOS
export GOOGLE_API_KEY="your_key_here"

# Windows (PowerShell)
$env:GOOGLE_API_KEY="your_key_here"
```

Then run:

```bash
python rover_ai_agent.py
```


> **Note:** paho-mqtt **2.x** is required because the script uses `mqtt.CallbackAPIVersion.VERSION2`.

### 3. Test the safety logic
In Wokwi, click a DS18B20 and raise its temperature above 65 °C, move the HC-SR04 obstacle closer than 15 cm, or raise the gas sensor value. Within about 10 seconds the Python console will print the AI's root cause, reason and command, and the rover will react.

---

## MQTT Topics and Payload Format

| Topic | Direction | Description |
|---|---|---|
| `esp32/trial/test123` | ESP32 → Python | Telemetry (JSON) |
| `esp32/trial/cmd123` | Python → ESP32 | Command: `STOP`, `HALF_SPEED`, `FULL_SPEED` |

**Telemetry payload:**

```json
{
  "motor_temp_Data": "45.00#46.50#44.25#47.00",
  "data1": "ax#ay#az#gx#gy#gz",
  "data2": "gas#distance_cm#temp_c#humidity"
}
```

| Field | Order of values |
|---|---|
| `motor_temp_Data` | M1 (Front-Left) # M2 (Front-Right) # M3 (Rear-Left) # M4 (Rear-Right), in °C |
| `data1` | AcX # AcY # AcZ # GyX # GyY # GyZ (raw MPU6050 values) |
| `data2` | Gas (ADC) # Distance (cm) # Ambient temp (°C) # Humidity (%) |

---

## SOP Rules (AI Safety Logic)

| Rule | Condition | Action |
|---|---|---|
| 1 | Motor temp between 65 °C and 85 °C | `HALF_SPEED` |
| 2 | Motor temp above 85 °C | `STOP` |
| 3 | Gas reading above 2000 | `STOP` |
| 4 | Obstacle distance below 15 cm | `STOP` |
| 5 | Motor temp is -127 °C or temp/humidity is `NaN` (sensor fault) | `STOP` |
| 6 | Everything normal | `FULL_SPEED` |

The AI response is validated with a Pydantic model so it always has the shape:

```python
class AIDecision(BaseModel):
    root_cause: str
    action: Literal["STOP", "HALF_SPEED", "FULL_SPEED"]
    reason: str
```

**Two layers of protection:**

1. **Local failsafe (ESP32):** if any motor is above 65 °C the rover drops to half speed on its own, even with no network.
2. **AI agent (Python):** handles the full SOP, including stopping the rover.

---

## Database Schema

**`telemetry`**: one row per message received

| Column | Type |
|---|---|
| id | INTEGER (PK) |
| timestamp | TEXT |
| m1, m2, m3, m4 | REAL (motor temps) |
| mqv | REAL (gas) |
| cm | REAL (distance) |
| temp | REAL (ambient temp) |
| hum | REAL (humidity) |

**`agent_logs`**: one row per AI decision

| Column | Type |
|---|---|
| id | INTEGER (PK) |
| timestamp | TEXT |
| anomaly | TEXT (sensor report sent to AI) |
| root_cause | TEXT |
| action | TEXT |
| reason | TEXT |

Quick inspection:

```bash
sqlite3 rover.db "SELECT * FROM agent_logs ORDER BY id DESC LIMIT 5;"
```

---

## Example Output

```
<img width="1905" height="862" alt="Screenshot 2026-12-04 225746" src="https://github.com/user-attachments/assets/6e975d0b-c02b-4440-bb59-2f0fd7c66290" />
<img width="1427" height="305" alt="Screenshot 2026-12-04 223606" src="https://github.com/user-attachments/assets/9b588978-0994-4312-8538-65b5d46dd4aa" />
<img width="1356" height="671" alt="Screenshot 2026-11-30 014115" src="https://github.com/user-attachments/assets/a3e8c47f-e547-435f-a94f-883ade0ea5d2" />



```

---

## Security Notes

- **Never commit your API key.** Remove the hard-coded `os.environ["GOOGLE_API_KEY"] = "..."` line before pushing to GitHub, or load it from an environment variable / `.env` file and add `.env` to `.gitignore`.
- `broker.emqx.io` is a **public** broker. Anyone who knows or guesses your topic names can read your data or send commands to your rover. Use unique, hard-to-guess topic names, or use a private broker with authentication (and TLS on port 8883) for anything beyond a demo.
- Add `rover.db` to `.gitignore` if you do not want to publish your logged data.

Suggested `.gitignore`:

```
rover.db
.env
__pycache__/
```

---

## Troubleshooting

| Problem | Fix |
|---|---|
| ESP32 stuck on `....` while connecting | Make sure the SSID is `Wokwi-GUEST` with an empty password; restart the simulation |
| MQTT keeps failing to connect | The public broker may be busy; wait and retry, or change the broker |
| Python prints nothing | Check that both topic names match exactly on ESP32 and Python |
| `AttributeError: CallbackAPIVersion` | Upgrade paho: `pip install -U paho-mqtt` |
| `AI Error: ...` | Check your `GOOGLE_API_KEY`, internet access, and Gemini quota |
| Motor temp shows `-127` | DS18B20 not wired correctly (needs a 4.7 kΩ pull-up between DATA and VCC) or fewer than 4 sensors on the bus |
| Messages not received in Python | Increase `client.setBufferSize()` if you add more fields to the payload |

---



---

## Tech Stack

ESP32 · Arduino C++ · Wokwi · MQTT (PubSubClient / paho-mqtt) · Python · SQLite · LangChain · Google Gemini 2.5 Flash · Pydantic

## License

Add your license here (e.g., MIT).
