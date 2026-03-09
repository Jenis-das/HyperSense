# HyperSense 🤝
### IoT-Based Assistive Communication System for Deaf and Mute Individuals

HyperSense is a multipurpose assistive wearable system built on ESP32 microcontrollers that provides real-time auditory and non-auditory notifications through vibration, LED, and buzzer feedback. It enables communication between a deaf/mute user and their caregiver, along with doorbell alerts, smartphone notifications, SOS signaling, and automatic fall detection — all without requiring Internet connectivity.

---

## 📦 Devices

| Device | Role | Key Hardware |
|--------|------|-------------|
| **Main Band** | BLE Server + System Hub | ESP32, ADXL345, Buzzer, 4 LEDs, Vibration Motor, 2 Buttons |
| **Sub Band** | BLE Client (Caregiver) | ESP32, Buzzer, LED, Vibration Motor, 2 Buttons |
| **Doorbell Module** | BLE Client (Send-Only) | ESP32, LED, Ring Button, Buzzer |

---

## ✨ Features

- 🔔 **Doorbell Alert** — Notifies user via vibration and LED when doorbell is pressed
- 📱 **Smartphone Notifications** — Relays incoming calls, SMS, and alarms via Chronos app over BLE
- 🤝 **Band-to-Band Communication** — Silent/Loud messaging between Main Band and Sub Band
- 🆘 **SOS Mode** — Emergency alert with continuous buzzer and LED loop until acknowledged
- 🤸 **Fall Detection** — Two-phase accelerometer algorithm detects falls and triggers SOS automatically
- 🔄 **Adaptive Protocol Switching** — Automatically switches between BLE and ESP-NOW based on range
- 💾 **Flash Memory Persistence** — Band Mode state saved across reboots
- 📴 **No Internet Required** — Fully offline operation

---

## 🔧 Hardware Requirements

### Main Band
- ESP32 microcontroller
- ADXL345 accelerometer (I2C — SDA=21, SCL=22)
- Buzzer (Pin 4)
- Phone LED — PHN_LED (Pin 5)
- Vibration Motor (Pin 13)
- Doorbell LED (Pin 18)
- Message LED — MSG_LED (Pin 19)
- Band LED (Pin 23)
- BTN1 (Pin 25) — Help / SOS
- BTN2 (Pin 33) — ACK / Buzzer Toggle / Band Mode

### Sub Band
- ESP32 microcontroller
- Band LED (Pin 4)
- BTN1 (Pin 5) — Help / SOS
- Vibration Motor (Pin 13)
- Buzzer (Pin 18)
- BTN2 (Pin 19) — ACK / Band Mode
- BLE Test Button (Pin 26)

### Doorbell Module
- ESP32 microcontroller
- Door LED (Pin 4)
- Ring Button (Pin 5)
- Buzzer
- BLE Test Button (Pin 26)

---

## 📚 Libraries

| Library | Version | Purpose |
|---------|---------|---------|
| ChronosESP32 | 1.9.0 | Phone notifications via BLE |
| NimBLE-Arduino | 2.3.7 | BLE server/client communication |
| Adafruit ADXL345 | 1.3.4 | Accelerometer for fall detection |
| Adafruit Unified Sensor | 1.1.15 | Sensor abstraction layer |
| Ticker | 2.0.0 | Non-blocking LED/buzzer timers |
| Preferences | 2.0.0 | Flash storage for Band Mode |
| WiFi | 2.0.0 | Required for ESP-NOW init |
| Wire | 2.0.0 | I2C for ADXL345 |

---

## 📡 Communication Architecture

- **BLE (Primary)** — Used when devices are within 10–30m indoors
- **ESP-NOW (Fallback)** — Activates automatically when BLE range is exceeded (30–100m indoors)
- **Per-device switching** — Main Band can use BLE with one device and ESP-NOW with another simultaneously
- **BLE Retry** — Every 2 minutes, system scans for BLE for 5 seconds while pausing ESP-NOW

---

## 🔘 Button Functions

### Main Band
| Button | Action | Function |
|--------|--------|---------|
| BTN1 | Short Press | Send HELP to Sub Band |
| BTN1 | Long Press (800ms) | Trigger SOS Mode |
| BTN2 | Single Click | ACK — silence all alerts |
| BTN2 | Double Click | Toggle buzzer ON/OFF |
| BTN2 | Long Press (800ms) | Toggle Band Mode ON/OFF |

### Sub Band
| Button | Action | Function |
|--------|--------|---------|
| BTN1 | Short Press | Send HELP to Main Band |
| BTN1 | Long Press (800ms) | Trigger SOS Mode |
| BTN2 | Single Click | ACK — silence all alerts |
| BTN2 | Long Press (800ms) | Toggle Band Mode ON/OFF |

---

## 🤸 Fall Detection

Uses a two-phase algorithm on the ADXL345 accelerometer:

- **Phase 1 — Free Fall:** Acceleration magnitude drops below **0.3g**
- **Phase 2 — Impact:** Acceleration magnitude spikes above **2.5g**
- **Window:** Both phases must occur within **600ms**

On detection → SOS Mode triggered → Band Mode enabled → Sub Band alerted

---

## 🆘 SOS Mode

- Triggered by long press of BTN1 or automatic fall detection
- Buzzer: **3s ON → 1s OFF** loop indefinitely
- LED flashes in sync with buzzer
- Stops only when BTN2 is single clicked (ACK)
- Sub Band buzzer activates unconditionally (ignores toggle)

---

## 🔁 Band Mode

| State | Behaviour |
|-------|-----------|
| OFF (default) | Main Band communicates with Doorbell only |
| ON | Main Band communicates with Doorbell + Sub Band |

- Toggled via long press of BTN2 on either band
- Saved to flash memory — persists across reboots
- Auto-enabled when SOS is triggered

---

## 📊 Performance

| Parameter | BLE | ESP-NOW |
|-----------|-----|---------|
| Indoor Range | 10–30 m | 30–100 m |
| Average Latency | ~120 ms | ~10 ms |
| Power (Standby) | 12–18 mA | — |
| Power (Active) | 45–60 mA | 45–60 mA |
| Internet Required | No | No |

---

## 🚀 Future Enhancements

- TinyML keyword detection for audio cue awareness
- GPS-based caregiver location sharing during SOS
- Pre-programmed voice output module ("Help", "Please")
- Wireless charging + water-resistant enclosure
- Multi-caregiver Sub Band network support

---

## 👥 Authors

- **Dr. D. Vanithi** M.E, Ph.D — Nandha Engineering College, Erode
- **A. Mohan Dharun** — Nandha Engineering College, Erode
- **S. Jenis Das** — Nandha Engineering College, Erode
- **S. Dhinesh** — Nandha Engineering College, Erode

---

## 📄 License

This project is developed as part of an IEEE research paper on assistive technology for deaf and mute individuals.