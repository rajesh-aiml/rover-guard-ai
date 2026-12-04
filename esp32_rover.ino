#include <WiFi.h>
#include <PubSubClient.h>
#include <Wire.h>
#include <DHT.h>
#include <OneWire.h>
#include <DallasTemperature.h>

// WiFi & MQTT Configuration
const char* ssid = "Wokwi-GUEST";
const char* password = "";
const char* mqtt_server = "broker.emqx.io";
const char* mqtt_topic = "esp32/trial/test123";
const char* mqtt_cmd_topic = "esp32/trial/cmd123";

WiFiClient espClient;
PubSubClient client(espClient);

int count = 1;
String ai_cmd = "";

// MPU6050 Configuration
const uint8_t MPU = 0x68;
int16_t AcX, AcY, AcZ, GyX, GyY, GyZ;

// Sensor Pins
#define DHTTYPE DHT22
#define ONE_WIRE_PIN 13

int trig = 5;
int echo = 18;
int mq = 34;
int dhtpin = 4;

DHT dht(dhtpin, DHTTYPE);
OneWire oneWire(ONE_WIRE_PIN);
DallasTemperature sensors(&oneWire);

// Motor Driver Pins
const int enapin_1 = 23;
const int enapin_2 = 26;
const int m1p1 = 16;
const int m1p2 = 17;
const int m2p1 = 2;
const int m2p2 = 19;

// Speed & Threshold Constants
const int full_speed = 255;
const int half_speed = 128;
const int obstacle_limit = 15.0;
const int overheat_limit = 65.0;
const int gas_limit = 2000;
const int step_time = 500;

void connectMQTT() {
  while (!client.connected()) {
    String id = "ESP32_Trial_" + String(random(1000, 9999));
    if (client.connect(id.c_str())) {
      Serial.println("MQTT Connected!");
      client.subscribe(mqtt_cmd_topic);
      Serial.println("Subscribed to CMD: " + String(mqtt_cmd_topic));
    } else {
      delay(2000);
    }
  }
}

void setup() {
  Serial.begin(115200);

  pinMode(trig, OUTPUT);
  pinMode(echo, INPUT);
  pinMode(mq, INPUT);

  dht.begin();

  pinMode(m1p1, OUTPUT);
  pinMode(m1p2, OUTPUT);
  pinMode(m2p1, OUTPUT);
  pinMode(m2p2, OUTPUT);
  pinMode(enapin_1, OUTPUT);
  pinMode(enapin_2, OUTPUT);

  Wire.begin(21, 22);
  Wire.beginTransmission(MPU);
  Wire.write(0x6B);
  Wire.write(0);
  Wire.endTransmission(true);

  sensors.begin();
  Serial.print("Connected DS18B20 sensors: ");
  Serial.println(sensors.getDeviceCount());

  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password, 6);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("\nWiFi Connected!");

  client.setServer(mqtt_server, 1883);
  client.setBufferSize(512);
  client.setCallback(callback);
}

void loop() {
  float mqv = analogRead(mq);
  float humidity = dht.readHumidity();
  float temp = dht.readTemperature();

  // Ultrasonic distance measurement
  digitalWrite(trig, LOW);
  delayMicroseconds(2);
  digitalWrite(trig, HIGH);
  delayMicroseconds(10);
  digitalWrite(trig, LOW);

  long duration = pulseIn(echo, HIGH);
  float cm = (duration / 2.0) / 29.1;

  // Motor temperatures
  sensors.requestTemperatures();
  float m1 = sensors.getTempCByIndex(0);  // Front-Left Motor
  float m2 = sensors.getTempCByIndex(1);  // Front-Right Motor
  float m3 = sensors.getTempCByIndex(2);  // Rear-Left Motor
  float m4 = sensors.getTempCByIndex(3);  // Rear-Right Motor

  String motor_temp_Data = String(m1) + "#" + String(m2) + "#" + String(m3) + "#" + String(m4);

  // Motor control based on AI command or local overheat failsafe
  if (ai_cmd == "STOP") {
    stop();
    Serial.println(">>> ROVER STOPPED BY AI COMMAND <<<");
  } else if (ai_cmd == "HALF_SPEED") {
    forward(half_speed);
    Serial.println(">>> ROVER AT HALF SPEED BY AI COMMAND <<<");
  } else if (m1 > 65.0 || m2 > 65.0 || m3 > 65.0 || m4 > 65.0) {
    Serial.println("Motor overheated - speed reduced");
    forward(half_speed);
  } else {
    forward(full_speed);
    Serial.println("Motor moving at full speed");
  }

  // Read MPU6050 accelerometer and gyroscope
  Wire.beginTransmission(MPU);
  Wire.write(0x3B);
  Wire.endTransmission(false);
  Wire.requestFrom(MPU, (uint8_t)14);

  AcX = (Wire.read() << 8) | Wire.read();
  AcY = (Wire.read() << 8) | Wire.read();
  AcZ = (Wire.read() << 8) | Wire.read();

  Wire.read();
  Wire.read();

  GyX = (Wire.read() << 8) | Wire.read();
  GyY = (Wire.read() << 8) | Wire.read();
  GyZ = (Wire.read() << 8) | Wire.read();

  String data1 = String(AcX) + "#" + String(AcY) + "#" + String(AcZ) + "#" +
                 String(GyX) + "#" + String(GyY) + "#" + String(GyZ);

  String data2 = String(mqv) + "#" + String(cm) + "#" + String(temp) + "#" + String(humidity);

  if (!client.connected()) {
    connectMQTT();
  }
  client.loop();

  String msg = "{\"motor_temp_Data\": \"" + motor_temp_Data + "\", \"data1\": \"" + data1 + "\", \"data2\": \"" + data2 + "\"}";

  client.publish(mqtt_topic, msg.c_str());
  Serial.println("Sent: " + msg);
  Serial.println(data1 + "#" + data2);
  Serial.println("Motors (M1#M2#M3#M4): " + motor_temp_Data);

  // Keep MQTT responsive during the 500ms interval
  for (int i = 0; i < 10; i++) {
    client.loop();
    delay(50);
  }
}

void forward(int speedval) {
  digitalWrite(m1p1, HIGH);
  digitalWrite(m1p2, LOW);
  digitalWrite(m2p1, HIGH);
  digitalWrite(m2p2, LOW);
  analogWrite(enapin_1, speedval);
  analogWrite(enapin_2, speedval);
}

void backword(int speedval) {
  digitalWrite(m1p1, LOW);
  digitalWrite(m1p2, HIGH);
  digitalWrite(m2p1, LOW);
  digitalWrite(m2p2, HIGH);
  analogWrite(enapin_1, speedval);
  analogWrite(enapin_2, speedval);
}

void left(int speedval) {
  digitalWrite(m1p1, HIGH);
  digitalWrite(m1p2, LOW);
  digitalWrite(m2p1, LOW);
  digitalWrite(m2p2, LOW);
  analogWrite(enapin_1, speedval);
  analogWrite(enapin_2, speedval);
}

void right(int speedval) {
  digitalWrite(m1p1, LOW);
  digitalWrite(m1p2, LOW);
  digitalWrite(m2p1, HIGH);
  digitalWrite(m2p2, LOW);
  analogWrite(enapin_1, speedval);
  analogWrite(enapin_2, speedval);
}

void stop() {
  digitalWrite(m1p1, LOW);
  digitalWrite(m1p2, LOW);
  digitalWrite(m2p1, LOW);
  digitalWrite(m2p2, LOW);
}

void callback(char* topic, byte* payload, unsigned int length) {
  String cmd = "";
  for (unsigned int i = 0; i < length; i++) {
    cmd += (char)payload[i];
  }
  cmd.trim();
  ai_cmd = cmd;
  Serial.println("Command from Python: " + ai_cmd);

  if (ai_cmd == "STOP") {
    stop();
    Serial.println(" ROVER STOPPED BY AI COMMAND ");
  } else if (ai_cmd == "HALF_SPEED") {
    forward(half_speed);
    Serial.println(" ROVER AT HALF SPEED BY AI COMMAND ");
  } else if (ai_cmd == "FULL_SPEED") {
    forward(full_speed);
    Serial.println(" ROVER AT FULL SPEED BY AI COMMAND");
  }
}
