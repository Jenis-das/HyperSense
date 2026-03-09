#include <Arduino.h>
#include <ChronosESP32.h>
#include <NimBLEDevice.h>
#include <Ticker.h>
#include <esp_now.h>
#include <WiFi.h>
#include <Preferences.h>
#include <Wire.h>
#include <Adafruit_Sensor.h>
#include <Adafruit_ADXL345_U.h>

// ----------------------------- PINS -----------------------------
#define BUZZER        4
#define PHN_LED       5
#define MSG_LED       19
#define DOORBELL_LED  18
#define BAND_LED      23
#define VIBRATE       13
#define BTN1          25   // help / SOS
#define BTN2          33   // ack / buzzer toggle / band mode

// ---------------------------- TIMINGS ---------------------------
#define PHN_LED_TIME      7
#define MSG_LED_TIME      2
#define DOORBELL_LED_TIME 3
#define BAND_LED_TIME     2
#define BUZZER_TIME       1
#define VIBRATE_TIME      1
#define SOS_FLASH_COUNT   6

// -------------- BLE RETRY TIMING (easy to tune) ----------------
#define BLE_RETRY_INTERVAL  120000
#define BLE_SCAN_DURATION   5000

// -------------------- ONE SERVICE, TWO CHARS --------------------
#define MAIN_SERVICE  "5df0d625-9efa-458f-b41b-06b2fbb9eed7"
#define BAND_CHAR     "78033c90-2bf0-4a36-a99a-44732377d115"
#define DOOR_CHAR     "78033c44-2111-4a36-a111-44732377d115"

// ----------------------- MESSAGE PROTOCOL -----------------------
#define MSG_HELP       "HELP"
#define MSG_SOS        "SOS"
#define MSG_DOORBELL   "CLIENT_BTN"
#define MSG_SUBBAND    "CLIENT_BTN"

// ----------------------- BUTTON TIMING -------------------------
#define LONG_PRESS_MS    800
#define DOUBLE_CLICK_MS  400

// ----------------------- FALL DETECTION ------------------------
#define FALL_FREE_THRESHOLD   0.3
#define FALL_IMPACT_THRESHOLD 2.5
#define FALL_WINDOW_MS        600
#define FALL_CHECK_MS         50

// SOS beep pattern: 3s ON, 1s OFF repeating until ACK
#define SOS_BEEP_ON_MS   3000
#define SOS_BEEP_OFF_MS  1000

// ----------------------- VIBRATION PATTERNS --------------------
// Each pattern is non-blocking — driven by vibratePattern() in loop()
enum VibePattern {
  VIBE_NONE = 0,
  VIBE_PHONE,     // short pulses for 7s (on 200ms, off 300ms, repeat for 7s)
  VIBE_MESSAGE,   // 1 short pulse (200ms)
  VIBE_DOORBELL,  // continuous 3s
  VIBE_SUBBAND,   // continuous 3s
};

VibePattern currentVibe    = VIBE_NONE;
unsigned long vibeStart    = 0;   // when pattern started
unsigned long vibeToggle   = 0;   // last pulse toggle time
bool vibeState             = false; // current HIGH/LOW state

// Start a vibration pattern
void startVibe(VibePattern pattern) {
  currentVibe = pattern;
  vibeStart   = millis();
  vibeToggle  = millis();
  vibeState   = false;
  digitalWrite(VIBRATE, LOW); // reset first
}

void stopVibe() {
  currentVibe = VIBE_NONE;
  vibeState   = false;
  digitalWrite(VIBRATE, LOW);
}

// Called every loop() — handles all vibe patterns non-blocking
void handleVibe() {
  if (currentVibe == VIBE_NONE) return;
  unsigned long now     = millis();
  unsigned long elapsed = now - vibeStart;

  switch (currentVibe) {

    case VIBE_PHONE:
      // Short pulses (200ms ON, 300ms OFF) for 7s total
      if (elapsed >= (unsigned long)(PHN_LED_TIME * 1000)) {
        stopVibe(); return;
      }
      if (!vibeState && (now - vibeToggle >= 300)) {
        vibeState  = true;
        vibeToggle = now;
        digitalWrite(VIBRATE, HIGH);
      } else if (vibeState && (now - vibeToggle >= 200)) {
        vibeState  = false;
        vibeToggle = now;
        digitalWrite(VIBRATE, LOW);
      }
      break;

    case VIBE_MESSAGE:
      // Single short pulse — 200ms then stop
      if (!vibeState) {
        vibeState = true;
        digitalWrite(VIBRATE, HIGH);
      }
      if (elapsed >= 200) {
        stopVibe();
      }
      break;

    case VIBE_DOORBELL:
      // Continuous for 3s then stop
      if (!vibeState) {
        vibeState = true;
        digitalWrite(VIBRATE, HIGH);
      }
      if (elapsed >= (unsigned long)(DOORBELL_LED_TIME * 1000)) {
        stopVibe();
      }
      break;

    case VIBE_SUBBAND:
      // Continuous for 3s then stop
      if (!vibeState) {
        vibeState = true;
        digitalWrite(VIBRATE, HIGH);
      }
      if (elapsed >= (unsigned long)(BAND_LED_TIME * 1000)) {
        stopVibe();
      }
      break;

    default:
      stopVibe();
      break;
  }
}

// ---------------------------------------------------------------

Adafruit_ADXL345_Unified adxl = Adafruit_ADXL345_Unified(12345);
bool fallDetected        = false;
bool sosMode             = false;
bool sosBeepState        = false;
bool freeFallDetected    = false;
unsigned long freeFallTime   = 0;
unsigned long lastFallCheck  = 0;
unsigned long lastSosToggle  = 0;

uint8_t subBandMac[]  = {0x28, 0x05, 0xA5, 0x33, 0x3B, 0xD0};
uint8_t doorbellMac[] = {0x00, 0x70, 0x07, 0x2D, 0x3A, 0x98};

typedef struct { char msg[16]; } ESPNowPacket;

void updateEspNow();
void sendToSubBand(const char* msg);
void triggerSOS();

bool subBandBLE   = false;
bool doorbellBLE  = false;
bool espNowActive = false;
bool bandMode     = false;
bool buzzerOn     = true;
bool alertActive  = false;

Preferences prefs;

ChronosESP32 band("Deaf And Mute Band");
NimBLECharacteristic* pBandChar = nullptr;
NimBLECharacteristic* pDoorChar = nullptr;

Ticker PHNLED_T, MSGLED_T, BANDLED_T, DOORBELL_LED_T, BUZZER_T, SOS_T;

void PHNLED_OFF()       { PHNLED_T.detach();       digitalWrite(PHN_LED,      LOW); }
void MSGLED_OFF()       { MSGLED_T.detach();       digitalWrite(MSG_LED,      LOW); }
void BANDLED_OFF()      { BANDLED_T.detach();      digitalWrite(BAND_LED,     LOW); }
void DOORBELL_LED_OFF() { DOORBELL_LED_T.detach(); digitalWrite(DOORBELL_LED, LOW); }
void BUZZER_OFF()       { BUZZER_T.detach();       digitalWrite(BUZZER,       LOW); }

// ---------------------- SILENCE ALL ----------------------------
void silenceAll() {
  PHNLED_T.detach();       digitalWrite(PHN_LED,      LOW);
  MSGLED_T.detach();       digitalWrite(MSG_LED,      LOW);
  BANDLED_T.detach();      digitalWrite(BAND_LED,     LOW);
  DOORBELL_LED_T.detach(); digitalWrite(DOORBELL_LED, LOW);
  BUZZER_T.detach();       digitalWrite(BUZZER,       LOW);
  SOS_T.detach();
  stopVibe();
  sosMode          = false;
  sosBeepState     = false;
  fallDetected     = false;
  freeFallDetected = false;
  digitalWrite(BUZZER,   LOW);
  digitalWrite(BAND_LED, LOW);
  alertActive = false;
  Serial.println("All silenced. SOS mode OFF.");
}

// ---------------------- SOS MODE LOOP --------------------------
void handleSosMode() {
  if (!sosMode) return;
  unsigned long now = millis();
  if (sosBeepState) {
    if (now - lastSosToggle >= SOS_BEEP_ON_MS) {
      sosBeepState  = false;
      lastSosToggle = now;
      digitalWrite(BUZZER,   LOW);
      digitalWrite(BAND_LED, LOW);
    }
  } else {
    if (now - lastSosToggle >= SOS_BEEP_OFF_MS) {
      sosBeepState  = true;
      lastSosToggle = now;
      digitalWrite(BUZZER,   HIGH);
      digitalWrite(BAND_LED, HIGH);
    }
  }
}

void triggerSOS() {
  if (sosMode) return;
  Serial.println("SOS TRIGGERED!");
  sosMode       = true;
  sosBeepState  = true;
  lastSosToggle = millis();
  alertActive   = true;
  if (!bandMode) {
    bandMode = true;
    prefs.putBool("bandMode", bandMode);
    updateEspNow();
    Serial.println("Band Mode auto-enabled by SOS.");
  }
  digitalWrite(BUZZER,   HIGH);
  digitalWrite(BAND_LED, HIGH);
  // SOS vibration handled by SOS beep loop (stays with buzzer rhythm)
  startVibe(VIBE_SUBBAND); // single burst to signal SOS start
  sendToSubBand(MSG_SOS);
}

// ---------------------- ALERT METHODS --------------------------
void phoneCall() {
  alertActive = true;
  PHNLED_T.detach(); digitalWrite(PHN_LED, HIGH);
  PHNLED_T.once(PHN_LED_TIME, PHNLED_OFF);
  startVibe(VIBE_PHONE);   // short pulses for 7s
  Serial.println("Phone Call");
}

void message() {
  alertActive = true;
  MSGLED_T.detach(); digitalWrite(MSG_LED, HIGH);
  MSGLED_T.once(MSG_LED_TIME, MSGLED_OFF);
  startVibe(VIBE_MESSAGE); // 1 short pulse
  Serial.println("Message");
}

void bandStatusLed() {
  alertActive = true;
  MSGLED_T.detach(); digitalWrite(MSG_LED, HIGH);
  MSGLED_T.once(MSG_LED_TIME, MSGLED_OFF);
}

void bandCallAlert() {
  alertActive = true;
  BANDLED_T.detach(); digitalWrite(BAND_LED, HIGH);
  BANDLED_T.once(BAND_LED_TIME, BANDLED_OFF);
  startVibe(VIBE_SUBBAND); // continuous 3s
  if (buzzerOn) { BUZZER_T.detach(); digitalWrite(BUZZER, HIGH); BUZZER_T.once(BUZZER_TIME, BUZZER_OFF); }
  Serial.println("SubBand help → BAND_LED + vibe pattern");
}

void doorBellAlert() {
  alertActive = true;
  DOORBELL_LED_T.detach(); digitalWrite(DOORBELL_LED, HIGH);
  DOORBELL_LED_T.once(DOORBELL_LED_TIME, DOORBELL_LED_OFF);
  startVibe(VIBE_DOORBELL); // continuous 3s
  if (buzzerOn) { BUZZER_T.detach(); digitalWrite(BUZZER, HIGH); BUZZER_T.once(BUZZER_TIME, BUZZER_OFF); }
  Serial.println("Doorbell → DOORBELL_LED + vibe pattern");
}

void sosAlert() {
  Serial.println("SOS received from SubBand!");
  triggerSOS();
}

// ======================== ESP-NOW ==============================
void startEspNow() {
  if (espNowActive) return;
  Serial.println("[ESP-NOW] Starting...");
  WiFi.mode(WIFI_STA);
  if (esp_now_init() != ESP_OK) { Serial.println("[ESP-NOW] Init failed!"); return; }

  esp_now_register_recv_cb([](const uint8_t* mac, const uint8_t* data, int len) {
    ESPNowPacket pkt; memcpy(&pkt, data, sizeof(pkt));
    Serial.printf("[ESP-NOW] From %02X:%02X:%02X:%02X:%02X:%02X: %s\n",
                  mac[0],mac[1],mac[2],mac[3],mac[4],mac[5], pkt.msg);
    if (memcmp(mac, subBandMac, 6) == 0 && bandMode) {
      if (strcmp(pkt.msg, MSG_SUBBAND) == 0) bandCallAlert();
      else if (strcmp(pkt.msg, MSG_SOS) == 0)   sosAlert();
    } else if (memcmp(mac, doorbellMac, 6) == 0) {
      if (strcmp(pkt.msg, MSG_DOORBELL) == 0) doorBellAlert();
    }
  });

  esp_now_register_send_cb([](const uint8_t* mac, esp_now_send_status_t status) {
    Serial.printf("[ESP-NOW] Send: %s\n", status == ESP_NOW_SEND_SUCCESS ? "OK" : "FAIL");
  });

  esp_now_peer_info_t peer = {};
  peer.channel = 0; peer.encrypt = false;
  memcpy(peer.peer_addr, subBandMac, 6);  esp_now_add_peer(&peer);
  memcpy(peer.peer_addr, doorbellMac, 6); esp_now_add_peer(&peer);

  espNowActive = true;
  bandStatusLed();
  Serial.println("[ESP-NOW] Ready.");
}

void stopEspNow() {
  if (!espNowActive) return;
  bool subOK  = !bandMode || subBandBLE;
  bool doorOK = doorbellBLE;
  if (subOK && doorOK) {
    esp_now_deinit();
    espNowActive = false;
    bandStatusLed();
    Serial.println("[ESP-NOW] Stopped.");
  }
}

void espNowSend(uint8_t* mac, const char* msg) {
  if (!espNowActive) return;
  ESPNowPacket pkt; strncpy(pkt.msg, msg, sizeof(pkt.msg));
  esp_now_send(mac, (uint8_t*)&pkt, sizeof(pkt));
}

void updateEspNow() {
  bool needEspNow = !doorbellBLE || (bandMode && !subBandBLE);
  if (needEspNow && !espNowActive) startEspNow();
  else if (!needEspNow && espNowActive) stopEspNow();
}

void sendToSubBand(const char* msg) {
  if (!bandMode) return;
  if (subBandBLE && pBandChar) {
    pBandChar->setValue((uint8_t*)msg, strlen(msg));
    pBandChar->notify();
    Serial.printf("[BLE] → SubBand: %s\n", msg);
  } else {
    if (!espNowActive) startEspNow();
    espNowSend(subBandMac, msg);
    Serial.printf("[ESP-NOW] → SubBand: %s\n", msg);
  }
}

// ======================== SERVER CALLBACKS =====================
class CustomServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo) override {
    Serial.printf("Connected: %s | Total: %d\n",
                  connInfo.getAddress().toString().c_str(),
                  pServer->getConnectedCount());
    if (pServer->getConnectedCount() < 3) NimBLEDevice::startAdvertising();
  }
  void onDisconnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo, int reason) override {
    Serial.printf("Disconnected: %s (reason %d)\n",
                  connInfo.getAddress().toString().c_str(), reason);
    NimBLEDevice::startAdvertising();
  }
} customServerCB;

class BandCharCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChar, NimBLEConnInfo& connInfo) override {
    std::string val = pChar->getValue();
    Serial.printf("[BAND_CHAR] %s\n", val.c_str());
    if (!bandMode) return;
    if (val == MSG_SUBBAND) bandCallAlert();
    else if (val == MSG_SOS) sosAlert();
  }
  void onSubscribe(NimBLECharacteristic* pChar, NimBLEConnInfo& connInfo, uint16_t subValue) override {
    if (subValue == 1) { subBandBLE = true;  Serial.println("[BLE] SubBand ON."); }
    else               { subBandBLE = false; Serial.println("[BLE] SubBand OFF."); }
    updateEspNow();
  }
} bandCharCB;

class DoorCharCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChar, NimBLEConnInfo& connInfo) override {
    std::string val = pChar->getValue();
    Serial.printf("[DOOR_CHAR] %s\n", val.c_str());
    if (val == MSG_DOORBELL) doorBellAlert();
  }
  void onSubscribe(NimBLECharacteristic* pChar, NimBLEConnInfo& connInfo, uint16_t subValue) override {
    if (subValue == 1) { doorbellBLE = true;  Serial.println("[BLE] Doorbell ON."); }
    else               { doorbellBLE = false; Serial.println("[BLE] Doorbell OFF."); }
    updateEspNow();
  }
} doorCharCB;

// --------------------- CHRONOS CALLBACKS -----------------------
void connectionCallback(bool state) {
  Serial.printf("Phone: %s\n", state ? "Connected" : "Disconnected");
  if (state) message();
}
void notificationCallback(Notification n) { message(); }
void ringerCallback(String caller, bool state) {
  if (state) phoneCall();
  else       message();
}
void configCallback(Config config, uint32_t a, uint32_t b) {
  if (config == CF_ALARM)
    Serial.printf("Alarm %d: %02d:%02d enabled=%s\n", a, uint8_t(b>>24), uint8_t(b>>16), uint8_t(b) ? "ON" : "OFF");
}
void dataCallback(uint8_t* data, int length) {
  for (int i = 0; i < length; i++) Serial.printf("%02X ", data[i]);
  Serial.println();
}

// ====================== BUTTON HANDLING ========================
unsigned long btn1PressTime = 0;
bool btn1Pressed = false;

void handleBtn1(bool currentState) {
  static bool lastState = HIGH;
  if (currentState == LOW && lastState == HIGH) {
    btn1PressTime = millis();
    btn1Pressed   = true;
  }
  if (currentState == HIGH && lastState == LOW && btn1Pressed) {
    btn1Pressed = false;
    unsigned long held = millis() - btn1PressTime;
    if (held >= LONG_PRESS_MS) {
      Serial.println("BTN1 Long Press → SOS");
      triggerSOS();
    } else {
      if (buzzerOn) { BUZZER_T.detach(); digitalWrite(BUZZER, HIGH); BUZZER_T.once(BUZZER_TIME, BUZZER_OFF); }
      Serial.println("BTN1 Press → HELP");
      sendToSubBand(MSG_HELP);
    }
  }
  lastState = currentState;
}

unsigned long btn2PressTime   = 0;
unsigned long btn2ReleaseTime = 0;
int btn2ClickCount            = 0;
bool btn2Pressed              = false;
bool btn2WaitingDouble        = false;

void handleBtn2(bool currentState) {
  static bool lastState = HIGH;

  if (currentState == LOW && lastState == HIGH) {
    btn2PressTime = millis();
    btn2Pressed   = true;
  }

  if (currentState == HIGH && lastState == LOW && btn2Pressed) {
    btn2Pressed = false;
    unsigned long held = millis() - btn2PressTime;

    if (held >= LONG_PRESS_MS) {
      bandMode = !bandMode;
      prefs.putBool("bandMode", bandMode);
      updateEspNow();
      Serial.printf("Band Mode: %s\n", bandMode ? "ON" : "OFF");
      digitalWrite(BAND_LED, HIGH); delay(200); digitalWrite(BAND_LED, LOW); delay(100);
      if (bandMode) { digitalWrite(BAND_LED, HIGH); delay(200); digitalWrite(BAND_LED, LOW); }
    } else {
      btn2ClickCount++;
      btn2ReleaseTime   = millis();
      btn2WaitingDouble = true;
    }
  }

  if (btn2WaitingDouble && (millis() - btn2ReleaseTime > DOUBLE_CLICK_MS)) {
    btn2WaitingDouble = false;
    if (btn2ClickCount >= 2) {
      buzzerOn = !buzzerOn;
      Serial.printf("Buzzer: %s\n", buzzerOn ? "ON" : "OFF");
    } else {
      silenceAll();
    }
    btn2ClickCount = 0;
  }

  lastState = currentState;
}

// ========================== SETUP ==============================
void setup() {
  Serial.begin(115200);

  prefs.begin("settings", false);
  bandMode = prefs.getBool("bandMode", false);
  Serial.printf("Band Mode loaded: %s\n", bandMode ? "ON" : "OFF");

  pinMode(BTN1,         INPUT_PULLUP);
  pinMode(BTN2,         INPUT_PULLUP);
  pinMode(PHN_LED,      OUTPUT);
  pinMode(MSG_LED,      OUTPUT);
  pinMode(BAND_LED,     OUTPUT);
  pinMode(DOORBELL_LED, OUTPUT);
  pinMode(BUZZER,       OUTPUT);
  pinMode(VIBRATE,      OUTPUT);

  band.setConnectionCallback(connectionCallback);
  band.setNotificationCallback(notificationCallback);
  band.setRingerCallback(ringerCallback);
  band.setConfigurationCallback(configCallback);
  band.setDataCallback(dataCallback);
  band.begin();
  band.setBattery(80);

  NimBLEServer* pServer = NimBLEDevice::getServer();
  pServer->setCallbacks(&customServerCB, false);

  NimBLEService* pService = pServer->createService(MAIN_SERVICE);
  pBandChar = pService->createCharacteristic(
    BAND_CHAR, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::NOTIFY);
  pBandChar->setValue("READY");
  pBandChar->setCallbacks(&bandCharCB);

  pDoorChar = pService->createCharacteristic(
    DOOR_CHAR, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::NOTIFY);
  pDoorChar->setValue("READY");
  pDoorChar->setCallbacks(&doorCharCB);
  pService->start();

  NimBLEDevice::stopAdvertising();
  delay(100);
  NimBLEAdvertising* pAdv = NimBLEDevice::getAdvertising();
  NimBLEAdvertisementData scanResp;
  scanResp.addServiceUUID(MAIN_SERVICE);
  pAdv->setScanResponseData(scanResp);
  pAdv->start();

  startEspNow();

  if (!adxl.begin()) {
    Serial.println("ADXL345 not found! Check wiring.");
  } else {
    adxl.setRange(ADXL345_RANGE_16_G);
    Serial.println("ADXL345 ready.");
  }

  Serial.printf("Main Band ready. Band Mode: %s\n", bandMode ? "ON" : "OFF");
}

// ========================== LOOP ==============================
void loop() {
  band.loop();

  handleBtn1(digitalRead(BTN1));
  handleBtn2(digitalRead(BTN2));

  handleSosMode();
  handleVibe();   // non-blocking vibration pattern handler

  // Fall detection
  if (millis() - lastFallCheck >= FALL_CHECK_MS) {
    lastFallCheck = millis();
    sensors_event_t event;
    adxl.getEvent(&event);
    float ax = event.acceleration.x;
    float ay = event.acceleration.y;
    float az = event.acceleration.z;
    float magnitude = sqrt(ax*ax + ay*ay + az*az) / 9.8;

    if (!sosMode) {
      if (magnitude < FALL_FREE_THRESHOLD) {
        if (!freeFallDetected) {
          freeFallDetected = true;
          freeFallTime     = millis();
          Serial.printf("[FALL] Phase 1 - free fall! magnitude=%.2fg\n", magnitude);
        }
      }
      if (freeFallDetected) {
        if (magnitude > FALL_IMPACT_THRESHOLD) {
          Serial.printf("[FALL] Phase 2 - impact! magnitude=%.2fg → SOS!\n", magnitude);
          freeFallDetected = false;
          triggerSOS();
        } else if (millis() - freeFallTime > FALL_WINDOW_MS) {
          Serial.println("[FALL] Window expired — not a real fall, reset.");
          freeFallDetected = false;
        }
      }
    }
  }

  digitalWrite(PHN_LED, band.isAnyAlarmActive());

  String time = band.getHourC() + band.getTime(":%M ") + band.getAmPmC();
  delay(20);
}
