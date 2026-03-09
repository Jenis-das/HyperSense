#include <Arduino.h>
#include <NimBLEDevice.h>
#include <Ticker.h>
#include <esp_now.h>
#include <WiFi.h>

// ----------------------------- PINS -----------------------------
#define BAND_LED      4
#define STATUS_LED    2     // BLE = solid ON | ESP-NOW = blinking
#define VIBRATE       13
#define BUZZER        25
#define BTN1          5     // help (press) / SOS (long press)
#define BTN2          19    // ACK silence (single click) / buzzer toggle (double click)
#define BLE_TEST_BTN  26    // TEST: force BLE retry / simulate disconnect

// ---------------------------- TIMINGS ---------------------------
#define LED_TIME          3
#define VIBRATE_TIME      1
#define BUZZER_TIME       2
#define SOS_FLASH_COUNT   6

// -------------- BLE RETRY TIMING (easy to tune) ----------------
#define BLE_RETRY_INTERVAL  120000
#define BLE_SCAN_DURATION   5000

// ----------------------- BUTTON TIMING -------------------------
#define LONG_PRESS_MS   800
#define DOUBLE_CLICK_MS 350

// ----------------------- SERVICE / CHAR -------------------------
#define MAIN_SERVICE  "5df0d625-9efa-458f-b41b-06b2fbb9eed7"
#define BAND_CHAR     "78033c90-2bf0-4a36-a99a-44732377d115"

// ----------------------- MESSAGE PROTOCOL -----------------------
#define MSG_HELP     "HELP"
#define MSG_SOS      "SOS"
#define MSG_SUBBAND  "CLIENT_BTN"

// ----------------------- ESP-NOW MACs ---------------------------
uint8_t mainBandMac[] = {0xD4, 0x8A, 0xFC, 0xCE, 0x8B, 0x84};

typedef struct { char msg[16]; } ESPNowPacket;

// ----------------------- STATE ----------------------------------
static const NimBLEAdvertisedDevice* mainBandDevice = nullptr;
static bool doConnect     = false;
static bool bleConnected  = false;
static bool espNowActive  = false;
static bool bleScanning   = false;
static bool buzzerEnabled = true;

static unsigned long lastBLERetry = 0;
static NimBLERemoteCharacteristic* pRemoteChar = nullptr;

// ----------------------- TICKERS --------------------------------
Ticker LED_T, VIBRATE_T, BUZZER_T, SOS_T;

void LED_OFF()     { LED_T.detach();     digitalWrite(BAND_LED, LOW); }
void VIBRATE_OFF() { VIBRATE_T.detach(); digitalWrite(VIBRATE,  LOW); }
void BUZZER_OFF()  { BUZZER_T.detach();  digitalWrite(BUZZER,   LOW); }

void ledOn() {
  LED_T.detach(); digitalWrite(BAND_LED, HIGH);
  LED_T.once(LED_TIME, LED_OFF);
}
void vibrateOn() {
  VIBRATE_T.detach(); digitalWrite(VIBRATE, HIGH);
  VIBRATE_T.once(VIBRATE_TIME, VIBRATE_OFF);
}
void buzzerAlert() {
  if (!buzzerEnabled) return;
  BUZZER_T.detach(); digitalWrite(BUZZER, HIGH);
  BUZZER_T.once(BUZZER_TIME, BUZZER_OFF);
}

// ----------------------- STATUS LED (hardware timer) ------------
hw_timer_t* statusTimer = nullptr;

void IRAM_ATTR onStatusTimer() {
  digitalWrite(STATUS_LED, !digitalRead(STATUS_LED));
}

void statusLedSolid() {
  timerStop(statusTimer);
  digitalWrite(STATUS_LED, HIGH);
  Serial.println("[LED] STATUS solid ON (BLE connected)");
}

void statusLedOff() {
  timerStop(statusTimer);
  digitalWrite(STATUS_LED, LOW);
  Serial.println("[LED] STATUS off");
}

void statusLedBlink() {
  digitalWrite(STATUS_LED, LOW);
  timerRestart(statusTimer);
  timerStart(statusTimer);
  Serial.println("[LED] STATUS blinking (ESP-NOW active)");
}

// ---------------------- SILENCE ALL ----------------------------
void silenceAll() {
  LED_T.detach();     digitalWrite(BAND_LED, LOW);
  VIBRATE_T.detach(); digitalWrite(VIBRATE,  LOW);
  BUZZER_T.detach();  digitalWrite(BUZZER,   LOW);
  SOS_T.detach();
  Serial.println("All silenced.");
}

// ---------------------- ALERT METHODS --------------------------
void helpAlert() {
  Serial.println("HELP received → LED + vibrate + buzzer (if enabled)");
  ledOn();
  vibrateOn();
  buzzerAlert();
}

static int sosFlashCount = 0;
void sosFlashTick() {
  if (sosFlashCount >= SOS_FLASH_COUNT * 2) {
    SOS_T.detach();
    digitalWrite(BAND_LED, LOW);
    sosFlashCount = 0;
    return;
  }
  digitalWrite(BAND_LED, sosFlashCount % 2 == 0 ? HIGH : LOW);
  sosFlashCount++;
}

void sosAlert() {
  Serial.println("SOS received → rapid flash + vibrate + buzzer");
  sosFlashCount = 0;
  SOS_T.attach_ms(150, sosFlashTick);
  vibrateOn();
  BUZZER_T.detach(); digitalWrite(BUZZER, HIGH);
  BUZZER_T.once(3, BUZZER_OFF);
}

// ======================== ESP-NOW ==============================
void startEspNow() {
  if (espNowActive) return;
  Serial.println("[ESP-NOW] Starting...");
  WiFi.mode(WIFI_STA);
  if (esp_now_init() != ESP_OK) { Serial.println("[ESP-NOW] Init failed!"); return; }

  esp_now_register_recv_cb([](const uint8_t* mac, const uint8_t* data, int len) {
    ESPNowPacket pkt; memcpy(&pkt, data, sizeof(pkt));
    Serial.printf("[ESP-NOW] Received: %s\n", pkt.msg);
    if (strcmp(pkt.msg, MSG_HELP) == 0)     helpAlert();
    else if (strcmp(pkt.msg, MSG_SOS) == 0) sosAlert();
  });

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

void sendToMain(const char* msg) {
  if (bleConnected && pRemoteChar && pRemoteChar->canWrite()) {
    pRemoteChar->writeValue(msg, strlen(msg));
    Serial.printf("[BLE] → Main: %s\n", msg);
  } else if (espNowActive) {
    espNowSend(msg);
    Serial.printf("[ESP-NOW] → Main: %s\n", msg);
  } else {
    Serial.println("No connection.");
  }
}

// ======================== BLE ==================================
void notifyCB(NimBLERemoteCharacteristic* pChar, uint8_t* pData, size_t length, bool isNotify) {
  std::string val((char*)pData, length);
  Serial.printf("[BLE] Notification: %s\n", val.c_str());
  if (val == MSG_HELP)     helpAlert();
  else if (val == MSG_SOS) sosAlert();
}

class ClientCallbacks : public NimBLEClientCallbacks {
  void onConnect(NimBLEClient* pClient) override {
    bleConnected = true;
    bleScanning  = false;
    Serial.println("[BLE] Connected → stopping ESP-NOW.");
    stopEspNow();
    statusLedSolid();
    ledOn();
  }
  void onDisconnect(NimBLEClient* pClient, int reason) override {
    bleConnected = false;
    bleScanning  = false;
    pRemoteChar  = nullptr;
    Serial.printf("[BLE] Disconnected (reason %d) → ESP-NOW.\n", reason);
    startEspNow();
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
      startEspNow();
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
  pRemoteChar = pSvc->getCharacteristic(BAND_CHAR);
  if (!pRemoteChar) { pClient->disconnect(); return false; }
  if (pRemoteChar->canNotify()) {
    if (!pRemoteChar->subscribe(true, notifyCB)) { pClient->disconnect(); return false; }
    Serial.println("[BLE] Subscribed to BAND_CHAR.");
  }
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

// ====================== BUTTON HANDLING ========================

void handleBtn1(bool cur) {
  static bool last               = HIGH;
  static unsigned long pressTime = 0;
  static bool holdFired          = false;

  if (cur == LOW && last == HIGH) {
    pressTime = millis();
    holdFired = false;
  }
  if (cur == LOW && !holdFired && millis() - pressTime >= LONG_PRESS_MS) {
    holdFired = true;
    Serial.println("BTN1 Long → SOS");
    sosAlert();
    sendToMain(MSG_SOS);
  }
  if (cur == HIGH && last == LOW && !holdFired) {
    Serial.println("BTN1 Press → send CLIENT_BTN");
    sendToMain(MSG_SUBBAND);
  }
  last = cur;
}

void handleBtn2(bool cur) {
  static bool last                   = HIGH;
  static unsigned long pressTime     = 0;
  static unsigned long lastClickTime = 0;
  static int clickCount              = 0;

  if (cur == LOW && last == HIGH) {
    pressTime = millis();
  }

  if (cur == HIGH && last == LOW) {
    if (millis() - pressTime < LONG_PRESS_MS) {
      unsigned long now = millis();
      if (clickCount == 1 && now - lastClickTime < DOUBLE_CLICK_MS) {
        clickCount    = 0;
        lastClickTime = 0;
        buzzerEnabled = !buzzerEnabled;
        if (buzzerEnabled) {
          digitalWrite(BUZZER, HIGH); delay(150); digitalWrite(BUZZER, LOW);
          Serial.println("Buzzer: ON");
        } else {
          digitalWrite(BAND_LED, HIGH); delay(100); digitalWrite(BAND_LED, LOW); delay(80);
          digitalWrite(BAND_LED, HIGH); delay(100); digitalWrite(BAND_LED, LOW);
          Serial.println("Buzzer: OFF");
        }
      } else {
        clickCount    = 1;
        lastClickTime = now;
      }
    }
  }

  if (clickCount == 1 && millis() - lastClickTime >= DOUBLE_CLICK_MS) {
    clickCount = 0;
    silenceAll();
    Serial.println("BTN2 Single → ACK silence");
  }

  last = cur;
}

// ========================== SETUP ==============================
void setup() {
  // ── Kill all outputs FIRST before anything else ──
  // This prevents the boot float glitch from triggering buzzer/vibrate/LED
  pinMode(BUZZER,   OUTPUT); digitalWrite(BUZZER,   LOW);
  pinMode(VIBRATE,  OUTPUT); digitalWrite(VIBRATE,  LOW);
  pinMode(BAND_LED, OUTPUT); digitalWrite(BAND_LED, LOW);
  pinMode(STATUS_LED, OUTPUT); digitalWrite(STATUS_LED, LOW);
  // ─────────────────────────────────────────────────

  Serial.begin(115200);

  pinMode(BTN1,         INPUT_PULLUP);
  pinMode(BTN2,         INPUT_PULLUP);
  pinMode(BLE_TEST_BTN, INPUT_PULLUP);

  // Hardware timer: toggles STATUS_LED every 500ms via ISR
  statusTimer = timerBegin(0, 80, true);
  timerAttachInterrupt(statusTimer, &onStatusTimer, true);
  timerAlarmWrite(statusTimer, 500000, true);
  timerAlarmEnable(statusTimer);
  timerStop(statusTimer);

  NimBLEDevice::init("SubBand");
  NimBLEDevice::setPower(3);

  startEspNow();

  NimBLEScan* pScan = NimBLEDevice::getScan();
  pScan->setScanCallbacks(&scanCB, false);
  pScan->setInterval(100);
  pScan->setWindow(100);
  pScan->setActiveScan(true);

  stopEspNow();
  bleScanning  = true;
  lastBLERetry = millis();
  pScan->start(BLE_SCAN_DURATION, false, true);

  Serial.println("SubBand ready.");
  Serial.printf("Buzzer default: ON | BLE retry every %dms\n", BLE_RETRY_INTERVAL);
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

  handleBtn1(digitalRead(BTN1));
  handleBtn2(digitalRead(BTN2));

  // BLE test button
  static bool lastTest = HIGH;
  bool curTest = digitalRead(BLE_TEST_BTN);
  if (curTest == LOW && lastTest == HIGH) {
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