#include <Arduino.h>
#include <NimBLEDevice.h>
#include <Ticker.h>
#include <esp_now.h>
#include <WiFi.h>

// ----------------------------- PINS -----------------------------
#define DOOR_LED      15
#define STATUS_LED    27  // External LED — change pin here anytime
#define RING_BUTTON   26
#define BLE_TEST_BTN  4
#define BUZZER        5

// ---------------------------- TIMINGS ---------------------------
#define LED_TIME      3
#define BUZZER_TIME   LED_TIME
#define HOLD_MS       800

// -------------- BLE RETRY TIMING (easy to tune) ----------------
#define BLE_RETRY_INTERVAL  120000
#define BLE_SCAN_DURATION   5000

// ----------------------- SERVICE / CHAR -------------------------
#define MAIN_SERVICE  "5df0d625-9efa-458f-b41b-06b2fbb9eed7"
#define DOOR_CHAR     "78033c44-2111-4a36-a111-44732377d115"

// ----------------------- MESSAGE PROTOCOL -----------------------
#define MSG_DOORBELL  "CLIENT_BTN"

// ----------------------- ESP-NOW MACs ---------------------------
uint8_t mainBandMac[] = {0xD4, 0x8A, 0xFC, 0xCE, 0x8B, 0x84};

typedef struct { char msg[16]; } ESPNowPacket;

// ----------------------- STATE ----------------------------------
static const NimBLEAdvertisedDevice* mainBandDevice = nullptr;
static bool doConnect    = false;
static bool bleConnected = false;
static bool espNowActive = false;
static bool bleScanning  = false;
bool buzzerOn = true;

static unsigned long lastBLERetry = 0;
static NimBLERemoteCharacteristic* pRemoteChar = nullptr;

// ----------------------- TICKERS (door LED + buzzer) ------------
Ticker LED_T, BUZZER_T;

void LED_OFF()    { LED_T.detach();    digitalWrite(DOOR_LED, LOW); }
void BUZZER_OFF() { BUZZER_T.detach(); digitalWrite(BUZZER,   LOW); }

void buzzerBeep() {
  if (!buzzerOn) return;
  BUZZER_T.detach();
  digitalWrite(BUZZER, HIGH);
  BUZZER_T.once(BUZZER_TIME, BUZZER_OFF);
}

void ledOn() {
  LED_T.detach();
  digitalWrite(DOOR_LED, HIGH);
  LED_T.once(LED_TIME, LED_OFF);
}

// ----------------------- STATUS LED (hardware timer) ------------
// Uses ESP32 hardware timer — works even when loop() is blocked by BLE scan
hw_timer_t* statusTimer = nullptr;

void IRAM_ATTR onStatusTimer() {
  digitalWrite(STATUS_LED, !digitalRead(STATUS_LED));
}

void statusLedSolid() {
  timerStop(statusTimer);
  digitalWrite(STATUS_LED, HIGH);
  Serial.println("[LED] solid ON (BLE connected)");
}

void statusLedOff() {
  timerStop(statusTimer);
  digitalWrite(STATUS_LED, LOW);
  Serial.println("[LED] OFF");
}

void statusLedBlink() {
  digitalWrite(STATUS_LED, LOW);
  timerRestart(statusTimer);
  timerStart(statusTimer);
  Serial.println("[LED] blinking (ESP-NOW active)");
}

// ======================== ESP-NOW ==============================
void startEspNow() {
  if (espNowActive) return;
  Serial.println("[ESP-NOW] Starting...");
  WiFi.mode(WIFI_STA);
  if (esp_now_init() != ESP_OK) { Serial.println("[ESP-NOW] Init failed!"); return; }

  esp_now_register_recv_cb([](const uint8_t* mac, const uint8_t* data, int len) {});

  esp_now_register_send_cb([](const uint8_t* mac, esp_now_send_status_t status) {
    Serial.printf("[ESP-NOW] Send: %s\n", status == ESP_NOW_SEND_SUCCESS ? "OK" : "FAIL");
  });

  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, mainBandMac, 6);
  peer.channel = 0; peer.encrypt = false;
  esp_now_add_peer(&peer);

  espNowActive = true;
  Serial.println("[ESP-NOW] Ready.");
  statusLedBlink();
}

void stopEspNow() {
  if (!espNowActive) return;
  esp_now_deinit();
  espNowActive = false;
  Serial.println("[ESP-NOW] Stopped.");
  statusLedOff();
}

void espNowSend(const char* msg) {
  if (!espNowActive) return;
  ESPNowPacket pkt; strncpy(pkt.msg, msg, sizeof(pkt.msg));
  esp_now_send(mainBandMac, (uint8_t*)&pkt, sizeof(pkt));
}

void sendRing() {
  if (bleConnected && pRemoteChar && pRemoteChar->canWrite()) {
    pRemoteChar->writeValue(MSG_DOORBELL, strlen(MSG_DOORBELL));
    Serial.println("[BLE] Ring sent.");
  } else if (espNowActive) {
    espNowSend(MSG_DOORBELL);
    Serial.println("[ESP-NOW] Ring sent.");
  } else {
    Serial.println("No connection.");
    return;
  }
  ledOn();
  buzzerBeep();
}

// ======================== BLE ==================================
class ClientCallbacks : public NimBLEClientCallbacks {
  void onConnect(NimBLEClient* pClient) override {
    bleConnected = true;
    bleScanning  = false;
    Serial.println("[BLE] Connected → stopping ESP-NOW.");
    stopEspNow();
    statusLedSolid(); // solid ON
  }
  void onDisconnect(NimBLEClient* pClient, int reason) override {
    bleConnected = false;
    bleScanning  = false;
    pRemoteChar  = nullptr;
    Serial.printf("[BLE] Disconnected (reason %d) → ESP-NOW.\n", reason);
    startEspNow(); // starts blinking
    lastBLERetry = millis();
  }
} clientCB;

class ScanCallbacks : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice* device) override {
    if (device->isAdvertisingService(NimBLEUUID(MAIN_SERVICE))) {
      Serial.println("[BLE] Found main band!");
      NimBLEDevice::getScan()->stop();
      mainBandDevice = device;
      doConnect = true;
    }
  }
  void onScanEnd(const NimBLEScanResults& results, int reason) override {
    if (!doConnect && !bleConnected) {
      bleScanning = false;
      Serial.println("[BLE] Not found → ESP-NOW resuming.");
      startEspNow(); // starts blinking
      lastBLERetry = millis();
    }
  }
} scanCB;

bool connectToMainBand() {
  NimBLEClient* pClient = nullptr;
  if (NimBLEDevice::getCreatedClientCount()) {
    pClient = NimBLEDevice::getClientByPeerAddress(mainBandDevice->getAddress());
    if (pClient) { if (!pClient->connect(mainBandDevice, false)) return false; }
    else pClient = NimBLEDevice::getDisconnectedClient();
  }
  if (!pClient) {
    if (NimBLEDevice::getCreatedClientCount() >= MYNEWT_VAL(BLE_MAX_CONNECTIONS)) return false;
    pClient = NimBLEDevice::createClient();
    pClient->setClientCallbacks(&clientCB, false);
    pClient->setConnectionParams(12, 12, 0, 150);
    pClient->setConnectTimeout(5 * 1000);
    if (!pClient->connect(mainBandDevice)) { NimBLEDevice::deleteClient(pClient); return false; }
  }
  if (!pClient->isConnected()) { if (!pClient->connect(mainBandDevice)) return false; }

  NimBLERemoteService* pSvc = pClient->getService(MAIN_SERVICE);
  if (!pSvc) { pClient->disconnect(); return false; }
  pRemoteChar = pSvc->getCharacteristic(DOOR_CHAR);
  if (!pRemoteChar) { pClient->disconnect(); return false; }
  Serial.println("[BLE] Connected to DOOR_CHAR. Ready to ring.");
  return true;
}

void tryBLEReconnect() {
  if (bleConnected || bleScanning) return;
  if (millis() - lastBLERetry < BLE_RETRY_INTERVAL) return;
  Serial.println("[BLE] Retry — stopping ESP-NOW, scanning 5s...");
  stopEspNow();
  bleScanning    = true;
  doConnect      = false;
  mainBandDevice = nullptr;
  lastBLERetry   = millis();
  NimBLEScan* pScan = NimBLEDevice::getScan();
  pScan->setScanCallbacks(&scanCB, false);
  pScan->setActiveScan(true);
  pScan->start(BLE_SCAN_DURATION, false, true);
}

// ========================== SETUP ==============================
void setup() {
  Serial.begin(115200);

  pinMode(DOOR_LED,     OUTPUT);  // pin 15
  pinMode(STATUS_LED,   OUTPUT);  // pin 27 — was missing before!
  pinMode(BUZZER,       OUTPUT);
  pinMode(RING_BUTTON,  INPUT_PULLUP);
  pinMode(BLE_TEST_BTN, INPUT_PULLUP);

  digitalWrite(DOOR_LED,   LOW);
  digitalWrite(STATUS_LED, LOW);

  // Hardware timer 0: prescaler 80 → 1 tick = 1µs
  // Alarm every 500,000µs = 500ms, auto-reload
  // ISR toggles STATUS_LED — works even when loop() is blocked by BLE
  statusTimer = timerBegin(0, 80, true);
  timerAttachInterrupt(statusTimer, &onStatusTimer, true);
  timerAlarmWrite(statusTimer, 500000, true);
  timerAlarmEnable(statusTimer);
  timerStop(statusTimer); // off until needed

  NimBLEDevice::init("Doorbell");
  NimBLEDevice::setPower(3);

  // Start with BLE scan — onScanEnd will call startEspNow() if not found
  NimBLEScan* pScan = NimBLEDevice::getScan();
  pScan->setScanCallbacks(&scanCB, false);
  pScan->setInterval(100);
  pScan->setWindow(100);
  pScan->setActiveScan(true);

  bleScanning  = true;
  lastBLERetry = millis();
  pScan->start(BLE_SCAN_DURATION, false, true);

  Serial.println("Doorbell ready.");
  Serial.printf("Buzzer default: %s | BLE retry every %dms\n", buzzerOn ? "ON" : "OFF", BLE_RETRY_INTERVAL);
}

// ========================== LOOP ==============================
void loop() {
  if (doConnect) {
    doConnect = false;
    if (connectToMainBand()) {
      Serial.println("[BLE] Connected!");
    } else {
      bleScanning = false;
      startEspNow();
      lastBLERetry = millis();
    }
  }

  if (!bleConnected) tryBLEReconnect();

  // ---- RING BUTTON — short press: ring | hold 800ms: toggle buzzer ----
  static bool lastRing              = HIGH;
  static unsigned long pressTime    = 0;
  static bool holdFired             = false;
  static unsigned long lastRingTime = 0;

  bool curRing = digitalRead(RING_BUTTON);

  if (curRing == LOW && lastRing == HIGH) {
    pressTime = millis();
    holdFired = false;
  }

  if (curRing == LOW && !holdFired) {
    if (millis() - pressTime >= HOLD_MS) {
      holdFired = true;
      buzzerOn = !buzzerOn;
      // Quick double-flash on DOOR_LED to confirm toggle
      timerStop(statusTimer);
      digitalWrite(DOOR_LED, HIGH); delay(150); digitalWrite(DOOR_LED, LOW); delay(100);
      if (buzzerOn) { digitalWrite(DOOR_LED, HIGH); delay(150); digitalWrite(DOOR_LED, LOW); }
      // Restore LED state
      if (bleConnected) statusLedSolid();
      else if (espNowActive) statusLedBlink();
      else statusLedOff();
      Serial.printf("Buzzer toggled: %s\n", buzzerOn ? "ON" : "OFF");
    }
  }

  if (curRing == HIGH && lastRing == LOW) {
    if (!holdFired && (millis() - lastRingTime > 200)) {
      lastRingTime = millis();
      sendRing();
    }
  }

  lastRing = curRing;

  // ---- BLE TEST BUTTON with debounce ----
  static bool lastTest              = HIGH;
  static unsigned long lastTestTime = 0;
  bool curTest = digitalRead(BLE_TEST_BTN);
  if (curTest == LOW && lastTest == HIGH && (millis() - lastTestTime > 200)) {
    lastTestTime = millis();
    if (bleConnected || bleScanning) {
      Serial.println(">>> TEST: Forcing ESP-NOW (disconnecting BLE).");
      NimBLEDevice::getScan()->stop();
      if (bleConnected && mainBandDevice) {
        NimBLEClient* pClient = NimBLEDevice::getClientByPeerAddress(mainBandDevice->getAddress());
        if (pClient) pClient->disconnect();
      }
      bleConnected = false;
      bleScanning  = false;
      pRemoteChar  = nullptr;
      startEspNow();
      lastBLERetry = millis();
    } else {
      Serial.println(">>> TEST: Forcing BLE retry now.");
      lastBLERetry = millis() - BLE_RETRY_INTERVAL;
    }
  }
  lastTest = curTest;

  delay(20);
}