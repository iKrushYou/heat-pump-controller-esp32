# Mitsubishi mini-split controllers (ESP32)

Firmware for ESP32 boards that plug into a Mitsubishi indoor unit's CN105 port and make it
controllable from a smart home. There are two independent firmwares for the same hardware:

| Folder | Connects to | Status |
|---|---|---|
| [`esphome/`](esphome/README.md) | Home Assistant, through the ESPHome integration | **In use** on Office, Kitchen and Bedroom |
| [`homespan/`](homespan/README.md) | Apple Home directly, through HomeKit (HomeSpan) | Kept for reference and rollback |

A board runs one or the other. They use different flash layouts, so switching either way needs a USB
flash: see [first flash](esphome/README.md#first-flash-usb-only) and
[rolling back](esphome/README.md#roll-back-to-homespan).

## Hardware

ESP32 DevKit v1, 2400 baud on UART2:

| CN105 pin | Signal | ESP32 |
|---|---|---|
| 1 | 12 V | not connected |
| 2 | GND | GND |
| 3 | 5 V | VIN |
| 4 | unit TX | GPIO16 (RX2) |
| 5 | unit RX | GPIO17 (TX2) |

Never power the board from USB and the unit's 5 V at the same time. On the bench, use USB and connect
only GND, RX2 and TX2.

## Local files (not in Git)

- `esphome/secrets.yaml`: Wi-Fi, API key and passwords. Start from `esphome/secrets.yaml.example`.
- `.private/`: the HomeSpan OTA password and rollback images.
