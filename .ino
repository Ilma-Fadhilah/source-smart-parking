#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include <ESP32Servo.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <WiFi.h>
#include <Firebase_ESP_Client.h>
#include "secrets.h"

#define IR_IN 27
#define IR_OUT 26
#define SERVO_IN 18
#define SERVO_OUT 19
#define LAMP_1 25
#define LAMP_2 16
#define BUZZER 13
#define TRAFFIC_RED 32
#define TRAFFIC_GREEN 33

#define SOLAR_PIN 34

#define SERVICE_UUID "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
#define RX_UUID "6e400002-b5a3-f393-e0a9-e50e24dcca9e"
#define TX_UUID "6e400003-b5a3-f393-e0a9-e50e24dcca9e"

const int TOTAL_SLOTS = 8;
const int NIGHT_THRESHOLD = 1000;
const int GATE_CLOSED = 0;
const int GATE_OPEN = 90;

const unsigned long GATE_TIME = 3000;
const unsigned long BUZZER_DURATION = 1000;
const unsigned long GREEN_DURATION = 30000;
const unsigned long RED_DURATION = 10000;

int slots = TOTAL_SLOTS;
int carsIn = 0;
int carsOut = 0;
int solarVal = 0;

bool isNight = false;
bool lampOn = false;
String lampMode = "AUTO";

bool gateInOpen = false;
bool gateOutOpen = false;

unsigned long gateInAt = 0;
unsigned long gateOutAt = 0;

bool lastIrIn = HIGH;
bool lastIrOut = HIGH;
String pendingCmd = "";

bool buzzerActive = false;
unsigned long buzzerStartTime = 0;

unsigned long lastTrafficChange = 0;
bool isGreen = true;

LiquidCrystal_I2C lcd(0x27, 16, 2);
Servo servoIn;
Servo servoOut;

BLECharacteristic *txChar;
bool bleConnected = false;

FirebaseData fbdo;
FirebaseAuth auth;
FirebaseConfig config;

void syncFirebase() {
  if (WiFi.status() != WL_CONNECTED || !Firebase.ready()) return;

  FirebaseJson json;

  json.set("availableSlots", slots);
  json.set("totalSlots", TOTAL_SLOTS);
  json.set("carsIn", carsIn);
  json.set("carsOut", carsOut);
  json.set("isNight", isNight);
  json.set("lampOn", lampOn);
  json.set("lampMode", lampMode);
  json.set("gateInOpen", gateInOpen);
  json.set("gateOutOpen", gateOutOpen);
  json.set("trafficLight", isGreen ? "GREEN" : "RED");

  Firebase.RTDB.updateNode(&fbdo, "/smartParking", &json);
}

void updateLCD(const char *line2 = nullptr) {
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("Slots Left: ");
  lcd.print(slots);
  lcd.print("/8");

  lcd.setCursor(0, 1);

  if (line2) {
    lcd.print(line2);
  } else if (slots <= 0) {
    lcd.print("PARKING FULL!");
  } else {
    lcd.print(isNight ? "Night - Lamp ON" : "Welcome Racer!");
  }

  syncFirebase();
}

void triggerBuzzer() {
  digitalWrite(BUZZER, HIGH);
  buzzerActive = true;
  buzzerStartTime = millis();
}

void bleSend(const String &msg) {
  if (!bleConnected) return;

  String m = msg + "\n";
  txChar->setValue((uint8_t *)m.c_str(), m.length());
  txChar->notify();
}

void sendStatus() {
  String s = "STATUS:" + String(slots) + "," +
             String(digitalRead(IR_IN) == LOW) + "," +
             String(digitalRead(IR_OUT) == LOW) + "," +
             String(solarVal) + "," +
             String(isNight) + "," +
             String(lampOn) + "," +
             lampMode + "," +
             String(gateInOpen) + "," +
             String(gateOutOpen) + "," +
             String(carsIn) + "," +
             String(carsOut);

  bleSend(s);
  syncFirebase();
}

void openGateIn() {
  if (slots <= 0) {
    bleSend("EVENT:FULL");
    updateLCD("PARKING FULL!");
    triggerBuzzer();
    return;
  }

  servoIn.write(GATE_OPEN);
  gateInOpen = true;
  gateInAt = millis();

  updateLCD("Gate IN open!");
  sendStatus();
}

void openGateOut() {
  servoOut.write(GATE_OPEN);
  gateOutOpen = true;
  gateOutAt = millis();

  updateLCD("Gate OUT open!");
  sendStatus();
}

class ServerCB : public BLEServerCallbacks {
  void onConnect(BLEServer *) override {
    bleConnected = true;
  }

  void onDisconnect(BLEServer *server) override {
    bleConnected = false;
    server->getAdvertising()->start();
  }
};

class RxCB : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *characteristic) override {
    String value = String(characteristic->getValue().c_str());
    value.trim();

    if (value.length()) {
      pendingCmd = value;
    }
  }
};

void handleCmd(String cmd) {
  if (cmd == "OPEN_IN") {
    openGateIn();
  }
  else if (cmd == "DENY_IN") {
    updateLCD("Not a car! STOP");
  }
  else if (cmd == "OPEN_OUT") {
    openGateOut();
  }
  else if (cmd == "LAMP_ON") {
    lampMode = "ON";
  }
  else if (cmd == "LAMP_OFF") {
    lampMode = "OFF";
  }
  else if (cmd == "LAMP_AUTO") {
    lampMode = "AUTO";
  }
  else if (cmd == "RESET") {
    slots = TOTAL_SLOTS;
    carsIn = 0;
    carsOut = 0;
    updateLCD();
  }

  sendStatus();
}

void setup() {
  Serial.begin(115200);

  pinMode(IR_IN, INPUT);
  pinMode(IR_OUT, INPUT);

  pinMode(LAMP_1, OUTPUT);
  pinMode(LAMP_2, OUTPUT);
  pinMode(BUZZER, OUTPUT);

  pinMode(TRAFFIC_RED, OUTPUT);
  pinMode(TRAFFIC_GREEN, OUTPUT);

  digitalWrite(BUZZER, LOW);
  digitalWrite(TRAFFIC_RED, LOW);
  digitalWrite(TRAFFIC_GREEN, HIGH);

  servoIn.attach(SERVO_IN);
  servoOut.attach(SERVO_OUT);

  servoIn.write(GATE_CLOSED);
  servoOut.write(GATE_CLOSED);

  Wire.begin(21, 22);

  lcd.init();
  lcd.backlight();

  updateLCD("System Ready");

  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  int wifiTimeout = 50;

  while (WiFi.status() != WL_CONNECTED && wifiTimeout > 0) {
    delay(300);
    wifiTimeout--;
  }

  if (WiFi.status() == WL_CONNECTED) {
    config.database_url = DATABASE_URL;
    config.signer.tokens.legacy_token = API_KEY;

    Firebase.begin(&config, &auth);
    Firebase.reconnectWiFi(true);
  }

  BLEDevice::init("McQueen-Parking");

  BLEServer *server = BLEDevice::createServer();
  server->setCallbacks(new ServerCB());

  BLEService *service = server->createService(SERVICE_UUID);

  txChar = service->createCharacteristic(
    TX_UUID,
    BLECharacteristic::PROPERTY_NOTIFY
  );

  txChar->addDescriptor(new BLE2902());

  BLECharacteristic *rx = service->createCharacteristic(
    RX_UUID,
    BLECharacteristic::PROPERTY_WRITE |
    BLECharacteristic::PROPERTY_WRITE_NR
  );

  rx->setCallbacks(new RxCB());

  service->start();

  server->getAdvertising()->addServiceUUID(SERVICE_UUID);
  server->getAdvertising()->start();

  lastTrafficChange = millis();
}

void loop() {
  if (pendingCmd.length()) {
    String cmd = pendingCmd;
    pendingCmd = "";
    handleCmd(cmd);
  }

  solarVal = analogRead(SOLAR_PIN);
  isNight = solarVal < NIGHT_THRESHOLD;

  lampOn = (lampMode == "ON") ||
           (lampMode == "AUTO" && isNight);

  digitalWrite(LAMP_1, lampOn ? HIGH : LOW);
  digitalWrite(LAMP_2, lampOn ? HIGH : LOW);

  bool irIn = digitalRead(IR_IN) == LOW;

  if (irIn && !lastIrIn && !gateInOpen) {
    if (slots <= 0) {
      bleSend("EVENT:FULL");
      updateLCD("PARKING FULL!");
      triggerBuzzer();
    } else {
      openGateIn();
    }
  }

  lastIrIn = irIn;

  if (gateInOpen &&
      millis() - gateInAt > GATE_TIME &&
      !irIn) {

    servoIn.write(GATE_CLOSED);
    gateInOpen = false;

    if (slots > 0) slots--;
    carsIn++;

    bleSend("EVENT:IN_PASSED");
    updateLCD();
    sendStatus();
  }

  bool irOut = digitalRead(IR_OUT) == LOW;

  if (irOut && !lastIrOut && !gateOutOpen) {
    openGateOut();
  }

  lastIrOut = irOut;

  if (gateOutOpen &&
      millis() - gateOutAt > GATE_TIME &&
      !irOut) {

    servoOut.write(GATE_CLOSED);
    gateOutOpen = false;

    if (slots < TOTAL_SLOTS) slots++;
    carsOut++;

    bleSend("EVENT:OUT_PASSED");
    updateLCD();
    sendStatus();
  }

  if (buzzerActive &&
      millis() - buzzerStartTime >= BUZZER_DURATION) {

    digitalWrite(BUZZER, LOW);
    buzzerActive = false;
  }

  unsigned long currentTime = millis();

  if (isGreen &&
      currentTime - lastTrafficChange >= GREEN_DURATION) {

    isGreen = false;

    digitalWrite(TRAFFIC_GREEN, LOW);
    digitalWrite(TRAFFIC_RED, HIGH);

    lastTrafficChange = currentTime;
    syncFirebase();
  }
  else if (!isGreen &&
           currentTime - lastTrafficChange >= RED_DURATION) {

    isGreen = true;

    digitalWrite(TRAFFIC_RED, LOW);
    digitalWrite(TRAFFIC_GREEN, HIGH);

    lastTrafficChange = currentTime;
    syncFirebase();
  }

  delay(30);
}
