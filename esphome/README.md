# ESPHome firmware (Home Assistant)

ESPHome configs for the Office, Kitchen and Bedroom units, using
[echavet/MitsubishiCN105ESPHome](https://github.com/echavet/MitsubishiCN105ESPHome), pinned to tag
`2026.11.1` (needs ESPHome 2025.7+; built with 2026.11.2). The older HomeKit firmware is in
[`../homespan`](../homespan/README.md).

| Config | Home Assistant entity |
|---|---|
| `office-heat-pump.yaml` | `climate.office_heat_pump` |
| `kitchen-heat-pump.yaml` | `climate.kitchen_heat_pump` |
| `bedroom-heat-pump.yaml` | `climate.bedroom_heat_pump` |

The three files differ only in their names, so make any other change in all of them. The examples below use
Office.

- ESP32 DevKit v1, CN105 on UART2: unit TX -> GPIO16 (RX2), unit RX -> GPIO17 (TX2), 2400 baud
  (same pins as `Serial2` defaults in the HomeSpan build). LED GPIO2 is the ESPHome `status_led`.
- No `hardware_settings:` block on purpose (see Safety).

## Setup (macOS, native Homebrew install)

```bash
brew install esphome           # native, because Docker on macOS can't see USB serial
cd esphome
cp secrets.yaml.example secrets.yaml   # then fill in; secrets.yaml is gitignored
esphome config office-heat-pump.yaml
esphome compile office-heat-pump.yaml
```

`secrets.yaml` holds the Wi-Fi credentials, `api_key` (**the HA API encryption key**), `ota_password`
and the web UI password. Do not commit it.

## First flash: USB only

ESPHome's partition table differs from the Arduino/HomeSpan one (`min_spiffs.csv`):

| | HomeSpan (Arduino) | ESPHome |
|---|---|---|
| nvs | 0x9000 (0x5000) | 0x390000 (0x70000) |
| otadata | 0xe000 | 0x9000 |
| app0 / app1 | 0x10000 / 0x1F0000 (0x1E0000 each) | 0x10000 / 0x1D0000 (0x1C0000 each) |

OTA through ArduinoOTA would leave the Arduino table in place and ESPHome expects its own, so flash the
whole factory image over USB. **This overwrites HomeSpan's NVS** (pairing, device name, Wi-Fi, OTA
password). Back it up first if you might want it back:

```bash
PY=/opt/homebrew/opt/esphome/libexec/bin/python
$PY -m esptool --port /dev/cu.usbserial-XXXX read_flash 0x9000 0x5000 ../.private/rollback/nvs-office.bin
esphome run office-heat-pump.yaml --device /dev/cu.usbserial-XXXX
```

Power over USB only for the first flash and test: connect just GND/RX2/TX2 to the unit, no VIN
(never USB and the unit's 5 V together). Later OTA: `esphome run office-heat-pump.yaml --device office-heat-pump.local`.

## Roll back to HomeSpan

Rollback images (gitignored, in `.private/rollback/`): `v0.11` (source: commit `a8fb883`) and
`v0.12` (source: the current `homespan/` folder). Each has bootloader, partition table, boot_app0 and app.

```bash
# from the repo root
homespan/rollback-homespan.sh 0.11 /dev/cu.usbserial-XXXX
# optional: restore the saved NVS so pairing/config come back
/opt/homebrew/opt/esphome/libexec/bin/python -m esptool --port /dev/cu.usbserial-XXXX write_flash 0x9000 .private/rollback/nvs-office.bin
```

Or rebuild from source: in `homespan/`, run `pio run -e esp32doit-devkit-v1 -t upload`. Without the
NVS backup the board comes up unconfigured (re-enter name, Wi-Fi and OTA password with HomeSpan's serial
commands, then re-pair in HomeKit).

## Remote temperature

In `office-heat-pump.yaml`:
1. set the `remote_temp_entity` substitution (top of file) to the HA sensor, e.g. `sensor.office_temperature`;
2. uncomment the `homeassistant` sensor under `sensor:` (convert °F -> °C there if the HA sensor is °F);
3. uncomment `remote_temperature_source`, `remote_temperature_timeout: 15min` and the keep-alive in `climate:`.

After 15 min without an update the unit falls back to its own sensor.

## Safety / what to watch on the unit

The component README warns that enabling `hardware_settings` (function-code writes) switched a unit off
after boot, so it is not configured. After first boot watch that the unit stays in its previous mode,
its display/louvre behaves normally, and the IR remote still works. Expect the log lines `CN105`
connected and a first settings/status read with no UART/checksum errors.
